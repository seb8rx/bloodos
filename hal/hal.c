#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "../limine/limine.h"
#include "font8x16.h"

/* ---- Limine Protocol v3 Requests ---- */

__attribute__((used, section(".limine_requests")))
static volatile LIMINE_BASE_REVISION(3);

__attribute__((used, section(".limine_requests_start")))
static volatile LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".limine_requests")))
static volatile struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_memmap_request memmap_request = {
    .id = LIMINE_MEMMAP_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests_end")))
static volatile LIMINE_REQUESTS_END_MARKER;

/* ---- Freestanding Memory Primitives ---- */

void *memcpy(void *dest, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dest;
    const uint8_t *s = (const uint8_t *)src;
    if ((((uintptr_t)d | (uintptr_t)s) & 7u) == 0) {
        uint64_t *d64 = (uint64_t *)d;
        const uint64_t *s64 = (const uint64_t *)s;
        size_t q = n >> 3;
        for (size_t i = 0; i < q; i++) d64[i] = s64[i];
        size_t off = q << 3;
        for (size_t i = off; i < n; i++) d[i] = s[i];
        return dest;
    }
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dest;
}

void *memset(void *s, int c, size_t n) {
    uint8_t *p = (uint8_t *)s;
    for (size_t i = 0; i < n; i++) p[i] = (uint8_t)c;
    return s;
}

void *memmove(void *dest, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dest;
    const uint8_t *s = (const uint8_t *)src;
    if (d < s) {
        for (size_t i = 0; i < n; i++) d[i] = s[i];
    } else if (d > s) {
        for (size_t i = n; i > 0; i--) d[i - 1] = s[i - 1];
    }
    return dest;
}

int memcmp(const void *s1, const void *s2, size_t n) {
    const uint8_t *a = (const uint8_t *)s1;
    const uint8_t *b = (const uint8_t *)s2;
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

/* ---- Low-level x86_64 Port I/O, MSR, Halt, Reboot ---- */

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t ret;
    __asm__ volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void outl(uint16_t port, uint32_t val) {
    __asm__ volatile ("outl %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint32_t inl(uint16_t port) {
    uint32_t ret;
    __asm__ volatile ("inl %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void io_wait(void) {
    outb(0x80, 0);
}

static inline void wrmsr(uint32_t msr, uint64_t value) {
    uint32_t lo = (uint32_t)value;
    uint32_t hi = (uint32_t)(value >> 32);
    __asm__ volatile ("wrmsr" : : "c"(msr), "a"(lo), "d"(hi));
}

void hal_halt(void) {
    for (;;) {
        __asm__ volatile ("cli; hlt");
    }
}

void hal_delay_ms(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
        uint8_t base = inb(0x61) & 0x0C;
        outb(0x61, base);
        io_wait();
        outb(0x43, 0xB0);
        outb(0x42, (uint8_t)(1193 & 0xFF));
        outb(0x42, (uint8_t)((1193 >> 8) & 0xFF));
        outb(0x61, base | 0x01);
        for (uint32_t guard = 0; guard < 50000; guard++) {
            if (inb(0x61) & 0x20) break;
            __asm__ volatile ("pause");
        }
        outb(0x61, base);
    }
}

void hal_reboot(void) {
    __asm__ volatile ("cli");
    for (int i = 0; i < 10000; i++) {
        if ((inb(0x64) & 0x02) == 0) break;
    }
    outb(0x64, 0xFE);
    hal_delay_ms(50);

    outb(0xCF9, 0x02);
    io_wait();
    outb(0xCF9, 0x06);
    hal_delay_ms(50);

    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) null_idt = {0, 0};
    __asm__ volatile ("lidt %0; int3" : : "m"(null_idt));
    hal_halt();
}

void hal_cpu_pause(void) {
    __asm__ volatile ("pause");
}

uint64_t hal_rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

/* ---- CPUID Brand String ---- */

static char g_cpu_brand[49];
static uint32_t g_cpu_brand_len = 0;

static void cpuid_exec(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    __asm__ volatile ("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf));
}

static void cpu_brand_init(void) {
    uint32_t a, b, c, d;
    cpuid_exec(0x80000000u, &a, &b, &c, &d);
    if (a >= 0x80000004u) {
        uint32_t *dst = (uint32_t *)g_cpu_brand;
        for (uint32_t i = 0; i < 3; i++) {
            cpuid_exec(0x80000002u + i, &dst[i * 4 + 0], &dst[i * 4 + 1],
                       &dst[i * 4 + 2], &dst[i * 4 + 3]);
        }
        g_cpu_brand[48] = '\0';
        uint32_t start = 0;
        while (g_cpu_brand[start] == ' ') start++;
        if (start > 0) {
            uint32_t j = 0;
            while (g_cpu_brand[start + j]) {
                g_cpu_brand[j] = g_cpu_brand[start + j];
                j++;
            }
            g_cpu_brand[j] = '\0';
        }
    } else {
        const char *fallback = "x86_64 Processor";
        memcpy(g_cpu_brand, fallback, 17);
    }
    g_cpu_brand_len = 0;
    while (g_cpu_brand[g_cpu_brand_len] && g_cpu_brand_len < 48) g_cpu_brand_len++;
}

uint32_t hal_cpu_brand_len(void) { return g_cpu_brand_len; }
uint32_t hal_cpu_brand_byte(uint32_t idx) {
    if (idx >= g_cpu_brand_len) return 0;
    return (uint32_t)(uint8_t)g_cpu_brand[idx];
}

/* ---- Limine Physical Memory Map ---- */

static uint64_t g_ram_usable_mb = 0;
static uint64_t g_ram_total_mb = 0;
static uint32_t g_memmap_count = 0;

static void memmap_init(void) {
    if (!memmap_request.response) return;
    uint64_t usable = 0;
    uint64_t total = 0;
    uint64_t cnt = memmap_request.response->entry_count;
    g_memmap_count = (cnt > 64) ? 64u : (uint32_t)cnt;
    for (uint64_t i = 0; i < cnt; i++) {
        struct limine_memmap_entry *e = memmap_request.response->entries[i];
        if (e->type == LIMINE_MEMMAP_USABLE) {
            usable += e->length;
            total += e->length;
        } else if (e->type == LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE ||
                   e->type == LIMINE_MEMMAP_KERNEL_AND_MODULES ||
                   e->type == LIMINE_MEMMAP_ACPI_RECLAIMABLE) {
            total += e->length;
        }
    }
    g_ram_usable_mb = usable / (1024ull * 1024ull);
    g_ram_total_mb  = total / (1024ull * 1024ull);
}

uint32_t hal_ram_usable_mb(void) { return (uint32_t)g_ram_usable_mb; }
uint32_t hal_ram_total_mb(void)  { return (uint32_t)g_ram_total_mb; }
uint32_t hal_memmap_count(void)  { return g_memmap_count; }

uint64_t hal_memmap_base(uint32_t idx) {
    if (!memmap_request.response || idx >= g_memmap_count) return 0;
    return memmap_request.response->entries[idx]->base;
}
uint64_t hal_memmap_len(uint32_t idx) {
    if (!memmap_request.response || idx >= g_memmap_count) return 0;
    return memmap_request.response->entries[idx]->length;
}
uint32_t hal_memmap_type(uint32_t idx) {
    if (!memmap_request.response || idx >= g_memmap_count) return 0;
    return (uint32_t)memmap_request.response->entries[idx]->type;
}

/* ---- Real PCI Bus Scanner (Ports 0xCF8 / 0xCFC) ---- */

#define MAX_PCI_DEVS 32
struct PciDev {
    uint8_t  bus;
    uint8_t  slot;
    uint8_t  func;
    uint8_t  class_code;
    uint8_t  subclass;
    uint16_t vendor_id;
    uint16_t device_id;
};

static struct PciDev g_pci_devs[MAX_PCI_DEVS];
static uint32_t g_pci_count = 0;

static uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    uint32_t addr = (1u << 31) | ((uint32_t)bus << 16) | ((uint32_t)slot << 11) |
                    ((uint32_t)func << 8) | ((uint32_t)offset & 0xFCu);
    outl(0xCF8, addr);
    return inl(0xCFC);
}

static void pci_scan_init(void) {
    g_pci_count = 0;
    /* Scan buses 0..7 (covers all onboard laptop PCI/PCIe root & endpoint devices quickly) */
    for (uint16_t bus = 0; bus < 8 && g_pci_count < MAX_PCI_DEVS; bus++) {
        for (uint8_t slot = 0; slot < 32 && g_pci_count < MAX_PCI_DEVS; slot++) {
            uint32_t id0 = pci_read32((uint8_t)bus, slot, 0, 0x00);
            uint16_t ven0 = (uint16_t)(id0 & 0xFFFFu);
            if (ven0 == 0xFFFFu || ven0 == 0x0000u) continue;

            uint32_t hdr = pci_read32((uint8_t)bus, slot, 0, 0x0C);
            uint8_t max_func = ((hdr >> 16) & 0x80u) ? 8 : 1;

            for (uint8_t func = 0; func < max_func && g_pci_count < MAX_PCI_DEVS; func++) {
                uint32_t id = (func == 0) ? id0 : pci_read32((uint8_t)bus, slot, func, 0x00);
                uint16_t ven = (uint16_t)(id & 0xFFFFu);
                if (ven == 0xFFFFu || ven == 0x0000u) continue;
                uint16_t dev = (uint16_t)((id >> 16) & 0xFFFFu);
                uint32_t cls = pci_read32((uint8_t)bus, slot, func, 0x08);

                struct PciDev *p = &g_pci_devs[g_pci_count++];
                p->bus = (uint8_t)bus;
                p->slot = slot;
                p->func = func;
                p->vendor_id = ven;
                p->device_id = dev;
                p->class_code = (uint8_t)((cls >> 24) & 0xFFu);
                p->subclass   = (uint8_t)((cls >> 16) & 0xFFu);
            }
        }
    }
}

uint32_t hal_pci_count(void) { return g_pci_count; }
uint32_t hal_pci_vendor(uint32_t i)   { return (i < g_pci_count) ? g_pci_devs[i].vendor_id : 0; }
uint32_t hal_pci_device(uint32_t i)   { return (i < g_pci_count) ? g_pci_devs[i].device_id : 0; }
uint32_t hal_pci_class(uint32_t i)    { return (i < g_pci_count) ? g_pci_devs[i].class_code : 0; }
uint32_t hal_pci_subclass(uint32_t i) { return (i < g_pci_count) ? g_pci_devs[i].subclass : 0; }
uint32_t hal_pci_bdf(uint32_t i) {
    if (i >= g_pci_count) return 0;
    return ((uint32_t)g_pci_devs[i].bus << 8) | ((uint32_t)g_pci_devs[i].slot << 3) | (uint32_t)g_pci_devs[i].func;
}

/* ---- CMOS Real-Time Clock (RTC) ---- */

static uint8_t cmos_read(uint8_t reg) {
    outb(0x70, reg);
    io_wait();
    return inb(0x71);
}

static uint8_t bcd_to_bin(uint8_t v) {
    return (uint8_t)((v & 0x0F) + ((v >> 4) * 10));
}

static uint8_t rtc_read_stable(uint8_t reg) {
    uint8_t a = 0, b = 1;
    for (int tries = 0; tries < 16; tries++) {
        for (int i = 0; i < 10000; i++) {
            if ((cmos_read(0x0A) & 0x80) == 0) break;
        }
        a = cmos_read(reg);
        if ((cmos_read(0x0A) & 0x80) != 0) continue;
        b = cmos_read(reg);
        if (a == b) return a;
    }
    return a;
}

static uint32_t rtc_read_field(uint8_t reg) {
    uint8_t val = rtc_read_stable(reg);
    uint8_t reg_b = cmos_read(0x0B);
    bool is_bin = (reg_b & 0x04) != 0;

    if (reg == 0x04) {
        bool pm = (val & 0x80) != 0;
        val &= 0x7F;
        if (!is_bin) val = bcd_to_bin(val);
        if ((reg_b & 0x02) == 0) {
            val = (uint8_t)((val % 12) + (pm ? 12 : 0));
        }
        return (uint32_t)(val % 24);
    }
    if (!is_bin) val = bcd_to_bin(val);
    return (uint32_t)val;
}

uint32_t hal_rtc_hour(void)  { return rtc_read_field(0x04) % 24; }
uint32_t hal_rtc_min(void)   { return rtc_read_field(0x02) % 60; }
uint32_t hal_rtc_sec(void)   { return rtc_read_field(0x00) % 60; }
uint32_t hal_rtc_day(void)   { return rtc_read_field(0x07); }
uint32_t hal_rtc_month(void) { return rtc_read_field(0x08); }
uint32_t hal_rtc_year(void)  { return 2000u + rtc_read_field(0x09); }

/* ---- COM1 Serial Port (probed safely) ---- */

static bool g_serial_ok = false;

static void serial_init(void) {
    outb(0x3F8 + 7, 0x5A);
    io_wait();
    if (inb(0x3F8 + 7) != 0x5A) { g_serial_ok = false; return; }
    outb(0x3F8 + 7, 0xA5);
    io_wait();
    if (inb(0x3F8 + 7) != 0xA5) { g_serial_ok = false; return; }

    outb(0x3F8 + 1, 0x00);
    outb(0x3F8 + 3, 0x80);
    outb(0x3F8 + 0, 0x03);
    outb(0x3F8 + 1, 0x00);
    outb(0x3F8 + 3, 0x03);
    outb(0x3F8 + 2, 0xC7);
    outb(0x3F8 + 4, 0x0B);
    g_serial_ok = true;
}

void hal_serial_write_byte(uint8_t b) {
    if (!g_serial_ok) return;
    for (uint32_t guard = 0; guard < 10000; guard++) {
        if ((inb(0x3F8 + 5) & 0x20) != 0) {
            outb(0x3F8, b);
            return;
        }
    }
}

static void serial_puts(const char *s) {
    if (!g_serial_ok) return;
    while (*s) {
        if (*s == '\n') hal_serial_write_byte('\r');
        hal_serial_write_byte((uint8_t)*s++);
    }
}

/* ---- Double-Buffered 32bpp Graphics Engine + Cached Wallpaper ---- */

#define MAX_BB_PIXELS (1920u * 1080u)
static __attribute__((aligned(32))) uint32_t g_backbuf[MAX_BB_PIXELS];
static __attribute__((aligned(32))) uint32_t g_wallbuf[MAX_BB_PIXELS];
static bool g_use_bb = false;
static bool g_wall_ready = false;
static uint32_t g_wall_cached_theme = 0xFFFFFFFFu;

static struct limine_framebuffer *g_fb = NULL;
static uint32_t g_fb_w = 0;
static uint32_t g_fb_h = 0;
static uint32_t g_fb_stride = 0;
static uint8_t g_r_shift = 16;
static uint8_t g_g_shift = 8;
static uint8_t g_b_shift = 0;
static bool g_native_rgb = true;
static uint32_t g_cursor_accent = 0xDC1F3A;

static inline uint32_t pack_color(uint32_t rgb) {
    if (g_native_rgb) return rgb;
    uint32_t r = (rgb >> 16) & 0xFFu;
    uint32_t g = (rgb >> 8) & 0xFFu;
    uint32_t b = rgb & 0xFFu;
    return (r << g_r_shift) | (g << g_g_shift) | (b << g_b_shift);
}

static inline uint32_t blend_rgb(uint32_t bg, uint32_t fg, uint32_t alpha) {
    uint32_t inv = 255u - alpha;
    uint32_t r = (((fg >> 16) & 0xFFu) * alpha + ((bg >> 16) & 0xFFu) * inv) >> 8;
    uint32_t g = (((fg >> 8) & 0xFFu) * alpha + ((bg >> 8) & 0xFFu) * inv) >> 8;
    uint32_t b = ((fg & 0xFFu) * alpha + (bg & 0xFFu) * inv) >> 8;
    return (r << 16) | (g << 8) | b;
}

uint32_t hal_fb_width(void)  { return g_fb_w; }
uint32_t hal_fb_height(void) { return g_fb_h; }
void hal_set_cursor_accent(uint32_t col) { g_cursor_accent = col; }

void hal_put_pixel(uint32_t x, uint32_t y, uint32_t color) {
    if (!g_fb || x >= g_fb_w || y >= g_fb_h) return;
    if (g_use_bb) g_backbuf[y * g_fb_w + x] = color;
    else ((uint32_t *)g_fb->address)[y * g_fb_stride + x] = pack_color(color);
}

void hal_blend_pixel(uint32_t x, uint32_t y, uint32_t color, uint32_t alpha) {
    if (!g_fb || x >= g_fb_w || y >= g_fb_h || alpha == 0) return;
    if (alpha >= 255) { hal_put_pixel(x, y, color); return; }
    if (g_use_bb) {
        uint32_t idx = y * g_fb_w + x;
        g_backbuf[idx] = blend_rgb(g_backbuf[idx], color, alpha);
    } else if (alpha >= 128) {
        ((uint32_t *)g_fb->address)[y * g_fb_stride + x] = pack_color(color);
    }
}

void hal_fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    if (!g_fb || w == 0 || h == 0 || x >= g_fb_w || y >= g_fb_h) return;
    uint64_t ex = (uint64_t)x + (uint64_t)w;
    uint64_t ey = (uint64_t)y + (uint64_t)h;
    uint32_t max_x = (ex > g_fb_w) ? g_fb_w : (uint32_t)ex;
    uint32_t max_y = (ey > g_fb_h) ? g_fb_h : (uint32_t)ey;
    if (g_use_bb) {
        for (uint32_t py = y; py < max_y; py++) {
            uint32_t *row = g_backbuf + py * g_fb_w;
            for (uint32_t px = x; px < max_x; px++) row[px] = color;
        }
    } else {
        uint32_t raw = pack_color(color);
        uint32_t *fb_ptr = (uint32_t *)g_fb->address;
        for (uint32_t py = y; py < max_y; py++) {
            uint32_t *row = fb_ptr + py * g_fb_stride;
            for (uint32_t px = x; px < max_x; px++) row[px] = raw;
        }
    }
}

void hal_blend_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color, uint32_t alpha) {
    if (!g_fb || w == 0 || h == 0 || x >= g_fb_w || y >= g_fb_h || alpha == 0) return;
    if (!g_use_bb) { if (alpha >= 128) hal_fill_rect(x, y, w, h, color); return; }
    if (alpha >= 255) { hal_fill_rect(x, y, w, h, color); return; }
    uint64_t ex = (uint64_t)x + (uint64_t)w;
    uint64_t ey = (uint64_t)y + (uint64_t)h;
    uint32_t max_x = (ex > g_fb_w) ? g_fb_w : (uint32_t)ex;
    uint32_t max_y = (ey > g_fb_h) ? g_fb_h : (uint32_t)ey;
    uint32_t inv = 255u - alpha;
    uint32_t fr = ((color >> 16) & 0xFFu) * alpha;
    uint32_t fg = ((color >> 8) & 0xFFu) * alpha;
    uint32_t fb = (color & 0xFFu) * alpha;
    for (uint32_t py = y; py < max_y; py++) {
        uint32_t *row = g_backbuf + py * g_fb_w;
        for (uint32_t px = x; px < max_x; px++) {
            uint32_t bg = row[px];
            uint32_t r = (fr + ((bg >> 16) & 0xFFu) * inv) >> 8;
            uint32_t g = (fg + ((bg >> 8) & 0xFFu) * inv) >> 8;
            uint32_t b = (fb + (bg & 0xFFu) * inv) >> 8;
            row[px] = (r << 16) | (g << 8) | b;
        }
    }
}

void hal_draw_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    if (w == 0 || h == 0) return;
    hal_fill_rect(x, y, w, 1, color);
    hal_fill_rect(x, y + h - 1, w, 1, color);
    hal_fill_rect(x, y, 1, h, color);
    hal_fill_rect(x + w - 1, y, 1, h, color);
}

void hal_fill_rounded_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t color) {
    if (!g_fb || w == 0 || h == 0) return;
    if (r == 0 || r * 2 >= w || r * 2 >= h) { hal_fill_rect(x, y, w, h, color); return; }
    hal_fill_rect(x, y + r, w, h - 2 * r, color);
    for (uint32_t dy = 0; dy < r; dy++) {
        uint32_t dist = r - dy, inset = 0;
        while (inset < r && (r - inset) * (r - inset) + dist * dist > r * r) inset++;
        if (w > 2 * inset) {
            hal_fill_rect(x + inset, y + dy, w - 2 * inset, 1, color);
            hal_fill_rect(x + inset, y + h - 1 - dy, w - 2 * inset, 1, color);
        }
    }
}

void hal_blend_rounded_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t color, uint32_t alpha) {
    if (!g_fb || w == 0 || h == 0 || alpha == 0) return;
    if (!g_use_bb) { if (alpha >= 128) hal_fill_rounded_rect(x, y, w, h, r, color); return; }
    if (alpha >= 255) { hal_fill_rounded_rect(x, y, w, h, r, color); return; }
    if (r == 0 || r * 2 >= w || r * 2 >= h) { hal_blend_rect(x, y, w, h, color, alpha); return; }
    hal_blend_rect(x, y + r, w, h - 2 * r, color, alpha);
    for (uint32_t dy = 0; dy < r; dy++) {
        uint32_t dist = r - dy, inset = 0;
        while (inset < r && (r - inset) * (r - inset) + dist * dist > r * r) inset++;
        if (w > 2 * inset) {
            hal_blend_rect(x + inset, y + dy, w - 2 * inset, 1, color, alpha);
            hal_blend_rect(x + inset, y + h - 1 - dy, w - 2 * inset, 1, color, alpha);
        }
    }
}

void hal_draw_rounded_border(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t color) {
    if (!g_fb || w < 4 || h < 4) return;
    if (r * 2 >= w || r * 2 >= h) { hal_draw_rect(x, y, w, h, color); return; }
    hal_fill_rect(x + r, y, w - 2 * r, 2, color);
    hal_fill_rect(x + r, y + h - 2, w - 2 * r, 2, color);
    hal_fill_rect(x, y + r, 2, h - 2 * r, color);
    hal_fill_rect(x + w - 2, y + r, 2, h - 2 * r, color);
    for (uint32_t dy = 0; dy < r; dy++) {
        uint32_t dist = r - dy, inset = 0;
        while (inset < r && (r - inset) * (r - inset) + dist * dist > r * r) inset++;
        hal_fill_rect(x + inset, y + dy, 2, 1, color);
        hal_fill_rect(x + w - 2 - inset, y + dy, 2, 1, color);
        hal_fill_rect(x + inset, y + h - 1 - dy, 2, 1, color);
        hal_fill_rect(x + w - 2 - inset, y + h - 1 - dy, 2, 1, color);
    }
}

void hal_draw_shadow(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r) {
    if (!g_fb || !g_use_bb) return;
    hal_blend_rounded_rect(x + 8, y + 12, w, h, r + 4, 0x000000, 42);
    hal_blend_rounded_rect(x + 4, y + 7,  w, h, r + 2, 0x000000, 72);
    hal_blend_rounded_rect(x + 2, y + 3,  w, h, r + 1, 0x000000, 105);
}

void hal_draw_wallpaper(uint32_t theme_id) {
    if (!g_fb) return;
    if (!g_use_bb) { hal_fill_rect(0, 0, g_fb_w, g_fb_h, 0x0A0A0C); return; }

    if (!g_wall_ready || g_wall_cached_theme != theme_id) {
        uint32_t br = 8,  bg = 8,  bb = 10, gr = 86, gg = 12, gb = 24, dot_c = 0xDC1F3A;
        if (theme_id == 1)      { br = 18; bg = 21; bb = 28; gr = 74; gg = 30; gb = 38; dot_c = 0xE06C75; }
        else if (theme_id == 2) { br = 12; bg = 13; bb = 24; gr = 82; gg = 22; gb = 58; dot_c = 0xF7768E; }
        else if (theme_id == 3) { br = 10; bg = 8;  bb = 6;  gr = 82; gg = 48; gb = 8;  dot_c = 0xF59E0B; }

        uint32_t cx1 = g_fb_w / 2, cy1 = (g_fb_h * 7) / 8;
        uint32_t cx2 = (g_fb_w * 4) / 5, cy2 = g_fb_h / 5;
        uint64_t max_r2 = (uint64_t)g_fb_w * (uint64_t)g_fb_w / 2 + 1;
        uint64_t inv_scale = (255ull << 24) / max_r2;

        for (uint32_t y = 0; y < g_fb_h; y++) {
            uint32_t *row = g_wallbuf + y * g_fb_w;
            int64_t dy1 = (int64_t)y - (int64_t)cy1;
            int64_t dy2 = (int64_t)y - (int64_t)cy2;
            uint64_t dy1_2 = (uint64_t)(dy1 * dy1) * 2;
            uint64_t dy2_2 = (uint64_t)(dy2 * dy2) * 3;
            for (uint32_t x = 0; x < g_fb_w; x++) {
                int64_t dx1 = (int64_t)x - (int64_t)cx1;
                int64_t dx2 = (int64_t)x - (int64_t)cx2;
                uint64_t d1 = (uint64_t)(dx1 * dx1) + dy1_2;
                uint64_t d2 = (uint64_t)(dx2 * dx2) + dy2_2;
                uint32_t g1 = 0, g2 = 0;
                if (d1 < max_r2) { uint32_t inv = (uint32_t)(((max_r2 - d1) * inv_scale) >> 24); if (inv > 255u) inv = 255u; g1 = (inv * inv) >> 8; }
                if (d2 < max_r2) { uint32_t inv = (uint32_t)(((max_r2 - d2) * inv_scale) >> 24); if (inv > 255u) inv = 255u; g2 = (inv * inv) >> 9; }
                uint32_t glow = g1 + g2; if (glow > 255u) glow = 255u;
                uint32_t r = br + ((glow * gr) >> 8);
                uint32_t g = bg + ((glow * gg) >> 8);
                uint32_t b = bb + ((glow * gb) >> 8);
                if (r > 255u) r = 255u; if (g > 255u) g = 255u; if (b > 255u) b = 255u;
                row[x] = (r << 16) | (g << 8) | b;
            }
        }
        for (uint32_t y = 52; y + 16 < g_fb_h; y += 32) {
            for (uint32_t x = 24; x + 24 < g_fb_w; x += 32) {
                uint32_t idx = y * g_fb_w + x;
                g_wallbuf[idx] = blend_rgb(g_wallbuf[idx], dot_c, 38);
            }
        }
        g_wall_cached_theme = theme_id;
        g_wall_ready = true;
    }
    memcpy(g_backbuf, g_wallbuf, (size_t)g_fb_w * (size_t)g_fb_h * 4);
}

void hal_restore_wallpaper_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!g_fb || !g_use_bb || !g_wall_ready || w == 0 || h == 0) return;
    if (x >= g_fb_w || y >= g_fb_h) return;
    uint64_t ex = (uint64_t)x + (uint64_t)w;
    uint64_t ey = (uint64_t)y + (uint64_t)h;
    uint32_t max_x = (ex > g_fb_w) ? g_fb_w : (uint32_t)ex;
    uint32_t max_y = (ey > g_fb_h) ? g_fb_h : (uint32_t)ey;
    uint32_t count = max_x - x;
    for (uint32_t py = y; py < max_y; py++) {
        memcpy(g_backbuf + py * g_fb_w + x, g_wallbuf + py * g_fb_w + x, (size_t)count * 4);
    }
}

void hal_draw_char(uint32_t x, uint32_t y, uint32_t ch, uint32_t fg, uint32_t bg, uint32_t scale) {
    if (!g_fb || scale == 0) return;
    if (ch < 32 || ch > 126) ch = '?';
    const uint8_t *glyph = font8x16[ch - 32];
    for (uint32_t row = 0; row < 16; row++) {
        uint8_t bits = glyph[row];
        for (uint32_t col = 0; col < 8; col++) {
            uint32_t c = (bits & (0x80u >> col)) ? fg : bg;
            if (scale == 1) hal_put_pixel(x + col, y + row, c);
            else hal_fill_rect(x + col * scale, y + row * scale, scale, scale, c);
        }
    }
}

void hal_draw_char_trans(uint32_t x, uint32_t y, uint32_t ch, uint32_t fg, uint32_t scale) {
    if (!g_fb || scale == 0) return;
    if (ch < 32 || ch > 126) ch = '?';
    const uint8_t *glyph = font8x16[ch - 32];
    for (uint32_t row = 0; row < 16; row++) {
        uint8_t bits = glyph[row];
        for (uint32_t col = 0; col < 8; col++) {
            if (bits & (0x80u >> col)) {
                if (scale == 1) hal_put_pixel(x + col, y + row, fg);
                else hal_fill_rect(x + col * scale, y + row * scale, scale, scale, fg);
            }
        }
    }
}

/* ---- PS/2 Keyboard + Touchpad/Mouse + 64-bit VRAM Presenter ---- */

static bool g_shift = false;
static bool g_e0 = false;

static int32_t g_mouse_x = 320;
static int32_t g_mouse_y = 240;
static uint32_t g_mouse_buttons = 0;
static uint8_t g_mouse_cycle = 0;
static uint8_t g_mouse_pkt[3];
static bool g_mouse_moved = false;
static bool g_mouse_clicked_latch = false;
static int32_t g_click_x = 320;
static int32_t g_click_y = 240;

#define CUR_W 12
#define CUR_H 18
static int32_t g_cur_drawn_x = -100;
static int32_t g_cur_drawn_y = -100;

static const uint16_t cursor_mask[CUR_H] = {
    0x800, 0xC00, 0xE00, 0xF00, 0xF80, 0xFC0, 0xFE0, 0xFF0,
    0xFF8, 0xFFC, 0xFFE, 0xFE0, 0xEF0, 0xC70, 0x838, 0x038, 0x018, 0x000
};
static const uint16_t cursor_fill[CUR_H] = {
    0x000, 0x400, 0x600, 0x700, 0x780, 0x7C0, 0x7E0, 0x7F0,
    0x7F8, 0x7FC, 0x7C0, 0x6C0, 0x460, 0x060, 0x030, 0x030, 0x000, 0x000
};

static void vram_draw_cursor_at(int32_t cx, int32_t cy) {
    if (!g_fb) return;
    uint32_t *fb_ptr = (uint32_t *)g_fb->address;
    uint32_t c_fill = pack_color(0xF5F3EF);
    uint32_t c_edge = pack_color(g_cursor_accent);
    for (int32_t dy = 0; dy < CUR_H; dy++) {
        int32_t py = cy + dy;
        if (py < 0 || (uint32_t)py >= g_fb_h) continue;
        uint32_t *row = fb_ptr + (uint32_t)py * g_fb_stride;
        for (int32_t dx = 0; dx < CUR_W; dx++) {
            int32_t px = cx + dx;
            if (px < 0 || (uint32_t)px >= g_fb_w) continue;
            uint16_t bit = (uint16_t)(0x800u >> dx);
            if (cursor_fill[dy] & bit) row[px] = c_fill;
            else if (cursor_mask[dy] & bit) row[px] = c_edge;
        }
    }
    g_cur_drawn_x = cx;
    g_cur_drawn_y = cy;
}

static inline void blit_row_u32(uint32_t *dst, const uint32_t *src, uint32_t count) {
    if (g_native_rgb) {
        uint32_t i = 0;
        if ((((uintptr_t)dst | (uintptr_t)src) & 7u) == 0) {
            uint64_t *d64 = (uint64_t *)dst;
            const uint64_t *s64 = (const uint64_t *)src;
            uint32_t pairs = count >> 1;
            for (uint32_t p = 0; p < pairs; p++) d64[p] = s64[p];
            i = pairs << 1;
        }
        for (; i < count; i++) dst[i] = src[i];
    } else {
        for (uint32_t i = 0; i < count; i++) dst[i] = pack_color(src[i]);
    }
}

static void vram_restore_rect_from_bb(int32_t rx, int32_t ry, int32_t rw, int32_t rh) {
    if (!g_fb || !g_use_bb) return;
    if (rx < 0) { rw += rx; rx = 0; }
    if (ry < 0) { rh += ry; ry = 0; }
    if (rw <= 0 || rh <= 0) return;
    uint32_t max_x = ((uint32_t)(rx + rw) > g_fb_w) ? g_fb_w : (uint32_t)(rx + rw);
    uint32_t max_y = ((uint32_t)(ry + rh) > g_fb_h) ? g_fb_h : (uint32_t)(ry + rh);
    if ((uint32_t)rx >= max_x || (uint32_t)ry >= max_y) return;
    uint32_t count = max_x - (uint32_t)rx;
    uint32_t *fb_ptr = (uint32_t *)g_fb->address;
    for (uint32_t y = (uint32_t)ry; y < max_y; y++) {
        blit_row_u32(fb_ptr + y * g_fb_stride + (uint32_t)rx,
                     g_backbuf + y * g_fb_w + (uint32_t)rx, count);
    }
}

void hal_present(void) {
    if (!g_fb) return;
    if (g_use_bb) {
        uint32_t *fb_ptr = (uint32_t *)g_fb->address;
        for (uint32_t y = 0; y < g_fb_h; y++) {
            blit_row_u32(fb_ptr + y * g_fb_stride, g_backbuf + y * g_fb_w, g_fb_w);
        }
    }
    vram_draw_cursor_at(g_mouse_x, g_mouse_y);
}

void hal_present_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!g_fb) return;
    if (g_use_bb) {
        if (g_cur_drawn_x >= 0 && (g_cur_drawn_x != g_mouse_x || g_cur_drawn_y != g_mouse_y)) {
            vram_restore_rect_from_bb(g_cur_drawn_x, g_cur_drawn_y, CUR_W, CUR_H);
        }
        vram_restore_rect_from_bb((int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h);
    }
    vram_draw_cursor_at(g_mouse_x, g_mouse_y);
}

void hal_present_cursor(void) {
    if (!g_fb) return;
    if (g_use_bb && g_cur_drawn_x >= 0) {
        vram_restore_rect_from_bb(g_cur_drawn_x, g_cur_drawn_y, CUR_W, CUR_H);
    }
    vram_draw_cursor_at(g_mouse_x, g_mouse_y);
}

static bool ps2_wait_write(void) {
    for (uint32_t i = 0; i < 50000; i++) {
        if ((inb(0x64) & 0x02) == 0) return true;
        __asm__ volatile ("pause");
    }
    return false;
}

static bool ps2_wait_read_any(void) {
    for (uint32_t i = 0; i < 50000; i++) {
        if ((inb(0x64) & 0x01) != 0) return true;
        __asm__ volatile ("pause");
    }
    return false;
}

static void ps2_drain(void) {
    for (int i = 0; i < 64; i++) {
        if ((inb(0x64) & 0x01) == 0) break;
        (void)inb(0x60);
        io_wait();
    }
}

static void ps2_mouse_write(uint8_t val) {
    if (!ps2_wait_write()) return;
    outb(0x64, 0xD4);
    if (!ps2_wait_write()) return;
    outb(0x60, val);
    for (uint32_t i = 0; i < 50000; i++) {
        uint8_t st = inb(0x64);
        if (st & 0x01) {
            uint8_t b = inb(0x60);
            if ((st & 0x20) && b == 0xFA) return;
        }
        __asm__ volatile ("pause");
    }
}

static void ps2_mouse_init(void) {
    if (g_fb) {
        g_mouse_x = (int32_t)(g_fb_w / 2);
        g_mouse_y = (int32_t)(g_fb_h / 2);
    }
    if (ps2_wait_write()) outb(0x64, 0xAD);
    if (ps2_wait_write()) outb(0x64, 0xA7);
    ps2_drain();

    if (ps2_wait_write()) {
        outb(0x64, 0x20);
        if (ps2_wait_read_any()) {
            uint8_t cmd = inb(0x60);
            cmd = (uint8_t)((cmd & ~0x33u) | 0x40u);
            if (ps2_wait_write()) {
                outb(0x64, 0x60);
                if (ps2_wait_write()) outb(0x60, cmd);
            }
        }
    }

    if (ps2_wait_write()) outb(0x64, 0xAE);
    if (ps2_wait_write()) outb(0x64, 0xA8);
    ps2_drain();
    ps2_mouse_write(0xF6);
    ps2_mouse_write(0xF4);
    hal_delay_ms(5);
    ps2_drain();
    g_mouse_cycle = 0;
    g_mouse_buttons = 0;
    g_mouse_moved = false;
    g_mouse_clicked_latch = false;
}

static const char scancode_lower[128] = {
    0,  27, '1','2','3','4','5','6','7','8','9','0','-','=','\b',
    '\t','q','w','e','r','t','y','u','i','o','p','[',']','\n',
    0, 'a','s','d','f','g','h','j','k','l',';','\'','`',
    0, '\\','z','x','c','v','b','n','m',',','.','/', 0,
    '*', 0, ' '
};

static const char scancode_upper[128] = {
    0,  27, '!','@','#','$','%','^','&','*','(',')','_','+','\b',
    '\t','Q','W','E','R','T','Y','U','I','O','P','{','}','\n',
    0, 'A','S','D','F','G','H','J','K','L',':','"','~',
    0, '|','Z','X','C','V','B','N','M','<','>','?', 0,
    '*', 0, ' '
};

uint32_t hal_poll_key(void) {
    uint32_t key_ret = 0;
    for (int iter = 0; iter < 16; iter++) {
        uint8_t status = inb(0x64);
        if ((status & 0x01) == 0) break;

        if ((status & 0x20) != 0) {
            uint8_t b = inb(0x60);
            if (g_mouse_cycle == 0 && (b & 0x08) == 0) continue;
            g_mouse_pkt[g_mouse_cycle++] = b;
            if (g_mouse_cycle == 3) {
                g_mouse_cycle = 0;
                uint8_t flags = g_mouse_pkt[0];
                if ((flags & 0xC0) == 0) {
                    int32_t dx = (int32_t)g_mouse_pkt[1] - ((flags & 0x10) ? 256 : 0);
                    int32_t dy = (int32_t)g_mouse_pkt[2] - ((flags & 0x20) ? 256 : 0);
                    g_mouse_x += dx;
                    g_mouse_y -= dy;
                    if (g_fb) {
                        if (g_mouse_x < 0) g_mouse_x = 0;
                        if (g_mouse_y < 0) g_mouse_y = 0;
                        if (g_mouse_x >= (int32_t)g_fb_w - 2) g_mouse_x = (int32_t)g_fb_w - 2;
                        if (g_mouse_y >= (int32_t)g_fb_h - 2) g_mouse_y = (int32_t)g_fb_h - 2;
                    }
                    g_mouse_moved = true;
                }
                uint32_t new_btns = (uint32_t)(flags & 0x07);
                if ((new_btns & 1u) != 0 && (g_mouse_buttons & 1u) == 0) {
                    g_mouse_clicked_latch = true;
                    g_click_x = g_mouse_x;
                    g_click_y = g_mouse_y;
                }
                g_mouse_buttons = new_btns;
            }
            continue;
        }

        uint8_t sc = inb(0x60);
        if (sc == 0xE0) { g_e0 = true; continue; }
        if (g_e0) {
            g_e0 = false;
            if (sc & 0x80) continue;
            if (sc == 0x48) { key_ret = 128; break; }
            if (sc == 0x50) { key_ret = 129; break; }
            if (sc == 0x4B) { key_ret = 130; break; }
            if (sc == 0x4D) { key_ret = 131; break; }
            continue;
        }
        if (sc == 0x2A || sc == 0x36) { g_shift = true; continue; }
        if (sc == 0xAA || sc == 0xB6) { g_shift = false; continue; }
        if (sc & 0x80) continue;
        if (sc >= 0x3B && sc <= 0x44) { key_ret = 132u + (sc - 0x3Bu); break; } /* F1..F10 */
        char c = g_shift ? scancode_upper[sc] : scancode_lower[sc];
        if (c != 0) {
            key_ret = (uint32_t)(uint8_t)c;
            break;
        }
    }
    return key_ret;
}

uint32_t hal_mouse_x(void) { return (uint32_t)g_mouse_x; }
uint32_t hal_mouse_y(void) { return (uint32_t)g_mouse_y; }
uint32_t hal_click_x(void) { return (uint32_t)g_click_x; }
uint32_t hal_click_y(void) { return (uint32_t)g_click_y; }
uint32_t hal_mouse_buttons(void) { return g_mouse_buttons; }
uint32_t hal_mouse_moved(void) { uint32_t m = g_mouse_moved ? 1u : 0u; g_mouse_moved = false; return m; }
uint32_t hal_mouse_clicked(void) { uint32_t c = g_mouse_clicked_latch ? 1u : 0u; g_mouse_clicked_latch = false; return c; }

/* ---- Static BloodFS & Kernel Storage (64 KB, zero heap) ---- */

static uint8_t g_scratch_mem[65536];

uint32_t hal_mem_read(uint32_t idx) {
    if (idx >= sizeof(g_scratch_mem)) return 0;
    return (uint32_t)g_scratch_mem[idx];
}

void hal_mem_write(uint32_t idx, uint32_t val) {
    if (idx >= sizeof(g_scratch_mem)) return;
    g_scratch_mem[idx] = (uint8_t)(val & 0xFFu);
}

/* ---- Real 64-bit x86_64 IDT & CPU Exception Dump Screen ---- */

struct IdtEntry {
    uint16_t off_lo;
    uint16_t sel;
    uint8_t  ist;
    uint8_t  attr;
    uint16_t off_mid;
    uint32_t off_hi;
    uint32_t zero;
} __attribute__((packed));

struct IdtPtr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

static struct IdtEntry g_idt[32];

static void draw_hex64(uint32_t x, uint32_t y, uint64_t val, uint32_t fg, uint32_t bg) {
    static const char hex[] = "0123456789ABCDEF";
    hal_draw_char(x, y, '0', fg, bg, 1);
    hal_draw_char(x + 8, y, 'x', fg, bg, 1);
    for (int i = 0; i < 16; i++) {
        uint8_t nib = (uint8_t)((val >> (60 - i * 4)) & 0xFu);
        hal_draw_char(x + 16 + (uint32_t)i * 8, y, (uint32_t)hex[nib], fg, bg, 1);
    }
}

static void draw_str_raw(uint32_t x, uint32_t y, const char *s, uint32_t fg, uint32_t bg, uint32_t scale) {
    for (uint32_t i = 0; s[i]; i++) hal_draw_char(x + i * 8 * scale, y, (uint32_t)s[i], fg, bg, scale);
}

static void blood_exception_screen(const char *name, uint64_t rip, uint64_t rsp, uint64_t cr2) {
    serial_puts("\n[BLOODOS CPU EXCEPTION] ");
    serial_puts(name);
    serial_puts("\n");
    if (g_fb && g_fb->bpp == 32) {
        g_use_bb = false;
        hal_fill_rect(0, 0, g_fb_w, g_fb_h, 0x0A0A0A);
        hal_fill_rect(0, 0, g_fb_w, 68, 0xDC1F3A);
        draw_str_raw(24, 18, "BLOODOS CPU EXCEPTION: ", 0xE3E1DD, 0xDC1F3A, 2);
        draw_str_raw(392, 18, name, 0xFFFFFF, 0xDC1F3A, 2);
        draw_str_raw(24, 96,  "RIP:", 0x8A8A8A, 0x0A0A0A, 1); draw_hex64(72, 96, rip, 0xE3E1DD, 0x0A0A0A);
        draw_str_raw(24, 120, "RSP:", 0x8A8A8A, 0x0A0A0A, 1); draw_hex64(72, 120, rsp, 0xE3E1DD, 0x0A0A0A);
        draw_str_raw(24, 144, "CR2:", 0x8A8A8A, 0x0A0A0A, 1); draw_hex64(72, 144, cr2, 0xFF3B57, 0x0A0A0A);
        draw_str_raw(24, 188, "Kernel halted cleanly via x86_64 IDT.", 0x8A8A8A, 0x0A0A0A, 1);
    }
    hal_halt();
}

__attribute__((interrupt))
static void isr_de(void *frame) {
    uint64_t *f = (uint64_t *)frame;
    blood_exception_screen("#DE Divide Error", f[0], f[3], 0);
}
__attribute__((interrupt))
static void isr_ud(void *frame) {
    uint64_t *f = (uint64_t *)frame;
    blood_exception_screen("#UD Invalid Opcode", f[0], f[3], 0);
}
__attribute__((interrupt))
static void isr_gp(void *frame, uint64_t err) {
    (void)err;
    uint64_t *f = (uint64_t *)frame;
    blood_exception_screen("#GP General Protection", f[0], f[3], 0);
}
__attribute__((interrupt))
static void isr_pf(void *frame, uint64_t err) {
    (void)err;
    uint64_t *f = (uint64_t *)frame;
    uint64_t cr2 = 0;
    __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
    blood_exception_screen("#PF Page Fault", f[0], f[3], cr2);
}
__attribute__((interrupt))
static void isr_df(void *frame, uint64_t err) {
    (void)err;
    uint64_t *f = (uint64_t *)frame;
    blood_exception_screen("#DF Double Fault", f[0], f[3], 0);
}
__attribute__((interrupt))
static void isr_generic_err(void *frame, uint64_t err) {
    (void)err;
    uint64_t *f = (uint64_t *)frame;
    blood_exception_screen("CPU Exception (err)", f[0], f[3], 0);
}
__attribute__((interrupt))
static void isr_generic(void *frame) {
    uint64_t *f = (uint64_t *)frame;
    blood_exception_screen("Hardware Exception", f[0], f[3], 0);
}

static void idt_set_gate(int vec, uint64_t handler, uint16_t cs) {
    g_idt[vec].off_lo  = (uint16_t)(handler & 0xFFFFu);
    g_idt[vec].sel     = cs;
    g_idt[vec].ist     = 0;
    g_idt[vec].attr    = 0x8Eu; /* present, ring 0, 64-bit interrupt gate */
    g_idt[vec].off_mid = (uint16_t)((handler >> 16) & 0xFFFFu);
    g_idt[vec].off_hi  = (uint32_t)((handler >> 32) & 0xFFFFFFFFu);
    g_idt[vec].zero    = 0;
}

static void idt_init(void) {
    uint16_t cs = 0;
    __asm__ volatile ("mov %%cs, %0" : "=r"(cs));
    for (int i = 0; i < 32; i++) idt_set_gate(i, (uint64_t)isr_generic, cs);
    /* Error-code exception vectors on x86_64: 8, 10, 11, 12, 13, 14, 17, 21, 29, 30 */
    idt_set_gate(0,  (uint64_t)isr_de, cs);
    idt_set_gate(6,  (uint64_t)isr_ud, cs);
    idt_set_gate(8,  (uint64_t)isr_df, cs);
    idt_set_gate(10, (uint64_t)isr_generic_err, cs);
    idt_set_gate(11, (uint64_t)isr_generic_err, cs);
    idt_set_gate(12, (uint64_t)isr_generic_err, cs);
    idt_set_gate(13, (uint64_t)isr_gp, cs);
    idt_set_gate(14, (uint64_t)isr_pf, cs);
    idt_set_gate(17, (uint64_t)isr_generic_err, cs);
    idt_set_gate(21, (uint64_t)isr_generic_err, cs);
    idt_set_gate(29, (uint64_t)isr_generic_err, cs);
    idt_set_gate(30, (uint64_t)isr_generic_err, cs);
    struct IdtPtr ptr = { (uint16_t)(sizeof(g_idt) - 1), (uint64_t)g_idt };
    __asm__ volatile ("lidt %0" : : "m"(ptr));
}

/* ---- Bare-Metal Blood Runtime & x86_64 TLS ---- */

static __attribute__((aligned(64))) uint8_t kernel_tls_area[4096];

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

static void blood_panic(const char *reason) {
    serial_puts("\n[BLOOD KERNEL PANIC] ");
    serial_puts(reason);
    serial_puts("\n");
    if (g_fb && g_fb->bpp == 32) {
        g_use_bb = false;
        hal_fill_rect(0, 0, g_fb_w, g_fb_h, 0x0A0A0A);
        hal_fill_rect(0, 0, g_fb_w, 72, 0xDC1F3A);
        draw_str_raw(24, 20, "BLOODOS KERNEL PANIC: ", 0xE3E1DD, 0xDC1F3A, 2);
        draw_str_raw(376, 20, reason, 0xFFFFFF, 0xDC1F3A, 2);
        draw_str_raw(24, 100, "System halted. Press power button or reboot.", 0xE3E1DD, 0x0A0A0A, 1);
    }
    hal_halt();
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
void _exit(int code) { (void)code; blood_panic("_exit called"); }

/* ---- Entry Point from Limine -> Blood Kernel ---- */

extern uint32_t blood_kmain(void);

void _start(void) {
    serial_init();
    serial_puts("[BloodOS] Limine handoff OK\n");

    if (!LIMINE_BASE_REVISION_SUPPORTED) {
        serial_puts("[BloodOS] Unsupported Limine base revision\n");
        hal_halt();
    }
    if (framebuffer_request.response == NULL ||
        framebuffer_request.response->framebuffer_count < 1) {
        serial_puts("[BloodOS] No framebuffer provided\n");
        hal_halt();
    }

    g_fb = framebuffer_request.response->framebuffers[0];
    if (g_fb->bpp != 32) {
        serial_puts("[BloodOS] Unsupported framebuffer BPP (expected 32)\n");
        hal_halt();
    }
    g_fb_w = (uint32_t)g_fb->width;
    g_fb_h = (uint32_t)g_fb->height;
    g_fb_stride = (uint32_t)(g_fb->pitch / 4);
    g_r_shift = g_fb->red_mask_shift;
    g_g_shift = g_fb->green_mask_shift;
    g_b_shift = g_fb->blue_mask_shift;
    g_native_rgb = (g_r_shift == 16 && g_g_shift == 8 && g_b_shift == 0);
    g_use_bb = ((uint64_t)g_fb_w * (uint64_t)g_fb_h <= MAX_BB_PIXELS);

    idt_init();
    memmap_init();
    pci_scan_init();
    cpu_brand_init();
    ps2_mouse_init();

    uint64_t fs_base = (uint64_t)(kernel_tls_area + sizeof(kernel_tls_area) - 64);
    *(uint64_t *)fs_base = fs_base;
    wrmsr(0xC0000100, fs_base);

    serial_puts("[BloodOS] v0.5.0 IDT + MemMap + PCI + BloodFS HAL ready -> blood_kmain\n");
    (void)blood_kmain();
    hal_halt();
}
