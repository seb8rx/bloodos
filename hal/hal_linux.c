/*
 * BloodOS v1.1.0 Linux Framebuffer + Wi-Fi HAL (hal_linux.c)
 * Runs the EXACT SAME 100% Blood kernel (kernel/lib.blood) directly on /dev/fb0
 * with /dev/input/event* keyboard/touchpad, real Wi-Fi + HTTPS (curl), and disk persistence!
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <strings.h>
#include <termios.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#ifdef BLOODOS_SDL
#include <SDL.h>
#endif

extern uint32_t blood_kmain(void);

/* ---- Framebuffer & Graphics ---- */
#define MAX_BB_PIXELS (3840u * 2160u)
static uint32_t g_backbuf[MAX_BB_PIXELS];
static uint32_t g_wallbuf[MAX_BB_PIXELS];
static bool     g_wall_ready = false;

static uint32_t *g_fb_vram = NULL;
static uint32_t  g_fb_w = 1024, g_fb_h = 768, g_fb_stride = 1024;
static uint32_t  g_ui_scale = 1u;   /* physical pixels per logical pixel: 1, or 2 on HiDPI panels */

static void pick_ui_scale(void) {
    const char *e = getenv("BLOODOS_SCALE");
    if (e && (e[0] == '1' || e[0] == '2')) g_ui_scale = (uint32_t)(e[0] - '0');
    else g_ui_scale = (g_fb_w >= 2880u && g_fb_h >= 1600u) ? 2u : 1u;
}
#ifdef BLOODOS_SDL
static uint32_t      g_sdl_vram[MAX_BB_PIXELS];
static SDL_Window   *g_sdl_win = NULL;
static SDL_Renderer *g_sdl_ren = NULL;
static SDL_Texture  *g_sdl_tex = NULL;
/* Bounding box of g_sdl_vram changes since the last flush, so cursor moves don't upload a 4K frame */
static int g_dirty_x0 = 0, g_dirty_y0 = 0, g_dirty_x1 = 0, g_dirty_y1 = 0;
static void sdl_mark_dirty(int x, int y, int w, int h) {
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > (int)g_fb_w) x1 = (int)g_fb_w;
    if (y1 > (int)g_fb_h) y1 = (int)g_fb_h;
    if (x >= x1 || y >= y1) return;
    if (g_dirty_x0 >= g_dirty_x1) { g_dirty_x0 = x; g_dirty_y0 = y; g_dirty_x1 = x1; g_dirty_y1 = y1; return; }
    if (x < g_dirty_x0) g_dirty_x0 = x;
    if (y < g_dirty_y0) g_dirty_y0 = y;
    if (x1 > g_dirty_x1) g_dirty_x1 = x1;
    if (y1 > g_dirty_y1) g_dirty_y1 = y1;
}
static void sdl_flush_frame(void) {
    if (!g_sdl_ren || !g_sdl_tex) return;
    if (g_dirty_x0 < g_dirty_x1) {
        SDL_Rect r = { g_dirty_x0, g_dirty_y0, g_dirty_x1 - g_dirty_x0, g_dirty_y1 - g_dirty_y0 };
        SDL_UpdateTexture(g_sdl_tex, &r, g_sdl_vram + (size_t)r.y * g_fb_w + r.x, (int)(g_fb_w * 4u));
        g_dirty_x0 = g_dirty_x1 = 0;
    }
    SDL_RenderClear(g_sdl_ren);
    SDL_RenderCopy(g_sdl_ren, g_sdl_tex, NULL, NULL);
    SDL_RenderPresent(g_sdl_ren);
}
static void sdl_quit_clean(void) {
    if (g_sdl_tex) { SDL_DestroyTexture(g_sdl_tex); g_sdl_tex = NULL; }
    if (g_sdl_ren) { SDL_DestroyRenderer(g_sdl_ren); g_sdl_ren = NULL; }
    if (g_sdl_win) { SDL_DestroyWindow(g_sdl_win); g_sdl_win = NULL; }
    SDL_Quit();
    _exit(0);
}
#endif
static uint32_t  g_r_shift = 16, g_g_shift = 8, g_b_shift = 0;
static bool      g_native_rgb = true;
static uint32_t  g_cursor_accent __attribute__((unused)) = 0xDC1F3A;
static uint32_t  g_brightness = 100u;
static bool      g_hw_backlight = false;
static uint32_t  g_volume = 70u;

static bool linux_set_hw_backlight(uint32_t pct) {
    if (pct < 20u) pct = 20u;
    if (pct > 100u) pct = 100u;
    const char *cands[2] = { "/sys/class/backlight/radeon_bl0", "/sys/class/backlight/acpi_video0" };
    for (int i = 0; i < 2; i++) {
        char pmax[96], pcur[96];
        snprintf(pmax, sizeof(pmax), "%s/max_brightness", cands[i]);
        snprintf(pcur, sizeof(pcur), "%s/brightness", cands[i]);
        FILE *fm = fopen(pmax, "r");
        if (!fm) continue;
        unsigned long mx = 0;
        if (fscanf(fm, "%lu", &mx) != 1 || mx == 0 || mx > 10000000ul) { fclose(fm); continue; }
        fclose(fm);
        unsigned long val = (mx * (unsigned long)pct) / 100ul;
        if (val == 0) val = 1;
        if (val > mx) val = mx;
        FILE *fc = fopen(pcur, "w");
        if (!fc) continue;
        int ok = (fprintf(fc, "%lu\n", val) > 0);
        if (fclose(fc) == 0 && ok) return true;
    }
    return false;
}

/* ---- Cursor State ---- */
static int32_t g_mouse_x = 512, g_mouse_y = 384;
static int32_t g_click_x = 512, g_click_y = 384;
static uint32_t g_mouse_buttons = 0;
static bool g_mouse_moved = false, g_mouse_clicked = false, g_mouse_rclicked = false;
static int32_t g_cur_drawn_x = -1, g_cur_drawn_y = -1;

/* ---- Headless Screenshot QA ---- */
static const char *g_screenshot_path = NULL;
static uint32_t    g_screenshot_target_frames = 2u;
static uint32_t    g_present_count = 0u;
/* Optional input script for screenshots: space-separated "k<code>" key, "m<x>,<y>" move,
 * "c<x>,<y>" click, "r<x>,<y>" right-click, "w" wait one loop, in logical pixels. */
static const char *g_screenshot_script = NULL;
static uint32_t hal_save_screenshot_to(const char *dst_path);

/* ---- Input (/dev/input/event*) ---- */
#define MAX_EV_FDS 16
static int  g_ev_fds[MAX_EV_FDS];
#ifndef BLOODOS_SDL
static int  g_ev_abs_x[MAX_EV_FDS], g_ev_abs_y[MAX_EV_FDS];
static int  g_ev_abs_minx[MAX_EV_FDS], g_ev_abs_miny[MAX_EV_FDS];
static int  g_ev_abs_maxx[MAX_EV_FDS], g_ev_abs_maxy[MAX_EV_FDS];
static bool g_ev_is_abs[MAX_EV_FDS];
#endif
static int  g_ev_rem_x __attribute__((unused)) = 0, g_ev_rem_y __attribute__((unused)) = 0;
static bool g_ev_abs_valid_x[MAX_EV_FDS], g_ev_abs_valid_y[MAX_EV_FDS];
static int  g_ev_cnt = 0;
static int  g_tty_fd = -1;
#ifndef BLOODOS_SDL
static struct termios g_orig_term;
static bool g_have_term = false;

static void linux_restore_tty(void) {
    for (int i = 0; i < g_ev_cnt; i++) {
        (void)ioctl(g_ev_fds[i], EVIOCGRAB, 0);
        close(g_ev_fds[i]);
    }
    g_ev_cnt = 0;
    if (g_tty_fd >= 0) {
        (void)ioctl(g_tty_fd, KDSETMODE, KD_TEXT);
        if (g_have_term) (void)tcsetattr(g_tty_fd, TCSANOW, &g_orig_term);
        const char *show_cur = "\033[?25h";
        (void)write(g_tty_fd, show_cur, 6);
        close(g_tty_fd);
        g_tty_fd = -1;
    }
}
#endif

#define KBD_RING_SIZE 128
static uint32_t g_kbd_ring[KBD_RING_SIZE];
static uint32_t g_kbd_head = 0, g_kbd_tail = 0;
static bool g_shift __attribute__((unused)) = false, g_ctrl __attribute__((unused)) = false, g_altgr __attribute__((unused)) = false;
static uint32_t g_keymap = 1; /* 1 = DE, 0 = US */

/* ---- Static Kernel Storage (256 KB) ---- */
static uint8_t g_scratch_mem[262144];
static uint32_t g_saved_keymap = 1;
static uint32_t g_tz_enc = 13; /* UTC+1 */
static uint32_t g_net_err = 0;

/* ---- System Info ---- */
static char     g_cpu_brand[64] = "x86_64 Processor";
static uint32_t g_cpu_brand_len = 16;
static uint32_t g_ram_usable_mb = 3541;
static uint32_t g_ram_total_mb  = 4096;

struct PciDev { uint8_t bus, slot, func, cls, sub; uint16_t ven, dev; };
static struct PciDev g_pci_devs[64];
static uint32_t g_pci_count = 0;

static char     g_disk_model[41] = "Linux SATA Storage (/var/lib/bloodos)";
static uint32_t g_disk_model_len = 37;
static uint32_t g_disk_gb = 500;

/* ---- Blood Runtime Hooks & TLS ---- */
__thread void *__blood_arena_base = NULL;
__thread void *__blood_arena_drops = NULL;
__thread uint64_t __blood_arena_wm = 0;
__thread uint8_t __blood_rt_tls[512];

const uint64_t __blood_arena_cap = 0;
__attribute__((aligned(64))) uint8_t __blood_buf_empty[8] = {0};

void __blood_export_enter(void *frame, void *fn_id, uint64_t flags) { (void)frame; (void)fn_id; (void)flags; }
void __blood_export_leave(void *frame) { (void)frame; }
void __blood_arena_restore(uint64_t wm) { __blood_arena_wm = wm; }
void __blood_arena_foreign_exit(void) {}

static void blood_panic(const char *msg) {
    fprintf(stderr, "[BloodOS Wi-Fi] PANIC: %s\n", msg ? msg : "unknown");
    exit(1);
}
void __blood_trap_integer_overflow(void *loc) { (void)loc; blood_panic("integer overflow"); }
void __blood_trap_division_by_zero(void *loc) { (void)loc; blood_panic("division by zero"); }
void __blood_trap_shift_out_of_bounds(void *loc) { (void)loc; blood_panic("shift out of bounds"); }
void __blood_trap_bounds_check(void *loc) { (void)loc; blood_panic("bounds check"); }
void __blood_trap_bounds(void *loc, uint64_t i, uint64_t n) { (void)loc; (void)i; (void)n; blood_panic("bounds"); }
void __blood_trap_assertion_failed(void *loc) { (void)loc; blood_panic("assertion failed"); }
void __blood_trap_arena_out_of_memory(void *loc) { (void)loc; blood_panic("arena oom"); }
void __blood_trap_heap_budget_exceeded(void *loc) { (void)loc; blood_panic("heap budget"); }
void __blood_trap_utf8_boundary(void *loc) { (void)loc; blood_panic("utf8 boundary"); }

/* ---- Time & Delay ---- */
uint64_t hal_ticks_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}
void hal_delay_ms(uint32_t ms) {
    if (g_screenshot_path != NULL) return;
    struct timespec req;
    req.tv_sec  = (time_t)(ms / 1000u);
    req.tv_nsec = (long)((ms % 1000u) * 1000000u);
    while (nanosleep(&req, &req) != 0 && errno == EINTR) {}
}
uint64_t hal_rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}
void hal_cpu_pause(void) { __asm__ volatile ("pause"); }

void hal_beep(uint32_t freq_hz, uint32_t ms) {
    if (freq_hz < 20u || freq_hz > 20000u || ms == 0) return;
    if (ms > 1000u) ms = 1000u;
    int fd = open("/dev/tty0", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)ioctl(fd, KIOCSOUND, (int)(1193180u / freq_hz));
        hal_delay_ms(ms);
        (void)ioctl(fd, KIOCSOUND, 0);
        close(fd);
    }
}

uint32_t hal_get_volume(void) { return g_volume; }

void hal_set_volume(uint32_t pct) {
    if (pct > 100u) pct = 100u;
    g_volume = pct;

    char vol_arg[16];
    snprintf(vol_arg, sizeof(vol_arg), "%u%%", pct);

    /* Non-blocking double-fork so amixer never stalls UI or leaves zombies */
    pid_t pid = fork();
    if (pid == 0) {
        pid_t gpid = fork();
        if (gpid == 0) {
            signal(SIGPIPE, SIG_DFL);
            int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                dup2(devnull, STDIN_FILENO);
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO) close(devnull);
            }
            execlp("amixer", "amixer", "-c", "1", "sset", "Master", vol_arg, (pct == 0u ? "mute" : "unmute"), (char *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (pid > 0) {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    }
}

void hal_play_tone(uint32_t freq_hz, uint32_t ms) {
    if (g_volume == 0u || freq_hz < 20u || freq_hz > 10000u || ms == 0u) return;
    if (ms > 1000u) ms = 1000u;

    /* Non-blocking double-fork PCM sine-approx chime via ALSA Card 1 speakers */
    uint32_t vol = g_volume;
    pid_t pid = fork();
    if (pid == 0) {
        pid_t gpid = fork();
        if (gpid == 0) {
            signal(SIGPIPE, SIG_DFL);
            int pfd[2];
            if (pipe(pfd) != 0) _exit(1);
            pid_t ap = fork();
            if (ap == 0) {
                close(pfd[1]);
                dup2(pfd[0], STDIN_FILENO);
                if (pfd[0] > 2) close(pfd[0]);
                int dn = open("/dev/null", O_WRONLY);
                if (dn >= 0) { dup2(dn, STDOUT_FILENO); dup2(dn, STDERR_FILENO); if (dn > 2) close(dn); }
                execlp("aplay", "aplay", "-q", "-D", "plughw:1,0", "-r", "22050", "-f", "S16_LE", "-c", "1", (char *)NULL);
                _exit(127);
            }
            close(pfd[0]);
            if (ap > 0) {
                uint32_t sr = 22050u;
                uint32_t total = (sr * ms) / 1000u;
                if (total > 22050u) total = 22050u;
                uint32_t amp = (vol * 140u); /* 0..14000 */
                int16_t buf[512];
                uint32_t phase = 0u;
                uint32_t step = (uint32_t)(((uint64_t)freq_hz << 32) / sr);
                uint32_t done = 0u;
                while (done < total) {
                    uint32_t chunk = total - done;
                    if (chunk > 512u) chunk = 512u;
                    for (uint32_t i = 0; i < chunk; i++) {
                        uint32_t p = phase >> 16; /* 0..65535 */
                        /* Smooth triangle wave with fade envelope */
                        int32_t tri = (p < 32768u) ? ((int32_t)p - 16384) : (49152 - (int32_t)p);
                        int32_t env = 256;
                        uint32_t idx = done + i;
                        if (idx < 128u) env = (int32_t)(idx * 2u);
                        else if (total - idx < 256u) env = (int32_t)(total - idx);
                        buf[i] = (int16_t)(((int64_t)tri * (int64_t)amp * (int64_t)env) >> 22);
                        phase += step;
                    }
                    ssize_t wr = write(pfd[1], buf, chunk * sizeof(int16_t));
                    if (wr <= 0) break;
                    done += chunk;
                }
            }
            close(pfd[1]);
            if (ap > 0) { int st2 = 0; while (waitpid(ap, &st2, 0) < 0 && errno == EINTR) {} }
            _exit(0);
        }
        _exit(0);
    } else if (pid > 0) {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    }
}

void hal_serial_write_byte(uint8_t b) { (void)b; }
void hal_reboot(void) {
#ifdef BLOODOS_SDL
    sdl_quit_clean();
#else
    linux_restore_tty();
    sync();
    execlp("reboot", "reboot", (char *)NULL);
    (void)reboot(RB_AUTOBOOT);
    exit(0);
#endif
}
void hal_halt(void) {
#ifdef BLOODOS_SDL
    sdl_quit_clean();
#else
    linux_restore_tty();
    sync();
    execlp("poweroff", "poweroff", (char *)NULL);
    (void)reboot(RB_POWER_OFF);
    exit(0);
#endif
}

/* ---- RTC ---- */
static struct tm get_utc_tm(void) {
    time_t now = time(NULL);
    struct tm t;
    gmtime_r(&now, &t);
    return t;
}
uint32_t hal_rtc_hour(void)  { return (uint32_t)get_utc_tm().tm_hour; }
uint32_t hal_rtc_min(void)   { return (uint32_t)get_utc_tm().tm_min; }
uint32_t hal_rtc_sec(void)   { return (uint32_t)get_utc_tm().tm_sec; }
uint32_t hal_rtc_day(void)   { return (uint32_t)get_utc_tm().tm_mday; }
uint32_t hal_rtc_month(void) { return (uint32_t)(get_utc_tm().tm_mon + 1); }
uint32_t hal_rtc_year(void)  { return (uint32_t)(get_utc_tm().tm_year + 1900); }

/* ---- Graphics Helpers ---- */
static inline uint32_t pack_color(uint32_t rgb) {
    if (g_native_rgb) return rgb;
    return (((rgb >> 16) & 0xFFu) << g_r_shift) | (((rgb >> 8) & 0xFFu) << g_g_shift) | ((rgb & 0xFFu) << g_b_shift);
}
static inline uint32_t scale_rgb_brightness(uint32_t c, uint32_t s256) {
    uint32_t r = (((c >> 16) & 0xFFu) * s256) >> 8;
    uint32_t g = (((c >> 8) & 0xFFu) * s256) >> 8;
    uint32_t b = ((c & 0xFFu) * s256) >> 8;
    return (r << 16) | (g << 8) | b;
}

uint32_t hal_fb_width(void)  { return g_fb_w / g_ui_scale; }
uint32_t hal_fb_height(void) { return g_fb_h / g_ui_scale; }
void hal_set_cursor_accent(uint32_t col) { g_cursor_accent = col; }
uint32_t hal_get_brightness(void) { return g_brightness; }
void hal_set_brightness(uint32_t pct) {
    if (pct < 20u) pct = 20u;
    if (pct > 100u) pct = 100u;
    g_brightness = pct;
    g_hw_backlight = linux_set_hw_backlight(pct);
}

#define HAL_GFX_READY()  (1)
#define HAL_GFX_USE_BB() (1)
#define HAL_GFX_FALLBACK_PUT(x, y, col) do { (void)(x); (void)(y); (void)(col); } while (0)
#define HAL_GFX_SCALE g_ui_scale
#define HAL_GFX_HIDPI 1
#include "gfx_aa.h"

static void blit_row(uint32_t *dst, const uint32_t *src, uint32_t count) {
    if ((g_hw_backlight || g_brightness >= 100u) && g_native_rgb) {
        memcpy(dst, src, (size_t)count * 4u);
    } else if (g_hw_backlight || g_brightness >= 100u) {
        for (uint32_t i = 0; i < count; i++) dst[i] = pack_color(src[i]);
    } else {
        uint32_t s256 = (g_brightness * 256u) / 100u;
        for (uint32_t i = 0; i < count; i++) dst[i] = pack_color(scale_rgb_brightness(src[i], s256));
    }
}
static void vram_restore_rect(int32_t rx, int32_t ry, int32_t rw, int32_t rh) {
    if (!g_fb_vram) return;
    if (rx < 0) { rw += rx; rx = 0; }
    if (ry < 0) { rh += ry; ry = 0; }
    if (rw <= 0 || rh <= 0) return;
    uint32_t max_x = ((uint32_t)(rx + rw) > g_fb_w) ? g_fb_w : (uint32_t)(rx + rw);
    uint32_t max_y = ((uint32_t)(ry + rh) > g_fb_h) ? g_fb_h : (uint32_t)(ry + rh);
    if ((uint32_t)rx >= max_x || (uint32_t)ry >= max_y) return;
    uint32_t count = max_x - (uint32_t)rx;
#ifdef BLOODOS_SDL
    sdl_mark_dirty(rx, ry, rw, rh);
#endif
    for (uint32_t y = (uint32_t)ry; y < max_y; y++)
        blit_row(g_fb_vram + y * g_fb_stride + (uint32_t)rx, g_backbuf + y * g_fb_w + (uint32_t)rx, count);
}
static void vram_restore_cursor(void) {
    int32_t k = (int32_t)g_ui_scale;
    if (g_cur_drawn_x >= 0)
        vram_restore_rect(g_cur_drawn_x - CUR_AA_HOT_X * k, g_cur_drawn_y - CUR_AA_HOT_Y * k, CUR_AA_W * k, CUR_AA_H * k);
}
static void vram_draw_cursor(int32_t cx, int32_t cy) {
    if (!g_fb_vram) return;
    bool scale_br = (!g_hw_backlight && g_brightness < 100u);
    uint32_t s256 = scale_br ? ((g_brightness * 256u) / 100u) : 256u;
    int32_t k = (int32_t)g_ui_scale;
    const uint8_t (*px3)[3] = GFX_PICK(&cursor_aa[0][0], &cursor_aa_2x[0][0]);
    int32_t ox = cx - CUR_AA_HOT_X * k, oy = cy - CUR_AA_HOT_Y * k;
    int32_t cw = CUR_AA_W * k, chh = CUR_AA_H * k;
#ifdef BLOODOS_SDL
    sdl_mark_dirty(ox, oy, cw, chh);
#endif
    for (int32_t dy = 0; dy < chh; dy++) {
        int32_t py = oy + dy;
        if (py < 0 || (uint32_t)py >= g_fb_h) continue;
        uint32_t *vrow = g_fb_vram + (uint32_t)py * g_fb_stride;
        const uint32_t *brow = g_backbuf + (uint32_t)py * g_fb_w;
        for (int32_t dx = 0; dx < cw; dx++) {
            const uint8_t *m = px3[dy * cw + dx];
            if ((m[0] | m[1] | m[2]) == 0u) continue;
            int32_t px = ox + dx;
            if (px < 0 || (uint32_t)px >= g_fb_w) continue;
            uint32_t c = gfx_composite_cursor_px(brow[px], m[0], m[1], m[2]);
            if (scale_br) c = scale_rgb_brightness(c, s256);
            vrow[px] = pack_color(c);
        }
    }
    g_cur_drawn_x = cx; g_cur_drawn_y = cy;
}
static inline void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}
static inline void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint8_t g_bmp_row[4096u * 3u + 4u];

static uint32_t hal_save_screenshot_to(const char *dst_path) {
    if (!dst_path || dst_path[0] == '\0') return 0u;
    if (g_fb_w == 0u || g_fb_h == 0u || (uint64_t)g_fb_w * (uint64_t)g_fb_h > MAX_BB_PIXELS)
        return 0u;
    uint32_t row_bytes = (g_fb_w * 3u + 3u) & ~3u;
    if (row_bytes > sizeof(g_bmp_row)) return 0u;
    uint64_t img_size64 = (uint64_t)row_bytes * (uint64_t)g_fb_h;
    if (img_size64 > 0x7FFFFFFFu - 54u) return 0u;
    uint32_t img_size  = (uint32_t)img_size64;
    uint32_t file_size = 54u + img_size;

    char tmp_path[512];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", dst_path);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) return 0u;

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return 0u;
    FILE *f = fdopen(fd, "wb");
    if (!f) { close(fd); unlink(tmp_path); return 0u; }

    uint8_t hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B'; hdr[1] = 'M';
    put_le32(hdr + 2,  file_size);
    put_le32(hdr + 10, 54u);
    put_le32(hdr + 14, 40u);
    put_le32(hdr + 18, g_fb_w);
    put_le32(hdr + 22, g_fb_h);
    put_le16(hdr + 26, 1u);
    put_le16(hdr + 28, 24u);
    put_le32(hdr + 30, 0u);
    put_le32(hdr + 34, img_size);
    put_le32(hdr + 38, 2835u);
    put_le32(hdr + 42, 2835u);

    bool ok = (fwrite(hdr, 1, sizeof(hdr), f) == sizeof(hdr));
    uint32_t pad = row_bytes - g_fb_w * 3u;
    for (uint32_t y = g_fb_h; ok && y > 0u; y--) {
        const uint32_t *src = g_backbuf + (y - 1u) * g_fb_w;
        for (uint32_t x = 0u; x < g_fb_w; x++) {
            uint32_t px = src[x];
            g_bmp_row[x * 3u + 0u] = (uint8_t)(px & 0xFFu);
            g_bmp_row[x * 3u + 1u] = (uint8_t)((px >> 8) & 0xFFu);
            g_bmp_row[x * 3u + 2u] = (uint8_t)((px >> 16) & 0xFFu);
        }
        for (uint32_t p = 0u; p < pad; p++) g_bmp_row[g_fb_w * 3u + p] = 0u;
        if (fwrite(g_bmp_row, 1, row_bytes, f) != row_bytes) ok = false;
    }

    if (ok && (fflush(f) != 0 || fsync(fileno(f)) != 0)) ok = false;
    if (fclose(f) != 0) ok = false;
    if (!ok) { unlink(tmp_path); return 0u; }
    if (rename(tmp_path, dst_path) != 0) { unlink(tmp_path); return 0u; }
    return 1u;
}

uint32_t hal_save_screenshot(void) {
    (void)mkdir("/var/lib/bloodos", 0755);
    return hal_save_screenshot_to("/var/lib/bloodos/screenshot.bmp");
}

void hal_present_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void hal_present(void) {
    if (!g_fb_vram) return;
    if (g_clip_on) { hal_present_rect(g_clip_rect[0], g_clip_rect[1], g_clip_rect[2], g_clip_rect[3]); return; }
    for (uint32_t y = 0; y < g_fb_h; y++) blit_row(g_fb_vram + y * g_fb_stride, g_backbuf + y * g_fb_w, g_fb_w);
    vram_draw_cursor(g_mouse_x, g_mouse_y);
#ifdef BLOODOS_SDL
    sdl_mark_dirty(0, 0, (int)g_fb_w, (int)g_fb_h);
    sdl_flush_frame();
#endif
    if (g_screenshot_script != NULL) return;
    if (g_screenshot_path != NULL) {
        g_present_count++;
        if (g_present_count >= g_screenshot_target_frames) {
            (void)hal_save_screenshot_to(g_screenshot_path);
            exit(0);
        }
    }
}
void hal_present_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!g_fb_vram) return;
    if (g_cur_drawn_x >= 0 && (g_cur_drawn_x != g_mouse_x || g_cur_drawn_y != g_mouse_y))
        vram_restore_cursor();
    int32_t k = (int32_t)g_ui_scale;
    vram_restore_rect((int32_t)x * k, (int32_t)y * k, (int32_t)w * k, (int32_t)h * k);
    vram_draw_cursor(g_mouse_x, g_mouse_y);
#ifdef BLOODOS_SDL
    sdl_flush_frame();
#endif
}
void hal_present_cursor(void) {
    if (!g_fb_vram) return;
    vram_restore_cursor();
    vram_draw_cursor(g_mouse_x, g_mouse_y);
#ifdef BLOODOS_SDL
    sdl_flush_frame();
#endif
}

/* ---- Linux evdev Input (Keyboard DE/US + Touchpad/Mouse) ---- */
#ifndef BLOODOS_SDL
static const char ev_us_lo[128] = {
    0, 27, '1','2','3','4','5','6','7','8','9','0','-','=','\b',
    '\t','q','w','e','r','t','y','u','i','o','p','[',']','\n',
    0,'a','s','d','f','g','h','j','k','l',';','\'','`',
    0,'\\','z','x','c','v','b','n','m',',','.','/', 0, '*', 0, ' '
};
static const char ev_us_hi[128] = {
    0, 27, '!','@','#','$','%','^','&','*','(',')','_','+','\b',
    '\t','Q','W','E','R','T','Y','U','I','O','P','{','}','\n',
    0,'A','S','D','F','G','H','J','K','L',':','"','~',
    0,'|','Z','X','C','V','B','N','M','<','>','?', 0, '*', 0, ' '
};
static const char ev_de_lo[128] = {
    0, 27, '1','2','3','4','5','6','7','8','9','0','-','\'','\b',
    '\t','q','w','e','r','t','z','u','i','o','p','[','+','\n',
    0,'a','s','d','f','g','h','j','k','l',';','\'','^',
    0,'#','y','x','c','v','b','n','m',',','.','-', 0, '*', 0, ' ',
    [86] = '<'
};
static const char ev_de_hi[128] = {
    0, 27, '!','"','#','$','%','&','/','(',')','=','?','`','\b',
    '\t','Q','W','E','R','T','Z','U','I','O','P','{','*','\n',
    0,'A','S','D','F','G','H','J','K','L',':','"','~',
    0,'\'','Y','X','C','V','B','N','M',';',':','_', 0, '*', 0, ' ',
    [86] = '>'
};
static const char ev_de_altgr[128] = {
    [8] = '{', [9] = '[', [10] = ']', [11] = '}', [12] = '\\',
    [16] = '@', [27] = '~', [86] = '|'
};
#endif

static void kbd_push(uint32_t k) {
    uint32_t nxt = (g_kbd_head + 1u) & (KBD_RING_SIZE - 1u);
    if (nxt != g_kbd_tail) { g_kbd_ring[g_kbd_head] = k; g_kbd_head = nxt; }
}

static void poll_evdev(void) {
#ifdef BLOODOS_SDL
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT) {
            sdl_quit_clean();
        } else if (e.type == SDL_MOUSEMOTION) {
            int32_t nx = e.motion.x;
            int32_t ny = e.motion.y;
            if (nx < 0) nx = 0;
            if (nx >= (int32_t)g_fb_w) nx = (int32_t)g_fb_w - 1;
            if (ny < 0) ny = 0;
            if (ny >= (int32_t)g_fb_h) ny = (int32_t)g_fb_h - 1;
            if (nx != g_mouse_x || ny != g_mouse_y) {
                g_mouse_x = nx; g_mouse_y = ny; g_mouse_moved = true;
            }
        } else if (e.type == SDL_MOUSEBUTTONDOWN) {
            int32_t nx = e.button.x, ny = e.button.y;
            if (nx < 0) nx = 0;
            if (nx >= (int32_t)g_fb_w) nx = (int32_t)g_fb_w - 1;
            if (ny < 0) ny = 0;
            if (ny >= (int32_t)g_fb_h) ny = (int32_t)g_fb_h - 1;
            g_mouse_x = nx; g_mouse_y = ny;
            if (e.button.button == SDL_BUTTON_LEFT) {
                g_mouse_buttons |= 1u; g_click_x = nx; g_click_y = ny; g_mouse_clicked = true;
            } else if (e.button.button == SDL_BUTTON_RIGHT) {
                g_mouse_buttons |= 2u; g_click_x = nx; g_click_y = ny; g_mouse_rclicked = true;
            }
        } else if (e.type == SDL_MOUSEBUTTONUP) {
            if (e.button.button == SDL_BUTTON_LEFT) g_mouse_buttons &= ~1u;
            else if (e.button.button == SDL_BUTTON_RIGHT) g_mouse_buttons &= ~2u;
        } else if (e.type == SDL_TEXTINPUT) {
            if ((SDL_GetModState() & KMOD_CTRL) == 0) {
                for (int i = 0; e.text.text[i] != '\0'; i++) {
                    unsigned char c = (unsigned char)e.text.text[i];
                    if (c >= 32u && c <= 126u) kbd_push((uint32_t)c);
                }
            }
        } else if (e.type == SDL_KEYDOWN) {
            SDL_Keycode sym = e.key.keysym.sym;
            Uint16 mod = e.key.keysym.mod;
            if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) kbd_push(10);
            else if (sym == SDLK_BACKSPACE) kbd_push(8);
            else if (sym == SDLK_TAB) kbd_push(9);
            else if (sym == SDLK_ESCAPE) kbd_push(27);
            else if (sym == SDLK_UP) kbd_push(128);
            else if (sym == SDLK_DOWN) kbd_push(129);
            else if (sym == SDLK_LEFT) kbd_push(130);
            else if (sym == SDLK_RIGHT) kbd_push(131);
            else if (sym == SDLK_PAGEUP) kbd_push(145);
            else if (sym == SDLK_PAGEDOWN) kbd_push(146);
            else if (sym >= SDLK_F1 && sym <= SDLK_F10) kbd_push(132u + (uint32_t)(sym - SDLK_F1));
            else if (sym == SDLK_F12) kbd_push(151);
            else if ((mod & KMOD_CTRL) != 0) {
                if (sym == SDLK_s) kbd_push(142);
                else if (sym == SDLK_l) kbd_push(143);
                else if (sym == SDLK_c) kbd_push(144);
                else if (sym == SDLK_v) kbd_push(147);
                else if (sym == SDLK_f) kbd_push(148);
                else if (sym == SDLK_d) kbd_push(149);
                else if (sym == SDLK_r) kbd_push(150);
                else if (sym == SDLK_z) kbd_push(152);
                else if (sym == SDLK_y) kbd_push(153);
                else if (sym == SDLK_t) kbd_push(154);
                else if (sym == SDLK_w) kbd_push(155);
            }
        }
    }
#else
    struct input_event ev;
    for (int i = 0; i < g_ev_cnt; i++) {
        while (read(g_ev_fds[i], &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
            if (ev.type == EV_KEY) {
                if (ev.code == BTN_TOUCH) {
                    if (ev.value == 0) { g_ev_abs_valid_x[i] = false; g_ev_abs_valid_y[i] = false; g_ev_rem_x = 0; g_ev_rem_y = 0; }
                    continue;
                }
                if (ev.code == BTN_LEFT) {
                    if (ev.value == 1) { g_mouse_buttons |= 1u; g_click_x = g_mouse_x; g_click_y = g_mouse_y; g_mouse_clicked = true; }
                    else if (ev.value == 0) g_mouse_buttons &= ~1u;
                    continue;
                }
                if (ev.code == BTN_RIGHT) {
                    if (ev.value == 1) { g_mouse_buttons |= 2u; g_click_x = g_mouse_x; g_click_y = g_mouse_y; g_mouse_rclicked = true; }
                    else if (ev.value == 0) g_mouse_buttons &= ~2u;
                    continue;
                }
                if (ev.code == KEY_LEFTSHIFT || ev.code == KEY_RIGHTSHIFT) { g_shift = (ev.value != 0); continue; }
                if (ev.code == KEY_LEFTCTRL  || ev.code == KEY_RIGHTCTRL)  { g_ctrl  = (ev.value != 0); continue; }
                if (ev.code == KEY_RIGHTALT) { g_altgr = (ev.value != 0); continue; }
                if (ev.value == 0) continue; /* key release */

                if (ev.code == KEY_UP)       { kbd_push(128); continue; }
                if (ev.code == KEY_DOWN)     { kbd_push(129); continue; }
                if (ev.code == KEY_LEFT)     { kbd_push(130); continue; }
                if (ev.code == KEY_RIGHT)    { kbd_push(131); continue; }
                if (ev.code == KEY_PAGEUP)   { kbd_push(145); continue; }
                if (ev.code == KEY_PAGEDOWN) { kbd_push(146); continue; }
                if (ev.code >= KEY_F1 && ev.code <= KEY_F10) { kbd_push(132u + (ev.code - KEY_F1)); continue; }
                if (ev.code == KEY_F12)      { if (ev.value == 1) kbd_push(151); continue; }
                if (g_ctrl) {
                    if (ev.code == KEY_S) kbd_push(142);
                    else if (ev.code == KEY_L) kbd_push(143);
                    else if (ev.code == KEY_C) kbd_push(144);
                    else if (ev.code == KEY_V) kbd_push(147);
                    else if (ev.code == KEY_F) kbd_push(148);
                    else if (ev.code == KEY_D) kbd_push(149);
                    else if (ev.code == KEY_R) kbd_push(150);
                    else if (ev.code == KEY_Z) kbd_push(g_keymap ? 153u : 152u);
                    else if (ev.code == KEY_Y) kbd_push(g_keymap ? 152u : 153u);
                    else if (ev.code == KEY_T) kbd_push(154);
                    else if (ev.code == KEY_W) kbd_push(155);
                    continue;
                }
                if (ev.code < 128) {
                    char c = 0;
                    if (g_keymap != 0 && g_altgr) c = ev_de_altgr[ev.code];
                    if (c == 0) {
                        const char *tbl = (g_keymap != 0) ? (g_shift ? ev_de_hi : ev_de_lo) : (g_shift ? ev_us_hi : ev_us_lo);
                        c = tbl[ev.code];
                    }
                    if (c != 0) kbd_push((uint32_t)(uint8_t)c);
                }
            } else if (ev.type == EV_REL) {
                if (ev.code == REL_X) {
                    int acc = g_ev_rem_x + ev.value * 3 * (int)g_ui_scale;
                    int dx = acc / 5;
                    g_ev_rem_x = acc - dx * 5;
                    if (dx != 0) {
                        g_mouse_x += dx;
                        if (g_mouse_x < 0) g_mouse_x = 0;
                        if (g_mouse_x >= (int32_t)g_fb_w) g_mouse_x = (int32_t)g_fb_w - 1;
                        g_mouse_moved = true;
                    }
                } else if (ev.code == REL_Y) {
                    int acc = g_ev_rem_y + ev.value * 3 * (int)g_ui_scale;
                    int dy = acc / 5;
                    g_ev_rem_y = acc - dy * 5;
                    if (dy != 0) {
                        g_mouse_y += dy;
                        if (g_mouse_y < 0) g_mouse_y = 0;
                        if (g_mouse_y >= (int32_t)g_fb_h) g_mouse_y = (int32_t)g_fb_h - 1;
                        g_mouse_moved = true;
                    }
                }
            } else if (ev.type == EV_ABS && g_ev_is_abs[i]) {
                if (ev.code == ABS_X && g_ev_abs_maxx[i] > g_ev_abs_minx[i]) {
                    int span = g_ev_abs_maxx[i] - g_ev_abs_minx[i];
                    if (g_ev_abs_valid_x[i]) {
                        int raw_dx = ev.value - g_ev_abs_x[i];
                        if (raw_dx > -(span / 4) && raw_dx < (span / 4)) {
                            /* Filter ±2-unit Synaptics capacitive jitter while keeping sub-pixel precision */
                            if (raw_dx > 2 || raw_dx < -2) {
                                int64_t denom = (int64_t)span * 2;
                                int64_t acc = (int64_t)g_ev_rem_x + (int64_t)raw_dx * (int64_t)g_fb_w;
                                int dx = (int)(acc / denom);
                                g_ev_rem_x = (int)(acc - (int64_t)dx * denom);
                                if (dx != 0) {
                                    g_mouse_x += dx;
                                    if (g_mouse_x < 0) g_mouse_x = 0;
                                    if (g_mouse_x >= (int32_t)g_fb_w) g_mouse_x = (int32_t)g_fb_w - 1;
                                    g_mouse_moved = true;
                                }
                            }
                        }
                    }
                    g_ev_abs_x[i] = ev.value;
                    g_ev_abs_valid_x[i] = true;
                } else if (ev.code == ABS_Y && g_ev_abs_maxy[i] > g_ev_abs_miny[i]) {
                    int span = g_ev_abs_maxy[i] - g_ev_abs_miny[i];
                    if (g_ev_abs_valid_y[i]) {
                        int raw_dy = ev.value - g_ev_abs_y[i];
                        if (raw_dy > -(span / 4) && raw_dy < (span / 4)) {
                            if (raw_dy > 2 || raw_dy < -2) {
                                int64_t denom = (int64_t)span * 2;
                                int64_t acc = (int64_t)g_ev_rem_y + (int64_t)raw_dy * (int64_t)g_fb_h;
                                int dy = (int)(acc / denom);
                                g_ev_rem_y = (int)(acc - (int64_t)dy * denom);
                                if (dy != 0) {
                                    g_mouse_y += dy;
                                    if (g_mouse_y < 0) g_mouse_y = 0;
                                    if (g_mouse_y >= (int32_t)g_fb_h) g_mouse_y = (int32_t)g_fb_h - 1;
                                    g_mouse_moved = true;
                                }
                            }
                        }
                    }
                    g_ev_abs_y[i] = ev.value;
                    g_ev_abs_valid_y[i] = true;
                }
            }
        }
    }
#endif
}

static void run_screenshot_script(void) {
    while (*g_screenshot_script == ' ') g_screenshot_script++;
    char op = *g_screenshot_script;
    if (op == '\0') {
        exit(hal_save_screenshot_to(g_screenshot_path) ? 0 : 1);
    }
    char *end = NULL;
    long a = strtol(++g_screenshot_script, &end, 10), b = 0;
    if (*end == ',') b = strtol(end + 1, &end, 10);
    g_screenshot_script = end;
    while (*g_screenshot_script != '\0' && *g_screenshot_script != ' ') g_screenshot_script++;
    if (op == 'k') { kbd_push((uint32_t)a); return; }
    if (op != 'm' && op != 'c' && op != 'r') return;
    g_mouse_x = (int32_t)a * (int32_t)g_ui_scale;
    g_mouse_y = (int32_t)b * (int32_t)g_ui_scale;
    g_mouse_moved = true;
    if (op == 'm') return;
    g_click_x = g_mouse_x; g_click_y = g_mouse_y;
    if (op == 'c') g_mouse_clicked = true; else g_mouse_rclicked = true;
}

uint32_t hal_poll_key(void) {
    poll_evdev();
    if (g_screenshot_path != NULL && g_screenshot_script != NULL) run_screenshot_script();
    if (g_kbd_tail == g_kbd_head) return 0;
    uint32_t k = g_kbd_ring[g_kbd_tail];
    g_kbd_tail = (g_kbd_tail + 1u) & (KBD_RING_SIZE - 1u);
    return k;
}
void hal_cpu_idle(void) {
#ifdef BLOODOS_SDL
    (void)SDL_WaitEventTimeout(NULL, 16);
#else
    if (g_ev_cnt <= 0) { usleep(8000); return; }
    struct pollfd pfds[MAX_EV_FDS];
    for (int i = 0; i < g_ev_cnt; i++) {
        pfds[i].fd = g_ev_fds[i];
        pfds[i].events = POLLIN;
        pfds[i].revents = 0;
    }
    (void)poll(pfds, (nfds_t)g_ev_cnt, 16);
#endif
}
uint32_t hal_mouse_x(void) { return (uint32_t)g_mouse_x / g_ui_scale; }
uint32_t hal_mouse_y(void) { return (uint32_t)g_mouse_y / g_ui_scale; }
uint32_t hal_click_x(void) { return (uint32_t)g_click_x / g_ui_scale; }
uint32_t hal_click_y(void) { return (uint32_t)g_click_y / g_ui_scale; }
uint32_t hal_mouse_buttons(void) { return g_mouse_buttons; }
uint32_t hal_mouse_moved(void)   { bool m = g_mouse_moved; g_mouse_moved = false; return m ? 1u : 0u; }
uint32_t hal_mouse_clicked(void) { bool c = g_mouse_clicked; g_mouse_clicked = false; return c ? 1u : 0u; }
uint32_t hal_mouse_rclicked(void) { bool c = g_mouse_rclicked; g_mouse_rclicked = false; return c ? 1u : 0u; }
uint32_t hal_get_keymap(void) { return g_keymap; }
void hal_set_keymap(uint32_t km) { g_keymap = km ? 1u : 0u; }

/* ---- Scratch Memory & BloodFS v2 Persistence (/var/lib/bloodos/bloodfs.img) ---- */
uint32_t hal_mem_read(uint32_t idx) { return (idx < sizeof(g_scratch_mem)) ? (uint32_t)g_scratch_mem[idx] : 0; }
void hal_mem_write(uint32_t idx, uint32_t val) { if (idx < sizeof(g_scratch_mem)) g_scratch_mem[idx] = (uint8_t)(val & 0xFFu); }

uint32_t hal_disk_present(void) { return 2u; } /* AHCI-backed ext4 */
uint32_t hal_disk_model_len(void) { return g_disk_model_len; }
uint32_t hal_disk_model_byte(uint32_t idx) { return (idx < g_disk_model_len) ? (uint32_t)(uint8_t)g_disk_model[idx] : 0; }
uint32_t hal_disk_gb(void) { return g_disk_gb; }
uint32_t hal_disk_saved_keymap(void) { return g_saved_keymap; }
uint32_t hal_get_tz(void) { return g_tz_enc; }
void hal_set_tz(uint32_t enc) { if (enc <= 26u) g_tz_enc = enc; }

uint32_t hal_disk_peek_sector(uint32_t lba, uint32_t dst_off) {
    if (dst_off > sizeof(g_scratch_mem) - 512u) return 0;
    int fd = open("/dev/sda", O_RDONLY);
    if (fd < 0) return 0;
    if (lseek(fd, (off_t)lba * 512, SEEK_SET) < 0) { close(fd); return 0; }
    ssize_t n = read(fd, &g_scratch_mem[dst_off], 512);
    close(fd);
    return (n == 512) ? 1u : 0u;
}

static uint8_t g_stage_meta[2048];
static uint8_t g_stage_data[131072];

uint32_t hal_disk_save(void) {
#ifdef BLOODOS_SDL
    const char *dir = "build";
    const char *tmp = "build/bloodfs_desktop.img.tmp";
    const char *dst = "build/bloodfs_desktop.img";
#else
    const char *dir = "/var/lib/bloodos";
    const char *tmp = "/var/lib/bloodos/bloodfs.img.tmp";
    const char *dst = "/var/lib/bloodos/bloodfs.img";
#endif
    mkdir(dir, 0755);
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    uint8_t hdr[16] = { 'B','L','D','8', 0 /* was: theme */, (uint8_t)(g_keymap ? 1u : 0u),
                        (uint8_t)(g_tz_enc <= 26u ? g_tz_enc : 13u), (uint8_t)g_brightness, 0 };
    bool ok = (fwrite(hdr, 1, 16, f) == 16 &&
               fwrite(&g_scratch_mem[1024], 1, 2048, f) == 2048 &&
               fwrite(&g_scratch_mem[4096], 1, 131072, f) == 131072 &&
               fflush(f) == 0 && fsync(fileno(f)) == 0);
    if (fclose(f) != 0) ok = false;
    if (!ok) { unlink(tmp); return 0; }
    if (rename(tmp, dst) != 0) return 0;
    return 1u;
}

uint32_t hal_disk_load(void) {
#ifdef BLOODOS_SDL
    FILE *f = fopen("build/bloodfs_desktop.img", "rb");
#else
    FILE *f = fopen("/var/lib/bloodos/bloodfs.img", "rb");
#endif
    if (!f) return 0;
    uint8_t hdr[16];
    if (fread(hdr, 1, 16, f) != 16 || memcmp(hdr, "BLD8", 4) != 0) { fclose(f); return 0; }
    if (fread(g_stage_meta, 1, 2048, f) != 2048 ||
        fread(g_stage_data, 1, 131072, f) != 131072) { fclose(f); return 0; }
    fclose(f);
    memcpy(&g_scratch_mem[1024], g_stage_meta, 2048);
    memcpy(&g_scratch_mem[4096], g_stage_data, 131072);
    g_saved_keymap = hdr[5] ? 1u : 0u;
    g_keymap       = g_saved_keymap;
    g_tz_enc       = (hdr[6] <= 26u) ? hdr[6] : 13u;
    g_brightness   = (hdr[7] >= 20u && hdr[7] <= 100u) ? hdr[7] : 100u;
    g_hw_backlight = linux_set_hw_backlight(g_brightness);
    return 1u;
}

/* ---- System & Hardware Info ---- */
uint32_t hal_cpu_brand_len(void) { return g_cpu_brand_len; }
uint32_t hal_cpu_brand_byte(uint32_t idx) { return (idx < g_cpu_brand_len) ? (uint32_t)(uint8_t)g_cpu_brand[idx] : 0; }
uint32_t hal_ram_usable_mb(void) { return g_ram_usable_mb; }
uint32_t hal_ram_total_mb(void)  { return g_ram_total_mb; }
uint32_t hal_memmap_count(void)  { return 1; }
uint64_t hal_memmap_base(uint32_t i) { (void)i; return 0x00100000ULL; }
uint64_t hal_memmap_len(uint32_t i)  { (void)i; return (uint64_t)g_ram_usable_mb * 1024ULL * 1024ULL; }
uint32_t hal_memmap_type(uint32_t i) { (void)i; return 0; }

uint32_t hal_pci_count(void) { return g_pci_count; }
uint32_t hal_pci_vendor(uint32_t i)   { return (i < g_pci_count) ? g_pci_devs[i].ven : 0; }
uint32_t hal_pci_device(uint32_t i)   { return (i < g_pci_count) ? g_pci_devs[i].dev : 0; }
uint32_t hal_pci_class(uint32_t i)    { return (i < g_pci_count) ? g_pci_devs[i].cls : 0; }
uint32_t hal_pci_subclass(uint32_t i) { return (i < g_pci_count) ? g_pci_devs[i].sub : 0; }
uint32_t hal_pci_bdf(uint32_t i) {
    if (i >= g_pci_count) return 0;
    return ((uint32_t)g_pci_devs[i].bus << 8) | ((uint32_t)g_pci_devs[i].slot << 3) | (uint32_t)g_pci_devs[i].func;
}

uint32_t hal_cpu_temp_c(void) {
    for (int i = 0; i < 6; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%d/temp1_input", i);
        FILE *f = fopen(path, "r");
        if (f) {
            long mv = 0;
            if (fscanf(f, "%ld", &mv) == 1 && mv >= 10000 && mv <= 120000) {
                fclose(f);
                return (uint32_t)(mv / 1000);
            }
            fclose(f);
        }
    }
    return 0;
}

uint32_t hal_battery_pct(void) {
    const char *paths[2] = { "/sys/class/power_supply/BAT0/capacity", "/sys/class/power_supply/BAT1/capacity" };
    for (int i = 0; i < 2; i++) {
        FILE *f = fopen(paths[i], "r");
        if (f) {
            unsigned int v = 0;
            int ok = (fscanf(f, "%u", &v) == 1);
            fclose(f);
            if (ok && v <= 100u) return v;
        }
    }
    return 255u;
}

uint32_t hal_battery_charging(void) {
    const char *paths[2] = { "/sys/class/power_supply/BAT0/status", "/sys/class/power_supply/BAT1/status" };
    for (int i = 0; i < 2; i++) {
        FILE *f = fopen(paths[i], "r");
        if (f) {
            char buf[32] = {0};
            if (fgets(buf, sizeof(buf), f)) {
                fclose(f);
                if (strncmp(buf, "Charging", 8) == 0 || strncmp(buf, "Full", 4) == 0) return 1u;
                return 0u;
            }
            fclose(f);
        }
    }
    return 0u;
}

/* ---- Wi-Fi & Live HTTPS Networking ---- */
uint32_t hal_net_is_wifi(void)  { return 1u; }
uint32_t hal_net_present(void)  { return 1u; }
uint32_t hal_net_last_err(void) { return g_net_err; }
uint32_t hal_net_ip(void) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return 0;
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, "wlan0", IFNAMSIZ - 1);
    uint32_t ip = 0;
    if (ioctl(fd, SIOCGIFADDR, &ifr) == 0) {
        struct sockaddr_in *sin = (struct sockaddr_in *)&ifr.ifr_addr;
        ip = ntohl(sin->sin_addr.s_addr);
    }
    close(fd);
    return ip;
}
uint32_t hal_net_dhcp(void)     { return hal_net_ip() != 0 ? 1u : 0u; }
uint32_t hal_net_gw(void)       { return 0; }
uint32_t hal_net_link_up(void) { return hal_net_ip() != 0 ? 1u : 0u; }
uint32_t hal_net_mac_byte(uint32_t idx) {
    if (idx >= 6) return 0;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return 0;
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, "wlan0", IFNAMSIZ - 1);
    uint32_t b = 0;
    if (ioctl(fd, SIOCGIFHWADDR, &ifr) == 0) b = (uint8_t)ifr.ifr_hwaddr.sa_data[idx];
    close(fd);
    return b;
}

static uint8_t g_http_raw[262144];

static int hex_val(uint8_t c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

static bool ci_prefix(const uint8_t *s, uint32_t rem, const char *lit) {
    uint32_t l = (uint32_t)strlen(lit);
    if (rem < l) return false;
    for (uint32_t i = 0; i < l; i++) {
        uint8_t a = s[i], b = (uint8_t)lit[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return false;
    }
    return true;
}

static bool ci_tag(const uint8_t *t, uint32_t tlen, const char *name) {
    uint32_t l = (uint32_t)strlen(name);
    if (tlen < l) return false;
    for (uint32_t i = 0; i < l; i++) {
        uint8_t a = t[i], b = (uint8_t)name[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return false;
    }
    if (tlen == l) return true;
    uint8_t nxt = t[l];
    return nxt == ' ' || nxt == '\t' || nxt == '\r' || nxt == '\n' || nxt == '/';
}

static uint32_t html_clean_for_bloodweb(const uint8_t *src, uint32_t slen, uint8_t *dst, uint32_t dcap) {
    uint32_t out = 0, i = 0;
    int skip_depth = 0;
    bool last_sp = true;
    while (i < slen && out + 2 < dcap) {
        if (src[i] == '<') {
            if (ci_prefix(src + i, slen - i, "<!--")) {
                i += 4;
                while (i + 2 < slen && !(src[i] == '-' && src[i + 1] == '-' && src[i + 2] == '>')) i++;
                i = (i + 2 < slen) ? (i + 3) : slen;
                continue;
            }
            uint32_t close = i + 1;
            while (close < slen && src[close] != '>') close++;
            if (close >= slen) break; /* truncated tag at end of 64KB buffer */
            uint32_t tlen = close - (i + 1);
            const uint8_t *t = src + i + 1;
            bool self_close = (tlen > 0 && t[tlen - 1] == '/');

            if (ci_tag(t, tlen, "head") || ci_tag(t, tlen, "script") ||
                ci_tag(t, tlen, "style") || ci_tag(t, tlen, "svg") ||
                ci_tag(t, tlen, "noscript") || ci_tag(t, tlen, "nav") ||
                ci_tag(t, tlen, "footer") || ci_tag(t, tlen, "aside") ||
                ci_tag(t, tlen, "form") || ci_tag(t, tlen, "select") ||
                ci_tag(t, tlen, "button")) {
                if (!self_close) skip_depth++;
            } else if (ci_tag(t, tlen, "/head") || ci_tag(t, tlen, "/script") ||
                       ci_tag(t, tlen, "/style") || ci_tag(t, tlen, "/svg") ||
                       ci_tag(t, tlen, "/noscript") || ci_tag(t, tlen, "/nav") ||
                       ci_tag(t, tlen, "/footer") || ci_tag(t, tlen, "/aside") ||
                       ci_tag(t, tlen, "/form") || ci_tag(t, tlen, "/select") ||
                       ci_tag(t, tlen, "/button")) {
                if (skip_depth > 0) skip_depth--;
            } else if (skip_depth == 0) {
                if (ci_tag(t, tlen, "a")) {
                    /* Extract exact href="..." or href='...' and emit minimal <a href="..."> */
                    for (uint32_t k = 1; k + 5 < tlen; k++) {
                        if (ci_prefix(t + k, tlen - k, "href=") &&
                            (t[k - 1] == ' ' || t[k - 1] == '\t' || t[k - 1] == '\n' || t[k - 1] == '\r')) {
                            uint32_t v = k + 5;
                            uint8_t q = t[v];
                            if (q == '"' || q == '\'') {
                                v++;
                                uint32_t ve = v;
                                while (ve < tlen && t[ve] != q) ve++;
                                uint32_t hlen = ve - v;
                                /* Skip #anchors and javascript: links */
                                if (hlen > 0 && t[v] != '#' && !ci_prefix(t + v, hlen, "javascript:")) {
                                    /* Unwrap DuckDuckGo Lite redirect ?uddg=<encoded_url> */
                                    uint8_t decoded[220];
                                    uint32_t dlen = 0;
                                    const uint8_t *hs = t + v;
                                    uint32_t uddg_pos = hlen;
                                    for (uint32_t u = 0; u + 5 < hlen; u++) {
                                        if (ci_prefix(hs + u, hlen - u, "uddg=")) { uddg_pos = u + 5; break; }
                                    }
                                    if (uddg_pos < hlen) {
                                        for (uint32_t u = uddg_pos; u < hlen && hs[u] != '&' && dlen < 200; u++) {
                                            if (hs[u] == '%' && u + 2 < hlen) {
                                                int hi = hex_val(hs[u + 1]), lo = hex_val(hs[u + 2]);
                                                if (hi >= 0 && lo >= 0) {
                                                    uint8_t ch = (uint8_t)((hi << 4) | lo);
                                                    if (ch >= 33 && ch <= 126 && ch != '"') decoded[dlen++] = ch;
                                                    u += 2;
                                                    continue;
                                                }
                                            }
                                            if (hs[u] >= 33 && hs[u] <= 126 && hs[u] != '"') decoded[dlen++] = hs[u];
                                        }
                                    } else {
                                        for (uint32_t u = 0; u < hlen && dlen < 200; u++) {
                                            if (hs[u] >= 33 && hs[u] <= 126 && hs[u] != '"') decoded[dlen++] = hs[u];
                                        }
                                    }
                                    if (dlen > 0 && out + 11 + dlen < dcap) {
                                        memcpy(dst + out, "<a href=\"", 9); out += 9;
                                        memcpy(dst + out, decoded, dlen); out += dlen;
                                        dst[out++] = '"'; dst[out++] = '>';
                                        last_sp = false;
                                    }
                                }
                            }
                            break;
                        }
                    }
                } else {
                    const char *emit = NULL;
                    if (ci_tag(t, tlen, "h1")) emit = "<h1>";
                    else if (ci_tag(t, tlen, "/h1")) emit = "</h1>";
                    else if (ci_tag(t, tlen, "h2")) emit = "<h2>";
                    else if (ci_tag(t, tlen, "/h2")) emit = "</h2>";
                    else if (ci_tag(t, tlen, "h3")) emit = "<h3>";
                    else if (ci_tag(t, tlen, "/h3")) emit = "</h3>";
                    else if (ci_tag(t, tlen, "p")) emit = "<p>";
                    else if (ci_tag(t, tlen, "/p")) emit = "</p>";
                    else if (ci_tag(t, tlen, "br")) emit = "<br>";
                    else if (ci_tag(t, tlen, "hr")) emit = "<hr>";
                    else if (ci_tag(t, tlen, "li")) emit = "<li>";
                    else if (ci_tag(t, tlen, "/li")) emit = "</li>";
                    else if (ci_tag(t, tlen, "ul")) emit = "<ul>";
                    else if (ci_tag(t, tlen, "/ul")) emit = "</ul>";
                    else if (ci_tag(t, tlen, "b") || ci_tag(t, tlen, "strong")) emit = "<b>";
                    else if (ci_tag(t, tlen, "/b") || ci_tag(t, tlen, "/strong")) emit = "</b>";
                    else if (ci_tag(t, tlen, "code") || ci_tag(t, tlen, "pre")) emit = "<code>";
                    else if (ci_tag(t, tlen, "/code") || ci_tag(t, tlen, "/pre")) emit = "</code>";
                    else if (ci_tag(t, tlen, "blockquote")) emit = "<blockquote>";
                    else if (ci_tag(t, tlen, "/blockquote")) emit = "</blockquote>";
                    else if (ci_tag(t, tlen, "tr")) emit = "<tr>";
                    else if (ci_tag(t, tlen, "/tr")) emit = "</tr>";
                    else if (ci_tag(t, tlen, "td")) emit = "<td>";
                    else if (ci_tag(t, tlen, "th")) emit = "<th>";
                    else if (ci_tag(t, tlen, "/th")) emit = "</th>";
                    else if (ci_tag(t, tlen, "/a")) emit = "</a>";
                    if (emit) {
                        uint32_t el = (uint32_t)strlen(emit);
                        if (out + el < dcap) {
                            memcpy(dst + out, emit, el);
                            out += el;
                            last_sp = false;
                        }
                    }
                }
            }
            i = close + 1;
        } else if (skip_depth > 0) {
            i++;
        } else {
            uint8_t c = src[i++];
            if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
                if (!last_sp && out < dcap) { dst[out++] = ' '; last_sp = true; }
            } else if (c >= 32 && c <= 126) {
                dst[out++] = c;
                last_sp = false;
            }
        }
    }
    return out;
}

uint32_t hal_net_http_get(uint32_t url_off, uint32_t url_len, uint32_t dst_off, uint32_t dst_cap) {
    if (url_off > sizeof(g_scratch_mem) || url_len > sizeof(g_scratch_mem) - url_off ||
        dst_off > sizeof(g_scratch_mem) || dst_cap > sizeof(g_scratch_mem) - dst_off ||
        url_len < 8u || url_len > 240u || dst_cap == 0) {
        g_net_err = 7; return 0xFFFFFFFFu;
    }
    if (hal_net_ip() == 0) { g_net_err = 2; return 0xFFFFFFFFu; }

    char url[256];
    for (uint32_t i = 0; i < url_len; i++) {
        uint8_t c = g_scratch_mem[url_off + i];
        if (c < 33 || c > 126 || c == '\'' || c == '"' || c == ';' || c == '|' || c == '$' || c == '`') {
            g_net_err = 7; return 0xFFFFFFFFu;
        }
        url[i] = (char)c;
    }
    url[url_len] = '\0';
    if (strncasecmp(url, "http://", 7) != 0 && strncasecmp(url, "https://", 8) != 0) {
        g_net_err = 7; return 0xFFFFFFFFu;
    }

    int pipefd[2];
    if (pipe(pipefd) != 0) { g_net_err = 6; return 0xFFFFFFFFu; }
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]); close(pipefd[1]);
        g_net_err = 6; return 0xFFFFFFFFu;
    }
    if (pid == 0) {
        signal(SIGPIPE, SIG_DFL);
        close(pipefd[0]);
        if (pipefd[1] != STDOUT_FILENO) {
            dup2(pipefd[1], STDOUT_FILENO);
            close(pipefd[1]);
        }
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, STDERR_FILENO); close(devnull); }
        execlp("curl", "curl", "-sSLg", "--max-time", "8", "--max-redirs", "5",
               "--proto", "=http,https", "--proto-redir", "=http,https",
               "-A", "Mozilla/5.0 (BloodOS 1.3)", "--", url, (char *)NULL);
        execlp("wget", "wget", "-q", "-T", "8", "--max-redirect=5", "-O", "-", "--", url, (char *)NULL);
        _exit(127);
    }
    close(pipefd[1]);
    uint32_t raw_got = 0;
    while (raw_got < sizeof(g_http_raw)) {
        ssize_t n = read(pipefd[0], g_http_raw + raw_got, sizeof(g_http_raw) - raw_got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        raw_got += (uint32_t)n;
    }
    close(pipefd[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (raw_got == 0) { g_net_err = 6; return 0xFFFFFFFFu; }
    g_net_err = 0;
    return html_clean_for_bloodweb(g_http_raw, raw_got, &g_scratch_mem[dst_off], dst_cap);
}

/* ---- Wi-Fi Scanner & Switcher (iw / iwlist + wpa_cli, zero shell) ---- */
#define WIFI_MAX_SSIDS    16u
#define WIFI_MAX_SSID_LEN 63u

struct WifiAp {
    char     ssid[WIFI_MAX_SSID_LEN + 1u];
    uint32_t len;
    uint32_t rssi; /* 0..100% */
};

static struct WifiAp g_wifi_aps[WIFI_MAX_SSIDS];
static uint32_t      g_wifi_ap_count = 0u;
static char          g_wifi_scan_buf[65536];

static void secure_zero(void *p, size_t n) {
    volatile uint8_t *vp = (volatile uint8_t *)p;
    for (size_t i = 0; i < n; i++) vp[i] = 0u;
}

static bool wifi_valid_iface_name(const char *s) {
    if (!s || s[0] == '\0' || s[0] == '-') return false;
    size_t n = 0;
    for (; s[n] != '\0'; n++) {
        char c = s[n];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return (n > 0 && n < IFNAMSIZ);
}

static void wifi_get_iface(char *out, size_t cap) {
    if (access("/sys/class/net/wlan0", F_OK) == 0) {
        snprintf(out, cap, "wlan0");
        return;
    }
    DIR *d = opendir("/sys/class/net");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (!wifi_valid_iface_name(de->d_name)) continue;
            char p[128];
            snprintf(p, sizeof(p), "/sys/class/net/%s/wireless", de->d_name);
            if (access(p, F_OK) == 0) {
                snprintf(out, cap, "%s", de->d_name);
                closedir(d);
                return;
            }
        }
        closedir(d);
    }
    snprintf(out, cap, "wlan0");
}

static ssize_t run_cmd_capture(const char *const argv[], char *out, size_t out_cap,
                               uint32_t timeout_ms, int *exit_code) {
    if (exit_code) *exit_code = -1;
    if (out && out_cap > 0) out[0] = '\0';

    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        signal(SIGPIPE, SIG_DFL);
        close(pipefd[0]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull != pipefd[1] && devnull > STDERR_FILENO) close(devnull);
        }
        if (pipefd[1] != STDOUT_FILENO) {
            dup2(pipefd[1], STDOUT_FILENO);
            close(pipefd[1]);
        }
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }

    close(pipefd[1]);
    int fl = fcntl(pipefd[0], F_GETFL, 0);
    if (fl >= 0) (void)fcntl(pipefd[0], F_SETFL, fl | O_NONBLOCK);

    size_t got = 0;
    bool timed_out = false;
    uint64_t deadline = hal_ticks_ms() + (uint64_t)timeout_ms;

    for (;;) {
        uint64_t now = hal_ticks_ms();
        if (now >= deadline) { timed_out = true; break; }
        uint64_t rem64 = deadline - now;
        int rem = (rem64 > 60000ULL) ? 60000 : (int)rem64;

        struct pollfd pfd;
        pfd.fd = pipefd[0];
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, rem);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) { timed_out = true; break; }
        if (pfd.revents & (POLLIN | POLLHUP | POLLERR)) {
            char chunk[512];
            ssize_t n = read(pipefd[0], chunk, sizeof(chunk));
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
                break;
            }
            if (n == 0) break;
            if (out && out_cap > 1u && got < out_cap - 1u) {
                size_t avail = (out_cap - 1u) - got;
                size_t copy = ((size_t)n < avail) ? (size_t)n : avail;
                memcpy(out + got, chunk, copy);
                got += copy;
            }
        }
    }

    close(pipefd[0]);
    if (out && out_cap > 0u) out[got] = '\0';

    int status = 0;
    pid_t wr = waitpid(pid, &status, WNOHANG);
    if (wr == 0) {
        if (timed_out) {
            (void)kill(pid, SIGTERM);
        }
        uint64_t grace_end = hal_ticks_ms() + (timed_out ? 100ULL : 250ULL);
        while (wr == 0 && hal_ticks_ms() < grace_end) {
            hal_delay_ms(10u);
            wr = waitpid(pid, &status, WNOHANG);
        }
        if (wr == 0) {
            (void)kill(pid, SIGTERM);
            hal_delay_ms(20u);
            wr = waitpid(pid, &status, WNOHANG);
        }
        if (wr == 0) {
            (void)kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        }
    } else if (wr < 0) {
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }

    if (exit_code) {
        *exit_code = (!timed_out && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
    }
    return timed_out ? -1 : (ssize_t)got;
}

static uint32_t wifi_dbm_to_pct(long dbm) {
    if (dbm <= -100L) return 0u;
    if (dbm >= -50L)  return 100u;
    return (uint32_t)(2L * (dbm + 100L));
}

static void wifi_add_ap(const char *ssid, uint32_t len, uint32_t rssi) {
    if (len == 0u) return;
    if (len > WIFI_MAX_SSID_LEN) len = WIFI_MAX_SSID_LEN;
    if (rssi > 100u) rssi = 100u;

    for (uint32_t i = 0; i < g_wifi_ap_count; i++) {
        if (g_wifi_aps[i].len == len && memcmp(g_wifi_aps[i].ssid, ssid, len) == 0) {
            if (rssi > g_wifi_aps[i].rssi) g_wifi_aps[i].rssi = rssi;
            return;
        }
    }

    uint32_t slot = g_wifi_ap_count;
    if (g_wifi_ap_count < WIFI_MAX_SSIDS) {
        g_wifi_ap_count++;
    } else {
        uint32_t min_idx = 0u;
        for (uint32_t i = 1u; i < WIFI_MAX_SSIDS; i++) {
            if (g_wifi_aps[i].rssi < g_wifi_aps[min_idx].rssi) min_idx = i;
        }
        if (rssi <= g_wifi_aps[min_idx].rssi) return;
        slot = min_idx;
    }
    memcpy(g_wifi_aps[slot].ssid, ssid, len);
    g_wifi_aps[slot].ssid[len] = '\0';
    g_wifi_aps[slot].len = len;
    g_wifi_aps[slot].rssi = rssi;
}

static void wifi_sort_aps(void) {
    for (uint32_t i = 1u; i < g_wifi_ap_count; i++) {
        struct WifiAp key = g_wifi_aps[i];
        uint32_t j = i;
        while (j > 0u && g_wifi_aps[j - 1u].rssi < key.rssi) {
            g_wifi_aps[j] = g_wifi_aps[j - 1u];
            j--;
        }
        g_wifi_aps[j] = key;
    }
}

static uint32_t wifi_copy_printable(char *dst, size_t dst_cap, const char *src, size_t slen) {
    while (slen > 0u && (src[slen - 1u] == '\r' || src[slen - 1u] == '\n')) slen--;
    if (slen == 0u) return 0u;
    if (slen >= 4u && memcmp(src, "\\x00", 4) == 0) return 0u;
    uint32_t out = 0u;
    for (size_t i = 0; i < slen && out + 1u < dst_cap; i++) {
        uint8_t c = (uint8_t)src[i];
        if (c >= 32u && c <= 126u) dst[out++] = (char)c;
    }
    dst[out] = '\0';
    return out;
}

static const char *find_substr_in_line(const char *start, const char *end, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0u || (size_t)(end - start) < nlen) return NULL;
    for (const char *p = start; p + nlen <= end; p++) {
        if (memcmp(p, needle, nlen) == 0) return p;
    }
    return NULL;
}

static void parse_iw_scan(const char *buf) {
    char cur_ssid[WIFI_MAX_SSID_LEN + 1u];
    uint32_t cur_len = 0u;
    uint32_t cur_rssi = 50u;
    bool in_bss = false;

    const char *p = buf;
    while (*p != '\0') {
        const char *eol = p;
        while (*eol != '\0' && *eol != '\n') eol++;

        if ((size_t)(eol - p) >= 4u && memcmp(p, "BSS ", 4) == 0) {
            if (in_bss && cur_len > 0u) wifi_add_ap(cur_ssid, cur_len, cur_rssi);
            in_bss = true;
            cur_len = 0u;
            cur_rssi = 50u;
        } else if (in_bss) {
            const char *s = p;
            while (s < eol && (*s == ' ' || *s == '\t')) s++;
            size_t rem = (size_t)(eol - s);
            if (cur_len == 0u && rem > 6u && memcmp(s, "SSID: ", 6) == 0) {
                cur_len = wifi_copy_printable(cur_ssid, sizeof(cur_ssid), s + 6, rem - 6u);
            } else if (rem > 8u && memcmp(s, "signal: ", 8) == 0) {
                char *endp = NULL;
                long dbm = strtol(s + 8, &endp, 10);
                if (endp != s + 8) cur_rssi = wifi_dbm_to_pct(dbm);
            }
        }
        p = (*eol == '\n') ? (eol + 1) : eol;
    }
    if (in_bss && cur_len > 0u) wifi_add_ap(cur_ssid, cur_len, cur_rssi);
}

static void parse_iwlist_scan(const char *buf) {
    char cur_ssid[WIFI_MAX_SSID_LEN + 1u];
    uint32_t cur_len = 0u;
    uint32_t cur_rssi = 50u;
    bool in_cell = false;
    bool has_qual = false;

    const char *p = buf;
    while (*p != '\0') {
        const char *eol = p;
        while (*eol != '\0' && *eol != '\n') eol++;

        const char *s = p;
        while (s < eol && (*s == ' ' || *s == '\t')) s++;
        size_t rem = (size_t)(eol - s);

        if (rem >= 5u && memcmp(s, "Cell ", 5) == 0) {
            if (in_cell && cur_len > 0u) wifi_add_ap(cur_ssid, cur_len, cur_rssi);
            in_cell = true;
            cur_len = 0u;
            cur_rssi = 50u;
            has_qual = false;
        } else if (in_cell) {
            if (rem >= 8u && memcmp(s, "ESSID:\"", 7) == 0) {
                const char *val = s + 7;
                const char *q = eol;
                while (q > val && q[-1] != '"') q--;
                if (q > val && q[-1] == '"') {
                    cur_len = wifi_copy_printable(cur_ssid, sizeof(cur_ssid), val, (size_t)((q - 1) - val));
                }
            } else {
                const char *qp = find_substr_in_line(s, eol, "Quality=");
                if (qp) {
                    char *end1 = NULL, *end2 = NULL;
                    long num = strtol(qp + 8, &end1, 10);
                    if (end1 != qp + 8 && end1 < eol && *end1 == '/') {
                        long den = strtol(end1 + 1, &end2, 10);
                        if (end2 != end1 + 1 && den > 0L && num >= 0L) {
                            long pct = (num * 100L) / den;
                            if (pct > 100L) pct = 100L;
                            cur_rssi = (uint32_t)pct;
                            has_qual = true;
                        }
                    }
                }
                if (!has_qual) {
                    const char *sp = find_substr_in_line(s, eol, "Signal level=");
                    if (sp) {
                        char *endp = NULL;
                        long val = strtol(sp + 13, &endp, 10);
                        if (endp != sp + 13) {
                            if (val < 0L) cur_rssi = wifi_dbm_to_pct(val);
                            else if (val <= 100L) cur_rssi = (uint32_t)val;
                        }
                    }
                }
            }
        }
        p = (*eol == '\n') ? (eol + 1) : eol;
    }
    if (in_cell && cur_len > 0u) wifi_add_ap(cur_ssid, cur_len, cur_rssi);
}

uint32_t hal_wifi_scan(void) {
    g_wifi_ap_count = 0u;

    char iface[IFNAMSIZ];
    wifi_get_iface(iface, sizeof(iface));

    uint64_t deadline = hal_ticks_ms() + 3000ULL;
    int ec = -1;
    const char *argv_iw[] = { "iw", "dev", iface, "scan", NULL };
    ssize_t n = run_cmd_capture(argv_iw, g_wifi_scan_buf, sizeof(g_wifi_scan_buf), 3000u, &ec);
    if (n > 0 && ec == 0) {
        parse_iw_scan(g_wifi_scan_buf);
    }
    if (g_wifi_ap_count == 0u) {
        uint64_t now = hal_ticks_ms();
        if (now < deadline) {
            uint32_t rem = (uint32_t)(deadline - now);
            if (rem > 1000u) rem = 1000u;
            const char *argv_dump[] = { "iw", "dev", iface, "scan", "dump", NULL };
            n = run_cmd_capture(argv_dump, g_wifi_scan_buf, sizeof(g_wifi_scan_buf), rem, &ec);
            if (n > 0 && ec == 0) {
                parse_iw_scan(g_wifi_scan_buf);
            }
        }
    }
    if (g_wifi_ap_count == 0u) {
        uint64_t now = hal_ticks_ms();
        if (now < deadline) {
            uint32_t rem = (uint32_t)(deadline - now);
            const char *argv_iwlist[] = { "iwlist", iface, "scan", NULL };
            n = run_cmd_capture(argv_iwlist, g_wifi_scan_buf, sizeof(g_wifi_scan_buf), rem, &ec);
            if (n > 0 && ec == 0) {
                parse_iwlist_scan(g_wifi_scan_buf);
            }
        }
    }

    wifi_sort_aps();
    return g_wifi_ap_count;
}

/* ---- Real CPU Load (/proc/stat delta) ---- */
static uint64_t g_cpu_prev_busy = 0;
static uint64_t g_cpu_prev_total = 0;
static uint32_t g_cpu_last_pct = 1;

uint32_t hal_cpu_load_pct(void) {
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return g_cpu_last_pct;
    unsigned long long u = 0, n = 0, s = 0, id = 0, io = 0, irq = 0, sirq = 0, st = 0;
    int got = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                     &u, &n, &s, &id, &io, &irq, &sirq, &st);
    fclose(f);
    if (got < 4) return g_cpu_last_pct;
    uint64_t busy = (uint64_t)(u + n + s + irq + sirq + st);
    uint64_t total = busy + (uint64_t)(id + io);
    if (g_cpu_prev_total > 0 && total > g_cpu_prev_total) {
        uint64_t dt = total - g_cpu_prev_total;
        uint64_t db = (busy >= g_cpu_prev_busy) ? (busy - g_cpu_prev_busy) : 0;
        if (db > dt) db = dt;
        uint32_t pct = (uint32_t)((db * 100ULL) / dt);
        if (pct > 100u) pct = 100u;
        g_cpu_last_pct = pct;
    }
    g_cpu_prev_busy = busy;
    g_cpu_prev_total = total;
    return g_cpu_last_pct;
}

/* ---- Full-Web Browser Handoff (Cage Wayland + BadWolf WebKitGTK) ---- */
uint32_t hal_launch_browser(uint32_t url_off, uint32_t url_len) {
    char url[256];
    bool valid_url = false;
    if (url_off <= sizeof(g_scratch_mem) && url_len <= sizeof(g_scratch_mem) - url_off &&
        url_len >= 8u && url_len < sizeof(url) - 1u) {
        valid_url = true;
        for (uint32_t i = 0; i < url_len; i++) {
            uint8_t c = g_scratch_mem[url_off + i];
            if (c < 33u || c > 126u || c == '\'' || c == '"' || c == ';' || c == '|' || c == '$' || c == '`') {
                valid_url = false;
                break;
            }
            url[i] = (char)c;
        }
        if (valid_url) {
            url[url_len] = '\0';
            if (strncasecmp(url, "http://", 7) != 0 && strncasecmp(url, "https://", 8) != 0) {
                valid_url = false;
            }
        }
    }
    if (!valid_url) {
        strcpy(url, "https://duckduckgo.com");
    }

    /* Release evdev & VT graphics mode cleanly (clear tty first so no console text flashes) */
    for (int i = 0; i < g_ev_cnt; i++) (void)ioctl(g_ev_fds[i], EVIOCGRAB, 0);
    if (g_tty_fd >= 0) {
        const char *cls = "\033[2J\033[H\033[?25l";
        (void)write(g_tty_fd, cls, 13);
        (void)ioctl(g_tty_fd, KDSETMODE, KD_TEXT);
    }

    (void)mkdir("/tmp/bloodos-run", 0700);
    (void)chmod("/tmp/bloodos-run", 0700);
    pid_t pid = fork();
    if (pid < 0) {
        if (g_tty_fd >= 0) (void)ioctl(g_tty_fd, KDSETMODE, KD_GRAPHICS);
        for (int i = 0; i < g_ev_cnt; i++) (void)ioctl(g_ev_fds[i], EVIOCGRAB, 1);
        hal_present();
        return 0u;
    }
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        setenv("XDG_RUNTIME_DIR", "/tmp/bloodos-run", 1);
        setenv("XDG_VTNR", "1", 0);
        setenv("SEATD_SOCK", "/run/seatd.sock", 0);
        setenv("WLR_RENDERER", "pixman", 1);
        setenv("GDK_BACKEND", "wayland", 1);
        setenv("MOZ_ENABLE_WAYLAND", "1", 1);
        setenv("GTK_THEME", "Adwaita:dark", 1);
        setenv("NO_AT_BRIDGE", "1", 1);
        setenv("WEBKIT_DISABLE_COMPOSITING_MODE", "1", 1);
        setenv("XKB_DEFAULT_LAYOUT", (g_keymap != 0) ? "de" : "us", 1);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) { dup2(dn, STDIN_FILENO); if (dn > 2) close(dn); }
        int lf = open("/tmp/bloodos-cage.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (lf >= 0) {
            dup2(lf, STDOUT_FILENO);
            dup2(lf, STDERR_FILENO);
            if (lf > 2) close(lf);
        }
        if (access("/usr/bin/firefox-esr", X_OK) == 0) {
            execlp("cage", "cage", "-s", "--", "firefox-esr", url, (char *)NULL);
        }
        execlp("cage", "cage", "-s", "--", "badwolf", url, (char *)NULL);
        _exit(127);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

    /* Reclaim VT graphics mode + evdev grabs and flush stale input events */
    if (g_tty_fd >= 0) {
        const char *hide_cur = "\033[?25l";
        (void)write(g_tty_fd, hide_cur, 6);
        (void)ioctl(g_tty_fd, KDSETMODE, KD_GRAPHICS);
    }
    struct input_event ev;
    for (int i = 0; i < g_ev_cnt; i++) {
        (void)ioctl(g_ev_fds[i], EVIOCGRAB, 1);
        while (read(g_ev_fds[i], &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {}
        g_ev_abs_valid_x[i] = false;
        g_ev_abs_valid_y[i] = false;
    }
    g_shift = false; g_ctrl = false; g_altgr = false;
    g_kbd_head = 0; g_kbd_tail = 0;
    g_mouse_buttons = 0; g_ev_rem_x = 0; g_ev_rem_y = 0;
    g_mouse_clicked = false; g_mouse_rclicked = false; g_mouse_moved = false;
    g_cur_drawn_x = -1; g_cur_drawn_y = -1;
    g_hw_backlight = linux_set_hw_backlight(g_brightness);
    hal_present();

    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 1u : 0u;
}

/* ---- Embedded Live Browser inside BloodWeb (Xvfb -fbdir mmap + XTest input) ---- */
static uint8_t  *g_xvfb_map = NULL;
static uint32_t  g_xvfb_pix_off = 0;
static uint32_t  g_xvfb_w = 0, g_xvfb_h = 0, g_xvfb_bpl = 0;
static int       g_web_in_fd = -1;

static uint32_t rd_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void spawn_detached_x11_app(const char *const argv[]) {
    pid_t p1 = fork();
    if (p1 == 0) {
        pid_t p2 = fork();
        if (p2 == 0) {
            signal(SIGINT, SIG_DFL); signal(SIGQUIT, SIG_DFL); signal(SIGTERM, SIG_DFL); signal(SIGPIPE, SIG_DFL);
            setenv("DISPLAY", ":99", 1);
            setenv("XDG_RUNTIME_DIR", "/tmp/bloodos-run", 1);
            setenv("MOZ_ENABLE_WAYLAND", "0", 1);
            setenv("GDK_BACKEND", "x11", 1);
            setenv("GDK_SCALE", g_ui_scale == 2u ? "2" : "1", 1);
            setenv("GTK_THEME", "Adwaita:dark", 1);
            setenv("NO_AT_BRIDGE", "1", 1);
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
            execvp(argv[0], (char *const *)argv);
            _exit(127);
        }
        _exit(0);
    } else if (p1 > 0) {
        int st = 0;
        while (waitpid(p1, &st, 0) < 0 && errno == EINTR) {}
    }
}

uint32_t hal_web_embed_start(uint32_t w, uint32_t h, uint32_t url_off, uint32_t url_len) {
    if (w < 320u) w = 320u;
    if (h < 200u) h = 200u;
    w *= g_ui_scale;    /* the embedded X screen matches physical pixels; GDK_SCALE enlarges the page */
    h *= g_ui_scale;
    if (w > 3840u) w = 3840u;
    if (h > 2160u) h = 2160u;

    char url[256];
    bool valid_url = false;
    if (url_off <= sizeof(g_scratch_mem) && url_len <= sizeof(g_scratch_mem) - url_off &&
        url_len >= 8u && url_len < sizeof(url) - 1u) {
        valid_url = true;
        for (uint32_t i = 0; i < url_len; i++) {
            uint8_t c = g_scratch_mem[url_off + i];
            if (c < 33u || c > 126u || c == '\'' || c == '"' || c == ';' || c == '|' || c == '$' || c == '`') {
                valid_url = false; break;
            }
            url[i] = (char)c;
        }
        if (valid_url) {
            url[url_len] = '\0';
            if (strncasecmp(url, "http://", 7) != 0 && strncasecmp(url, "https://", 8) != 0) valid_url = false;
        }
    }
    if (!valid_url) strcpy(url, "https://duckduckgo.com");

    if (g_xvfb_map != NULL) {
        if (valid_url) {
            const char *nav[] = { "firefox-esr", "--new-tab", url, NULL };
            spawn_detached_x11_app(nav);
        }
        return 1u;
    }

    (void)mkdir("/tmp/bloodos-run", 0700);
    (void)mkdir("/tmp/bloodweb_fb", 0755);
    unlink("/tmp/bloodweb_fb/Xvfb_screen0");

    char geom[32];
    snprintf(geom, sizeof(geom), "%ux%ux24", w, h);
    const char *xvfb_argv[] = { "Xvfb", ":99", "-screen", "0", geom, "-fbdir", "/tmp/bloodweb_fb", "-nolisten", "tcp", NULL };
    spawn_detached_x11_app(xvfb_argv);

    /* Wait up to 3.0s for Xvfb_screen0 to be fully written & have a valid XWD v7 32bpp header */
    uint8_t *m = NULL;
    uint32_t pw = 0, ph = 0, bpl = 0;
    size_t poff = 0;
    for (int tries = 0; tries < 60; tries++) {
        int fd = open("/tmp/bloodweb_fb/Xvfb_screen0", O_RDONLY | O_CLOEXEC);
        struct stat st;
        if (fd >= 0 && fstat(fd, &st) == 0 && st.st_size >= 128) {
            uint8_t hdr[100];
            if (read(fd, hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr)) {
                uint32_t hdr_sz  = rd_be32(hdr + 0);
                uint32_t ver     = rd_be32(hdr + 4);
                uint32_t tpw     = rd_be32(hdr + 16);
                uint32_t tph     = rd_be32(hdr + 20);
                uint32_t bpp     = rd_be32(hdr + 44);
                uint32_t tbpl    = rd_be32(hdr + 48);
                uint32_t ncolors = rd_be32(hdr + 76);
                uint64_t tpoff   = (uint64_t)hdr_sz + (uint64_t)ncolors * 12ULL;
                uint64_t fsz     = (uint64_t)st.st_size;
                if (hdr_sz >= 100u && ver == 7u && bpp == 32u &&
                    tpw > 0u && tpw <= 4096u && tph > 0u && tph <= 4096u &&
                    (uint64_t)tbpl >= (uint64_t)tpw * 4ULL &&
                    (tpoff & 3ULL) == 0ULL && (tbpl & 3u) == 0u &&
                    tpoff <= fsz && (uint64_t)tph * (uint64_t)tbpl <= fsz - tpoff) {
                    uint8_t *cand = (uint8_t *)mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);
                    if (cand != MAP_FAILED) {
                        m = cand; pw = tpw; ph = tph; bpl = tbpl; poff = (size_t)tpoff;
                        close(fd);
                        break;
                    }
                }
            }
        }
        if (fd >= 0) close(fd);
        hal_delay_ms(50);
    }
    if (!m) return 0u;

    g_xvfb_map = m;
    g_xvfb_pix_off = (uint32_t)poff;
    g_xvfb_w = pw;
    g_xvfb_h = ph;
    g_xvfb_bpl = bpl;

    /* Spawn zero-latency XTest input bridge (double-forked so zero zombies) */
    int pfd[2];
    if (pipe(pfd) == 0) {
        pid_t ip1 = fork();
        if (ip1 == 0) {
            pid_t ip2 = fork();
            if (ip2 == 0) {
                signal(SIGINT, SIG_DFL); signal(SIGQUIT, SIG_DFL); signal(SIGTERM, SIG_DFL); signal(SIGPIPE, SIG_DFL);
                close(pfd[1]);
                dup2(pfd[0], STDIN_FILENO);
                if (pfd[0] > 2) close(pfd[0]);
                int dn = open("/dev/null", O_WRONLY);
                if (dn >= 0) { dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
                execl("/usr/local/bin/bloodweb-input", "bloodweb-input", (char *)NULL);
                _exit(127);
            }
            _exit(0);
        }
        close(pfd[0]);
        if (ip1 > 0) {
            int st2 = 0;
            while (waitpid(ip1, &st2, 0) < 0 && errno == EINTR) {}
            int fl = fcntl(pfd[1], F_GETFL, 0);
            if (fl >= 0) (void)fcntl(pfd[1], F_SETFL, fl | O_NONBLOCK);
            (void)fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
            g_web_in_fd = pfd[1];
        } else {
            close(pfd[1]);
        }
    }

    /* Launch Firefox ESR frameless kiosk filling the exact BloodWeb viewport */
    char ws[16], hs[16];
    snprintf(ws, sizeof(ws), "%u", w / g_ui_scale);
    snprintf(hs, sizeof(hs), "%u", h / g_ui_scale);
    const char *ff[] = { "firefox-esr", "--kiosk", "--width", ws, "--height", hs, url, NULL };
    spawn_detached_x11_app(ff);
    return 1u;
}

uint32_t hal_web_embed_active(void) {
    return (g_xvfb_map != NULL) ? 1u : 0u;
}

void hal_web_embed_blit(uint32_t dst_x, uint32_t dst_y, uint32_t dst_w, uint32_t dst_h) {
    dst_x *= g_ui_scale; dst_y *= g_ui_scale; dst_w *= g_ui_scale; dst_h *= g_ui_scale;
    if (!g_xvfb_map || dst_x >= g_fb_w || dst_y >= g_fb_h || dst_w == 0u || dst_h == 0u) return;
    uint32_t cw = dst_w;
    if (cw > g_xvfb_w) cw = g_xvfb_w;
    if (cw > g_fb_w - dst_x) cw = g_fb_w - dst_x;
    uint32_t ch = dst_h;
    if (ch > g_xvfb_h) ch = g_xvfb_h;
    if (ch > g_fb_h - dst_y) ch = g_fb_h - dst_y;

    const uint8_t *src_base = g_xvfb_map + g_xvfb_pix_off;
    for (uint32_t y = 0; y < ch; y++) {
        const uint32_t *srow = (const uint32_t *)(src_base + (size_t)y * (size_t)g_xvfb_bpl);
        uint32_t *drow = g_backbuf + (size_t)(dst_y + y) * (size_t)g_fb_w + dst_x;
        for (uint32_t x = 0; x < cw; x++) {
            drow[x] = srow[x] & 0x00FFFFFFu;
        }
    }
}

void hal_web_embed_mouse(uint32_t type, uint32_t x, uint32_t y, uint32_t btn) {
    if (g_web_in_fd < 0) return;
    struct { uint32_t type; int32_t a; int32_t b; uint32_t c; } pkt;
    pkt.type = type;
    pkt.a = (int32_t)(x * g_ui_scale);
    pkt.b = (int32_t)(y * g_ui_scale);
    pkt.c = btn;
    (void)write(g_web_in_fd, &pkt, sizeof(pkt));
}

void hal_web_embed_key(uint32_t key) {
    if (g_web_in_fd < 0) return;
    struct { uint32_t type; int32_t a; int32_t b; uint32_t c; } pkt;
    pkt.type = 3u;
    pkt.a = (int32_t)key;
    pkt.b = 0;
    pkt.c = 0u;
    (void)write(g_web_in_fd, &pkt, sizeof(pkt));
}

uint32_t hal_launch_mail(void) {
    const char *cands[2] = {
        "apps/bloodmail-bin/Bloodmail/bloodmail",
        "/usr/local/bin/bloodmail"
    };
    const char *bin = NULL;
    for (int i = 0; i < 2; i++) {
        if (access(cands[i], X_OK) == 0) { bin = cands[i]; break; }
    }
    if (!bin) return 0u;

    pid_t p1 = fork();
    if (p1 == 0) {
        pid_t p2 = fork();
        if (p2 == 0) {
            signal(SIGINT, SIG_DFL); signal(SIGQUIT, SIG_DFL); signal(SIGTERM, SIG_DFL); signal(SIGPIPE, SIG_DFL);
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
            execl(bin, "bloodmail", (char *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (p1 > 0) {
        int st = 0;
        while (waitpid(p1, &st, 0) < 0 && errno == EINTR) {}
        return 1u;
    }
    return 0u;
}

/* Bloodyfiles needs a desktop around it, so only the windowed build has it. */
uint32_t hal_launch_files(void) {
#ifdef BLOODOS_SDL
    char bin[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", bin, sizeof(bin) - 64);
    if (n <= 0) return 0u;
    bin[n] = '\0';
    for (int up = 0; up < 2; up++) { /* <project>/build/bloodos-desktop -> <project> */
        char *cut = strrchr(bin, '/');
        if (!cut) return 0u;
        *cut = '\0';
    }
    strcat(bin, "/apps/bloodyfiles/build/bloodyfiles");
    if (access(bin, X_OK) != 0) return 0u;
    pid_t p1 = fork();
    if (p1 == 0) {
        if (fork() == 0) {
            setsid();
            signal(SIGINT, SIG_DFL); signal(SIGQUIT, SIG_DFL); signal(SIGTERM, SIG_DFL); signal(SIGPIPE, SIG_DFL);
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
            execl(bin, "bloodyfiles", (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    if (p1 < 0) return 0u;
    int st = 0;
    while (waitpid(p1, &st, 0) < 0 && errno == EINTR) {}
    return 1u;
#else
    return 0u;
#endif
}

uint32_t hal_wifi_ssid_count(void) { return g_wifi_ap_count; }

uint32_t hal_wifi_ssid_len(uint32_t idx) {
    return (idx < g_wifi_ap_count) ? g_wifi_aps[idx].len : 0u;
}

uint32_t hal_wifi_ssid_byte(uint32_t idx, uint32_t off) {
    if (idx >= g_wifi_ap_count || off >= g_wifi_aps[idx].len) return 0u;
    return (uint32_t)(uint8_t)g_wifi_aps[idx].ssid[off];
}

uint32_t hal_wifi_rssi(uint32_t idx) {
    return (idx < g_wifi_ap_count) ? g_wifi_aps[idx].rssi : 0u;
}

static bool extract_last_line(const char *buf, char *out, size_t out_cap) {
    const char *last_s = NULL, *last_e = NULL;
    const char *p = buf;
    while (*p != '\0') {
        const char *e = p;
        while (*e != '\0' && *e != '\n') e++;
        const char *s = p;
        const char *t = e;
        while (s < t && (*s == ' ' || *s == '\t' || *s == '\r')) s++;
        while (t > s && (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '\r')) t--;
        if (t > s) { last_s = s; last_e = t; }
        p = (*e == '\n') ? (e + 1) : e;
    }
    if (!last_s) return false;
    size_t len = (size_t)(last_e - last_s);
    if (len >= out_cap) len = out_cap - 1u;
    memcpy(out, last_s, len);
    out[len] = '\0';
    return true;
}

static bool wpa_cli_expect_ok(const char *const argv[]) {
    char resp[256];
    int ec = -1;
    ssize_t n = run_cmd_capture(argv, resp, sizeof(resp), 2500u, &ec);
    if (n <= 0 || ec != 0) return false;
    char line[64];
    if (!extract_last_line(resp, line, sizeof(line))) return false;
    return strcmp(line, "OK") == 0;
}

uint32_t hal_wifi_connect(uint32_t ssid_off, uint32_t ssid_len, uint32_t pass_off, uint32_t pass_len) {
    if (ssid_off > sizeof(g_scratch_mem) || ssid_len > sizeof(g_scratch_mem) - ssid_off ||
        pass_off > sizeof(g_scratch_mem) || pass_len > sizeof(g_scratch_mem) - pass_off) {
        return 0u;
    }
    if (ssid_len == 0u || ssid_len > WIFI_MAX_SSID_LEN || pass_len > 64u) {
        return 0u;
    }

    char quoted_ssid[WIFI_MAX_SSID_LEN + 3u];
    char quoted_pass[67u];
    quoted_ssid[0] = '"';
    for (uint32_t i = 0u; i < ssid_len; i++) {
        uint8_t c = g_scratch_mem[ssid_off + i];
        if (c < 32u || c >= 127u || c == '"' || c == '\\') return 0u;
        quoted_ssid[1u + i] = (char)c;
    }
    quoted_ssid[1u + ssid_len] = '"';
    quoted_ssid[2u + ssid_len] = '\0';

    if (pass_len > 0u) {
        quoted_pass[0] = '"';
        for (uint32_t i = 0u; i < pass_len; i++) {
            uint8_t c = g_scratch_mem[pass_off + i];
            if (c < 32u || c >= 127u || c == '"' || c == '\\') {
                secure_zero(quoted_pass, sizeof(quoted_pass));
                return 0u;
            }
            quoted_pass[1u + i] = (char)c;
        }
        quoted_pass[1u + pass_len] = '"';
        quoted_pass[2u + pass_len] = '\0';
    } else {
        quoted_pass[0] = '\0';
    }

    char iface[IFNAMSIZ];
    wifi_get_iface(iface, sizeof(iface));

    char resp[256];
    int ec = -1;
    const char *argv_add[] = { "wpa_cli", "-i", iface, "add_network", NULL };
    ssize_t n = run_cmd_capture(argv_add, resp, sizeof(resp), 2500u, &ec);
    char id_str[32];
    if (n <= 0 || ec != 0 || !extract_last_line(resp, id_str, sizeof(id_str))) {
        secure_zero(quoted_pass, sizeof(quoted_pass));
        return 0u;
    }
    size_t id_len = strlen(id_str);
    if (id_len == 0u || id_len > 8u) {
        secure_zero(quoted_pass, sizeof(quoted_pass));
        return 0u;
    }
    for (size_t i = 0; i < id_len; i++) {
        if (id_str[i] < '0' || id_str[i] > '9') {
            secure_zero(quoted_pass, sizeof(quoted_pass));
            return 0u;
        }
    }

    const char *argv_ssid[] = { "wpa_cli", "-i", iface, "set_network", id_str, "ssid", quoted_ssid, NULL };
    bool ok = wpa_cli_expect_ok(argv_ssid);

    if (ok) {
        if (pass_len == 0u) {
            const char *argv_open[] = { "wpa_cli", "-i", iface, "set_network", id_str, "key_mgmt", "NONE", NULL };
            ok = wpa_cli_expect_ok(argv_open);
        } else {
            const char *argv_psk[] = { "wpa_cli", "-i", iface, "set_network", id_str, "psk", quoted_pass, NULL };
            ok = wpa_cli_expect_ok(argv_psk);
        }
    }
    secure_zero(quoted_pass, sizeof(quoted_pass));

    if (ok) {
        const char *argv_sel[] = { "wpa_cli", "-i", iface, "select_network", id_str, NULL };
        ok = wpa_cli_expect_ok(argv_sel);
    }

    if (!ok) {
        const char *argv_rm[] = { "wpa_cli", "-i", iface, "remove_network", id_str, NULL };
        (void)run_cmd_capture(argv_rm, resp, sizeof(resp), 1500u, &ec);
        return 0u;
    }

    const char *argv_save[] = { "wpa_cli", "-i", iface, "save_config", NULL };
    (void)run_cmd_capture(argv_save, resp, sizeof(resp), 2500u, &ec);
    return 1u;
}

/* ---- Linux Init ---- */
static void linux_sysinfo_init(void) {
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "model name", 10) == 0) {
                char *c = strchr(line, ':');
                if (c) {
                    c++;
                    while (*c == ' ') c++;
                    size_t l = strlen(c);
                    while (l > 0 && (c[l - 1] == '\n' || c[l - 1] == ' ')) l--;
                    if (l > 48) l = 48;
                    memcpy(g_cpu_brand, c, l);
                    g_cpu_brand[l] = '\0';
                    g_cpu_brand_len = (uint32_t)l;
                    break;
                }
            }
        }
        fclose(f);
    }
    f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof(line), f)) {
            unsigned long kb = 0;
            if (sscanf(line, "MemTotal: %lu kB", &kb) == 1) {
                g_ram_usable_mb = (uint32_t)(kb / 1024ul);
                g_ram_total_mb  = g_ram_usable_mb;
                break;
            }
        }
        fclose(f);
    }
    DIR *d = opendir("/sys/bus/pci/devices");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL && g_pci_count < 64) {
            unsigned int dom, bus, slot, func;
            if (sscanf(de->d_name, "%x:%x:%x.%x", &dom, &bus, &slot, &func) != 4) continue;
            char p[128];
            unsigned int ven = 0, dev = 0, cls = 0;
            snprintf(p, sizeof(p), "/sys/bus/pci/devices/%s/vendor", de->d_name);
            FILE *fv = fopen(p, "r"); if (fv) { (void)fscanf(fv, "%x", &ven); fclose(fv); }
            snprintf(p, sizeof(p), "/sys/bus/pci/devices/%s/device", de->d_name);
            FILE *fd = fopen(p, "r"); if (fd) { (void)fscanf(fd, "%x", &dev); fclose(fd); }
            snprintf(p, sizeof(p), "/sys/bus/pci/devices/%s/class", de->d_name);
            FILE *fc = fopen(p, "r"); if (fc) { (void)fscanf(fc, "%x", &cls); fclose(fc); }
            g_pci_devs[g_pci_count++] = (struct PciDev){
                (uint8_t)bus, (uint8_t)slot, (uint8_t)func,
                (uint8_t)((cls >> 16) & 0xFFu), (uint8_t)((cls >> 8) & 0xFFu),
                (uint16_t)ven, (uint16_t)dev
            };
        }
        closedir(d);
    }
}

#ifndef BLOODOS_SDL
static void linux_evdev_init(void) {
    for (int i = 0; i < 20 && g_ev_cnt < MAX_EV_FDS; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        (void)ioctl(fd, EVIOCGRAB, 1); /* Exclusive grab: prevents fbcon echo & TTY SIGINT */
        struct input_absinfo ax, ay;
        g_ev_is_abs[g_ev_cnt] = false;
        g_ev_abs_valid_x[g_ev_cnt] = false;
        g_ev_abs_valid_y[g_ev_cnt] = false;
        if (ioctl(fd, EVIOCGABS(ABS_X), &ax) == 0 && ioctl(fd, EVIOCGABS(ABS_Y), &ay) == 0 &&
            ax.maximum > ax.minimum && ay.maximum > ay.minimum) {
            g_ev_is_abs[g_ev_cnt] = true;
            g_ev_abs_minx[g_ev_cnt] = ax.minimum;
            g_ev_abs_miny[g_ev_cnt] = ay.minimum;
            g_ev_abs_maxx[g_ev_cnt] = ax.maximum;
            g_ev_abs_maxy[g_ev_cnt] = ay.maximum;
        }
        g_ev_fds[g_ev_cnt++] = fd;
    }
}
#endif

int main(void) {
    g_screenshot_path = getenv("BLOODOS_SCREENSHOT");
    if (g_screenshot_path && g_screenshot_path[0] == '\0') g_screenshot_path = NULL;
    if (g_screenshot_path) g_screenshot_script = getenv("BLOODOS_SCREENSHOT_SCRIPT");
    const char *sf = getenv("BLOODOS_SCREENSHOT_FRAMES");
    if (sf && sf[0] != '\0') {
        long v = strtol(sf, NULL, 10);
        if (v >= 1 && v <= 1000) g_screenshot_target_frames = (uint32_t)v;
    }
#ifdef BLOODOS_SDL
    signal(SIGPIPE, SIG_IGN);
    /* Native Wayland gives us real device pixels on scaled HiDPI outputs */
    if (getenv("WAYLAND_DISPLAY") && !getenv("SDL_VIDEODRIVER")) SDL_SetHint(SDL_HINT_VIDEODRIVER, "wayland,x11");
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    Uint32 win_flags = SDL_WINDOW_SHOWN | SDL_WINDOW_ALLOW_HIGHDPI | (g_screenshot_path ? 0u : SDL_WINDOW_FULLSCREEN_DESKTOP);
    g_sdl_win = SDL_CreateWindow("BloodOS v2.5.0 — Native Desktop",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1920, 1080, win_flags);
    if (!g_sdl_win) { fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError()); return 1; }
    g_sdl_ren = SDL_CreateRenderer(g_sdl_win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!g_sdl_ren) g_sdl_ren = SDL_CreateRenderer(g_sdl_win, -1, 0);
    if (!g_sdl_ren) { fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError()); return 1; }

    /* Render at the panel's native resolution, never upscaled */
    int pw = 1920, ph = 1080;
    const char *res = getenv("BLOODOS_RES");
    if (!res || sscanf(res, "%dx%d", &pw, &ph) != 2) {
        for (int i = 0; i < 10 && !g_screenshot_path; i++) {    /* let the compositor settle fullscreen */
            SDL_RenderClear(g_sdl_ren);
            SDL_RenderPresent(g_sdl_ren);
            SDL_PumpEvents();
            SDL_Delay(15);
        }
        if (SDL_GetRendererOutputSize(g_sdl_ren, &pw, &ph) != 0) { pw = 1920; ph = 1080; }
    }
    if (pw < 800 || ph < 600) { pw = 1920; ph = 1080; }
    while ((uint64_t)pw * (uint64_t)ph > MAX_BB_PIXELS || pw > (int)GFX_MAX_W) { pw /= 2; ph /= 2; }
    g_fb_w = g_fb_stride = (uint32_t)pw;
    g_fb_h = (uint32_t)ph;
    pick_ui_scale();
    g_r_shift = 16; g_g_shift = 8; g_b_shift = 0;
    g_native_rgb = true;
    g_mouse_x = (int32_t)(g_fb_w / 2);
    g_mouse_y = (int32_t)(g_fb_h / 2);
    g_fb_vram = g_sdl_vram;

    SDL_RenderSetLogicalSize(g_sdl_ren, (int)g_fb_w, (int)g_fb_h);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");   /* only matters if the window is later resized */
    g_sdl_tex = SDL_CreateTexture(g_sdl_ren, SDL_PIXELFORMAT_ARGB8888,
        SDL_TEXTUREACCESS_STREAMING, (int)g_fb_w, (int)g_fb_h);
    if (!g_sdl_tex) { fprintf(stderr, "SDL_CreateTexture failed: %s\n", SDL_GetError()); return 1; }
    SDL_SetTextureBlendMode(g_sdl_tex, SDL_BLENDMODE_NONE);
    SDL_ShowCursor(SDL_DISABLE);
    SDL_StartTextInput();

    g_hw_backlight = false;
    linux_sysinfo_init();
    (void)blood_kmain();
    return 0;
#else
    signal(SIGINT,  SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    atexit(linux_restore_tty);

    int fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fbfd < 0) { perror("open /dev/fb0"); return 1; }
    struct fb_var_screeninfo vinfo;
    struct fb_fix_screeninfo finfo;
    if (ioctl(fbfd, FBIOGET_VSCREENINFO, &vinfo) < 0 || ioctl(fbfd, FBIOGET_FSCREENINFO, &finfo) < 0) {
        perror("fb ioctl"); close(fbfd); return 1;
    }
    size_t fb_size = (size_t)finfo.line_length * (size_t)vinfo.yres;
    if (vinfo.bits_per_pixel != 32 || vinfo.xres == 0 || vinfo.yres == 0 ||
        finfo.line_length < vinfo.xres * 4u || (finfo.line_length & 3u) != 0 ||
        fb_size > (size_t)finfo.smem_len || vinfo.xres > GFX_MAX_W || (uint64_t)vinfo.xres * vinfo.yres > MAX_BB_PIXELS) {
        fprintf(stderr, "Unsupported fb: %ux%u %ubpp\n", vinfo.xres, vinfo.yres, vinfo.bits_per_pixel);
        close(fbfd); return 1;
    }
    g_fb_w = vinfo.xres;
    g_fb_h = vinfo.yres;
    pick_ui_scale();
    g_fb_stride = finfo.line_length / 4u;
    g_r_shift = vinfo.red.offset;
    g_g_shift = vinfo.green.offset;
    g_b_shift = vinfo.blue.offset;
    g_native_rgb = (g_r_shift == 16 && g_g_shift == 8 && g_b_shift == 0);
    g_mouse_x = (int32_t)(g_fb_w / 2);
    g_mouse_y = (int32_t)(g_fb_h / 2);

    g_fb_vram = (uint32_t *)mmap(NULL, fb_size, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
    if (g_fb_vram == MAP_FAILED) { perror("mmap fb0"); close(fbfd); return 1; }

    /* Switch active VT to KD_GRAPHICS + raw no-echo so fbcon never draws over BloodOS */
    g_tty_fd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
    if (g_tty_fd < 0) g_tty_fd = open("/dev/tty0", O_RDWR | O_CLOEXEC);
    if (g_tty_fd >= 0) {
        if (tcgetattr(g_tty_fd, &g_orig_term) == 0) {
            g_have_term = true;
            struct termios raw = g_orig_term;
            raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | ISIG);
            (void)tcsetattr(g_tty_fd, TCSANOW, &raw);
        }
        const char *hide_cur = "\033[?25l";
        (void)write(g_tty_fd, hide_cur, 6);
        (void)ioctl(g_tty_fd, KDSETMODE, KD_GRAPHICS);
    }

    g_hw_backlight = linux_set_hw_backlight(g_brightness);
    linux_sysinfo_init();
    linux_evdev_init();
    (void)blood_kmain();
    return 0;
#endif
}
