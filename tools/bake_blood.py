#!/usr/bin/env python3
"""Render BloodOS's artwork (bleeding moon, lake, drips, app glyphs) into hal/blood_art{,_2x}.bin.

Everything here is drawn from code: a shape is a mask, the mask is inflated like a soap film into
a liquid surface, and the surface is shaded as thick, glossy blood.

Run from the repository root:
    uv run --with numpy --with scipy --with pillow python tools/bake_blood.py [preview.png]
Needs rsvg-convert for the glyphs in tools/blood/*.svg.

File: u32 count, then per sprite u32 {offset, width, height}. At offset: a 256-entry RGB palette,
then run tokens covering the image row by row:
    0..127   skip n+1 clear pixels
    128..191 n-127 opaque pixels, one palette byte each
    192..255 n-191 soft pixels, {palette, alpha} each
The HAL refers to sprites by index (see enum in hal/gfx_aa.h), so only ever append.
"""
import io, pathlib, struct, subprocess, sys
import numpy as np
from PIL import Image
from scipy import ndimage as nd
from scipy.sparse.linalg import LinearOperator, cg

GLYPHS = "terminal monitor files editor hardware memory calculator clock web mail wifi".split()
K = 2                                   # everything below is drawn at 2x logical size
rng = np.random.default_rng(7)


def smooth(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def unit(*v):
    return np.array(v) / np.linalg.norm(v)


def fbm(h, w, cell, octaves=4):
    out = np.zeros((h, w)); amp = 1.0
    for _ in range(octaves):
        n = rng.standard_normal((int(h / cell) + 4, int(w / cell) + 4))
        zoomed = nd.zoom(n, cell, order=3)[:h, :w]
        out += amp * zoomed; amp *= .5; cell = max(1.5, cell / 2)
    return out / out.std()


def inflate(mask, limit):
    """Height of a liquid film pinned to the mask's outline; `limit` caps how far it swells."""
    inside = mask > .5
    def op(v):
        u = np.zeros(mask.shape); u[inside] = v
        lap = 4 * u
        lap[1:] -= u[:-1]; lap[:-1] -= u[1:]; lap[:, 1:] -= u[:, :-1]; lap[:, :-1] -= u[:, 1:]
        return (lap + u / limit**2)[inside]
    n = int(inside.sum())
    v, _ = cg(LinearOperator((n, n), matvec=op, dtype=float), np.ones(n), rtol=1e-4, maxiter=1500)
    u = np.zeros(mask.shape); u[inside] = np.maximum(v, 0)
    return np.sqrt(2 * u)


def wet(alpha, limit, half=False, ripple=0., depth=None):
    """Shade an antialiased mask as liquid. Returns float RGBA (0..255, straight alpha)."""
    h, w = alpha.shape
    if half:
        small = nd.zoom(alpha, .5, order=1)
        z = 2 * nd.zoom(inflate(small, limit / 2), (h / small.shape[0], w / small.shape[1]), order=1)
    else:
        z = inflate(alpha, limit)
    z = nd.gaussian_filter(z, max(.7, limit * .035))
    if ripple:
        z = z + ripple * nd.gaussian_filter(fbm(h, w, 46, 2), 5) * smooth(0, limit, z)
    gy, gx = np.gradient(z)
    nz = 1 / np.sqrt(1 + gx**2 + gy**2)
    nx, ny = -gx * nz, -gy * nz
    t = z / (depth or limit)

    def dot(l): return nx * l[0] + ny * l[1] + nz * l[2]
    def refl(l): return 2 * nz * dot(l) - l[2]          # mirror direction . light

    thick = (1 - np.exp(-1.5 * t))[..., None]
    c = np.array([240, 20, 40.]) * (1 - thick) + np.array([128, 4, 19.]) * thick
    c = c * (.58 + .78 * np.clip(dot(unit(-.45, -.65, .6)), 0, 1))[..., None]
    c += (np.clip(dot(unit(.5, .78, .32)), 0, 1)**3)[..., None] * np.array([235, 30, 36.]) * .62     # light through the body
    c += ((1 - nz)**3)[..., None] * np.array([255, 60, 60.]) * .3
    sheen = smooth(.35, 1, refl(unit(-.3, -.75, .6)))**2        # a big soft light overhead
    hi = smooth(.89, .955, refl(unit(-.46, -.62, .64)))
    lo = smooth(.975, .992, refl(unit(.6, .42, .68)))
    rx, ry = 2 * nz * nx, 2 * nz * ny                   # a tall window on the left: the long glint on drips
    tall = np.exp(-((rx + .8) / .085)**2) * smooth(.75, .2, np.abs(ry))
    for k, col in ((sheen * .3, (255, 96, 100)), (tall * .75, (255, 178, 172)), (hi * .96, (255, 238, 236)), (lo * .55, (255, 150, 140))):
        c = c * (1 - k[..., None]) + np.array(col, float) * k[..., None]
    return np.dstack([np.clip(c, 0, 255), np.clip(alpha, 0, 1) * 255])


def over(dst, src, x, y):
    h, w = src.shape[:2]
    d = dst[y:y + h, x:x + w]; s = src[:d.shape[0], :d.shape[1]]
    sa, da = s[..., 3:] / 255, d[..., 3:] / 255
    a = sa + da * (1 - sa)
    d[..., :3] = np.where(a > 0, (s[..., :3] * sa + d[..., :3] * da * (1 - sa)) / np.maximum(a, 1e-6), 0)
    d[..., 3:] = a * 255


def field(h, w):
    return np.mgrid[0:h, 0:w].astype(float) + .5


def drip(sd, x, y0, length, neck, bulb, lean=0.):
    """Min a hanging drip into a signed-distance field: wide root, thin neck, round bead."""
    yy, xx = field(*sd.shape)
    u = np.clip((yy - y0) / length, 0, 1)
    cx = x + lean * np.sin(u * 2.6)
    r = neck * (1 + 1.9 * np.exp(-u * 7)) * (1 - .25 * smooth(.3, .8, u))
    stem = np.where(yy < y0 + length, np.maximum(np.abs(xx - cx) - r, y0 - yy), 1e3)
    ex = x + lean * np.sin(2.6)
    bead = np.hypot((xx - ex) * 1.08, np.where(yy < y0 + length, (yy - y0 - length) * .55, yy - y0 - length)) - bulb
    k = bulb * .9
    h = np.clip(.5 + .5 * (bead - stem) / k, 0, 1)
    j = bead * (1 - h) + stem * h - k * h * (1 - h)
    k2 = neck * 4
    h = np.clip(.5 + .5 * (sd - j) / k2, 0, 1)
    sd[:] = sd * (1 - h) + j * h - k2 * h * (1 - h)


def cover(sd):
    return np.clip(.5 - sd, 0, 1)


def moon():
    """A blood moon that has started to melt."""
    R, pad = 205 * K, 4
    w, h = 2 * (R + pad), 2 * R + pad + 150 * K
    yy, xx = field(h, w)
    cx, cy = w / 2, R + pad
    rr = np.hypot(xx - cx, yy - cy)
    sd = rr - R
    for dx, ln, nk, bb in ((-92, 46, 3.2, 6.2), (-61, 92, 3.8, 7.6), (-22, 30, 2.8, 5), (18, 68, 3.3, 6.4),
                           (58, 118, 4.2, 8.4), (97, 36, 2.8, 5.2)):
        dx *= K
        drip(sd, cx + dx, cy + np.sqrt(R * R - dx * dx) - 5 * K, ln * K, nk * K, bb * K)
    a = cover(sd)
    # the disc: seas and craters under a soft light from the upper left
    z = np.sqrt(np.clip(1 - (rr / R)**2, 0, 1))
    nx, ny = (xx - cx) / R, (yy - cy) / R
    seas = smooth(-.1, 1.2, fbm(h, w, 210, 4))
    bump = 1.5 * fbm(h, w, 44, 5) * K
    for _ in range(54):                                 # craters: a bowl with a raised lip
        t, q = rng.uniform(0, 2 * np.pi), R * np.sqrt(rng.uniform(0, .93))
        cr = K * min(23, 3 / rng.uniform(.09, 1)**.95)
        x0, y0 = cx + q * np.cos(t), cy + q * np.sin(t)
        b = np.s_[max(0, int(y0 - 2.2 * cr)):int(y0 + 2.2 * cr), max(0, int(x0 - 2.2 * cr)):int(x0 + 2.2 * cr)]
        e = np.hypot((xx[b] - x0) / (.55 + .45 * np.sqrt(1 - (q / R)**2)), yy[b] - y0) / cr
        bump[b] += cr * (.25 * np.exp(-((e - 1) / .2)**2) - .26 * smooth(1, .3, e))
    gy, gx = np.gradient(nd.gaussian_filter(bump, 1.6))
    lit = np.clip((nx - gx * .42) * -.56 + (ny - gy * .42) * -.55 + z * .62, 0, 1)
    v = (.17 + .9 * lit**1.1) * (1 - .4 * seas)
    disc = np.array([32, 3, 8.]) + v[..., None] * np.array([172, 15, 30.])
    disc += (smooth(.93, 1, rr / R) * np.clip(-nx * .6 - ny * .7, 0, 1))[..., None] * np.array([90, 22, 25.])
    # a wet film over the rock: a broad sheen that breaks up on the relief
    wx, wy = nx - gx * .2, ny - gy * .2
    wn = np.sqrt(wx**2 + wy**2 + z**2) + 1e-6
    l = unit(-.5, -.55, .67)
    spec = np.clip(2 * z / wn * (wx * l[0] + wy * l[1] + z * l[2]) / wn - l[2], 0, 1)
    disc += (spec**6)[..., None] * np.array([62, 40, 42.]) + (spec**30)[..., None] * np.array([70, 92, 90.])
    # towards the bottom the rock turns liquid
    liquid = wet(a, 15 * K, half=True)
    melt = smooth(.55, .99, (yy - cy) / R + .05 * fbm(h, w, 70, 3))[..., None]
    melt = np.maximum(melt, (rr > R)[..., None])
    return np.dstack([disc * (1 - melt) + liquid[..., :3] * melt, a * 255])


def curtain():
    """Blood running down from behind the top bar; the middle stays clear for the moon."""
    w, h = 1920 * K, 250 * K
    P = 60 * K                                          # render past the screen edges so they don't round off
    yy, xx = field(h + P, w + 2 * P)
    yy, xx = yy - P, xx - P
    side = np.minimum(np.abs(xx / w - .5) * 2, 1.1)
    edge = (40 + 13 * smooth(.25, 1, side)) * K + 4 * K * nd.gaussian_filter1d(rng.standard_normal(w + 2 * P), 46 * K)[None] * 9
    sd = (yy - edge) * .9
    for x, ln, nk, bb, lean in ((34, 148, 4.6, 8.6, 3), (71, 62, 3.4, 6, -2), (128, 96, 3.6, 7, 2), (203, 34, 3, 5, 0),
                                (297, 58, 3.1, 5.8, -2), (428, 24, 2.6, 4.4, 0), (1466, 30, 2.8, 4.8, 1),
                                (1597, 76, 3.5, 6.6, 2), (1688, 30, 2.8, 5, 0), (1761, 122, 4.2, 8, -3),
                                (1838, 52, 3.2, 5.8, 1), (1889, 168, 4.8, 9, -2)):
        drip(sd, x * K + P, 46 * K + P, ln * K, nk * K, bb * K, lean * K)      # array coordinates
    for x, y, r in ((52, 262, 2.4), (143, 170, 1.7), (1745, 196, 2), (1874, 236, 2.2), (312, 124, 1.4), (1610, 142, 1.6)):
        sd = np.minimum(sd, np.hypot(xx - x * K, yy - y * K) - r * K)
    return wet(cover(sd), 13 * K, half=True, ripple=1.1)[P:, P:-P]


def lake():
    """A still lake of blood: bright meniscus, flat perspective ripples, moonlight down the middle."""
    w, h = 1920 * K, 128 * K
    yy, xx = field(h, w)
    X = xx / K
    crest = 22 + 5 * np.sin(X / 210 + .6) + 3.4 * np.sin(X / 91 + 2) + 1.5 * np.sin(X / 37) + 15 * (np.abs(X / 960 - 1))**3 * -1
    sd = crest * K - yy
    for x, lift, r in ((118, 26, 2.6), (1792, 30, 3), (246, 15, 1.9), (1660, 13, 1.7)):       # last splashes settling
        sd = np.minimum(sd, np.hypot(xx - x * K, yy - (crest - lift + 12) * K) - r * K)
    a = cover(sd)
    d = np.clip(-sd / K, 0, None)                       # logical px below the surface
    p = 1 / (d / 26 + .28)                              # ripples tighten towards the horizon
    def flat(cell, stretch):                            # noise pulled out sideways, like water seen edge-on
        n = fbm(h, w // stretch + 2, cell, 3)
        return nd.zoom(n, (1, stretch), order=1)[:, :w]
    warp = flat(40, 9)
    wave = np.sin(9 * p + 1.5 * warp) + .8 * flat(13, 14) + .5 * np.sin(X / 52 + 5 * p + warp)
    gleam = smooth(.9, 2., wave)
    path = np.exp(-((X - 960) / (150 + 2.2 * d))**2)    # the moon's reflection
    c = np.array([126, 6, 20.]) * np.exp(-d / 56)[..., None] + np.array([36, 3, 9.])
    c = c * (1 + .2 * np.clip(wave, -1.4, 1.4))[..., None]
    c += (gleam * (.2 + .8 * path) * np.exp(-d / 110))[..., None] * np.array([228, 44, 54.])
    c += (smooth(1.5, 2.3, wave) * (.25 + .75 * path) * np.exp(-d / 80))[..., None] * np.array([40, 125, 108.])     # wet glints
    c += (path * np.exp(-d / 50))[..., None] * np.array([54, 3, 10.])
    lip = np.exp(-((d - 1.5) / 1.2)**2)
    c += lip[..., None] * np.array([215, 52, 58.]) * (.45 + .4 * smooth(-.6, 1, np.sin(X / 73 + 1)))[..., None]
    out = np.dstack([np.clip(c, 0, 255), a * 255])
    drops = a * (yy < (crest - 4) * K)
    if drops.any():
        out = np.where((drops > 0)[..., None], wet(np.where(yy < (crest - 4) * K, a, 0), 5 * K), out)
    return out


def drop(height):
    """The BloodOS drop, drawn big and reduced."""
    n = 768
    yy, xx = field(n, n)
    u, v = (xx - n / 2) / n, (yy - n * .62) / n
    top = np.clip((v + .58) / .58, 0, 1)
    half = np.where(v < 0, .33 * np.sin(top * np.pi / 2)**1.75, np.sqrt(np.clip(.33**2 - v * v, 0, None)))
    a = nd.gaussian_filter((np.abs(u) < half).astype(float), 1.2)
    im = Image.fromarray(wet(a, 150, half=True, depth=190).round().astype(np.uint8), "RGBA")
    im = im.crop(im.getchannel("A").point(lambda q: 255 * (q > 20)).getbbox())
    return resize(im, round(im.width * height / im.height), height)


def trail():
    """Blood gathered along the top edge of the window in front."""
    w, h = 460 * K, 24 * K
    yy, xx = field(h, w)
    s = xx / w
    film = 4.1 * K * np.sin(np.pi * s)**.55 * (1 + .28 * np.sin(s * 19) + .16 * np.sin(s * 43 + 1)) - .6 * K
    sd = (yy - film) * .9
    for x, ln, nk, bb in ((96, 5, 1.5, 2.6), (171, 12, 1.7, 3.1), (203, 4, 1.4, 2.2), (287, 8, 1.6, 2.7), (351, 3.5, 1.3, 2.1)):
        drip(sd, x * K, 2 * K, ln * K, nk * K, bb * K)
    return wet(cover(sd), 5 * K)


def glyph(name):
    """An app symbol poured out of blood, with one drip that has started to run."""
    q, n = 4, 32 * K
    png = subprocess.run(["rsvg-convert", "-w", str(n * q), f"tools/blood/{name}.svg"], check=True, capture_output=True).stdout
    a = np.asarray(Image.open(io.BytesIO(png)).getchannel("A")).astype(float) / 255
    a = np.clip((nd.gaussian_filter(a, 1.1 * q) - .5) * 3 + .5, 0, 1)           # surface tension rounds the corners
    o = wet(a, 4.2 * K * q, depth=8.5 * K * q)
    o[..., :3] = np.clip(o[..., :3] * 1.15, 0, 255)                             # small shapes need more light
    im = Image.fromarray(o.round().astype(np.uint8), "RGBA")
    return resize(im, n, n)


def resize(im, w, h):
    a = np.asarray(im).astype(np.float32).copy()
    a[..., :3] *= a[..., 3:] / 255
    o = np.stack([np.asarray(Image.fromarray(a[..., c]).resize((w, h), Image.BOX if im.width == 2 * w else Image.LANCZOS)) for c in range(4)], -1)
    o = np.clip(o, 0, 255)
    o[..., :3] = np.clip(o[..., :3] * 255 / np.maximum(o[..., 3:], 1), 0, 255)
    return Image.fromarray(o.round().astype(np.uint8), "RGBA")


def pack(im):
    a = np.asarray(im).copy()
    alpha = a[..., 3].reshape(-1)
    alpha[alpha < 3] = 0
    alpha[alpha > 252] = 255
    vis = a[..., :3].reshape(-1, 3)[alpha > 0].astype(float)
    if len(vis) > 60000:
        vis += rng.random(vis.shape) + rng.random(vis.shape) - 1                 # break up palette banding
    vis = np.clip(vis, 0, 255).round().astype(np.uint8)
    shine = vis[vis[:, 1] > 60]                         # highlights are rare: give them their share of the palette
    train = np.concatenate([vis] + [shine] * min(12, len(vis) // (4 * len(shine) + 1)))
    q = Image.fromarray(train[None], "RGB").quantize(256, method=Image.MEDIANCUT, kmeans=1, dither=Image.NONE)
    idx = np.zeros(alpha.size, np.uint8)
    idx[alpha > 0] = np.asarray(Image.fromarray(vis[None], "RGB").quantize(palette=q, dither=Image.NONE))[0]
    kind = np.where(alpha == 0, 0, np.where(alpha == 255, 1, 2))
    edges = np.flatnonzero(np.diff(kind)) + 1
    out = bytearray(bytes(q.getpalette("RGB")).ljust(768, b"\0")[:768])
    for s, e in zip(np.r_[0, edges], np.r_[edges, alpha.size]):
        k = kind[s]; lim = (128, 64, 64)[k]
        for p in range(s, e, lim):
            m = min(lim, e - p)
            out.append((0, 128, 192)[k] + m - 1)
            if k == 1: out += idx[p:p + m].tobytes()
            elif k == 2: out += np.stack([idx[p:p + m], alpha[p:p + m]], -1).tobytes()
    return bytes(out)


def write(path, sprites):
    blobs = [pack(s) for s in sprites]
    pos, head = 4 + 12 * len(blobs), struct.pack("<I", len(blobs))
    for s, b in zip(sprites, blobs):
        head += struct.pack("<III", pos, s.width, s.height)
        pos += len(b)
    pathlib.Path(path).write_bytes(head + b"".join(blobs))
    print(f"{path}: {pos // 1024} KB")


def image(a):
    a = np.where(a[..., 3:] > 0, a, 0)
    return Image.fromarray(np.clip(a, 0, 255).round().astype(np.uint8), "RGBA")


if __name__ == "__main__":
    big = [image(moon()), image(curtain()), image(lake()), drop(25 * K), drop(15 * K), image(trail())]
    big += [glyph(g) for g in GLYPHS]
    if len(sys.argv) > 1:
        W, H = 1920 * K, 1080 * K
        sheet = Image.new("RGBA", (W, H), (11, 5, 7, 255))
        sheet.alpha_composite(big[0], ((W - big[0].width) // 2, 225 * K))
        sheet.alpha_composite(big[1], (0, 0))
        sheet.alpha_composite(big[2], (0, H - big[2].height))
        sheet.alpha_composite(big[3], (420 * K, 400 * K)); sheet.alpha_composite(big[4], (460 * K, 400 * K))
        sheet.alpha_composite(big[5], (200 * K, 600 * K))
        for i, g in enumerate(big[6:]):
            sheet.alpha_composite(g, ((1250 + 44 * i) * K, 500 * K))
        sheet.save(sys.argv[1])
    write("hal/blood_art_2x.bin", big)
    write("hal/blood_art.bin", [resize(s, s.width // 2, s.height // 2) for s in big])
