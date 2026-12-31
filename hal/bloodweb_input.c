/*
 * bloodweb_input.c - Zero-latency XTest input bridge for BloodOS embedded browser
 */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

struct InputPkt {
    uint32_t type;
    int32_t  a;
    int32_t  b;
    uint32_t c;
};

static int read_full(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (n == 0) return 0;
        got += (size_t)n;
    }
    return 1;
}

static KeySym map_key(uint32_t k, int *need_shift) {
    *need_shift = 0;
    if (k == 10 || k == 13) return XK_Return;
    if (k == 8 || k == 127) return XK_BackSpace;
    if (k == 9) return XK_Tab;
    if (k == 27) return XK_Escape;
    if (k == 128) return XK_Up;
    if (k == 129) return XK_Down;
    if (k == 130) return XK_Left;
    if (k == 131) return XK_Right;
    if (k == 145) return XK_Page_Up;
    if (k == 146) return XK_Page_Down;
    if (k >= 32 && k <= 126) {
        if ((k >= 'A' && k <= 'Z') ||
            k == '!' || k == '@' || k == '#' || k == '$' || k == '%' ||
            k == '^' || k == '&' || k == '*' || k == '(' || k == ')' ||
            k == '_' || k == '+' || k == '{' || k == '}' || k == '|' ||
            k == ':' || k == '"' || k == '<' || k == '>' || k == '?' || k == '~') {
            *need_shift = 1;
        }
        return (KeySym)k;
    }
    return NoSymbol;
}

int main(void) {
    Display *dpy = NULL;
    for (int tries = 0; tries < 50; tries++) {
        dpy = XOpenDisplay(":99");
        if (dpy) break;
        usleep(100000);
    }
    if (!dpy) return 1;

    int ev_b = 0, err_b = 0, maj = 0, min = 0;
    if (!XTestQueryExtension(dpy, &ev_b, &err_b, &maj, &min)) {
        XCloseDisplay(dpy);
        return 1;
    }

    int scr = DefaultScreen(dpy);
    int sw = DisplayWidth(dpy, scr);
    int sh = DisplayHeight(dpy, scr);
    if (sw < 1) sw = 1;
    if (sh < 1) sh = 1;

    KeyCode kc_shift = XKeysymToKeycode(dpy, XK_Shift_L);
    struct InputPkt pkt;
    while (read_full(STDIN_FILENO, &pkt, sizeof(pkt))) {
        int x = pkt.a < 0 ? 0 : (pkt.a >= sw ? sw - 1 : pkt.a);
        int y = pkt.b < 0 ? 0 : (pkt.b >= sh ? sh - 1 : pkt.b);
        if (pkt.type == 1) {
            XTestFakeMotionEvent(dpy, -1, x, y, CurrentTime);
            XFlush(dpy);
        } else if (pkt.type == 2) {
            XTestFakeMotionEvent(dpy, -1, x, y, CurrentTime);
            unsigned int btn = (pkt.c >= 1 && pkt.c <= 5) ? pkt.c : 1u;
            XTestFakeButtonEvent(dpy, btn, True, CurrentTime);
            XTestFakeButtonEvent(dpy, btn, False, CurrentTime);
            XFlush(dpy);
        } else if (pkt.type == 3) {
            int need_shift = 0;
            KeySym ks = map_key((uint32_t)pkt.a, &need_shift);
            if (ks != NoSymbol) {
                KeyCode kc = XKeysymToKeycode(dpy, ks);
                if (kc != 0) {
                    if (need_shift && kc_shift) XTestFakeKeyEvent(dpy, kc_shift, True, CurrentTime);
                    XTestFakeKeyEvent(dpy, kc, True, CurrentTime);
                    XTestFakeKeyEvent(dpy, kc, False, CurrentTime);
                    if (need_shift && kc_shift) XTestFakeKeyEvent(dpy, kc_shift, False, CurrentTime);
                    XFlush(dpy);
                }
            }
        }
    }
    XCloseDisplay(dpy);
    return 0;
}
