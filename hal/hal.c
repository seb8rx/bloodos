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

__attribute__((used, section(".limine_requests")))
static volatile struct limine_hhdm_request hhdm_request = {
    .id = LIMINE_HHDM_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_kernel_address_request kaddr_request = {
    .id = LIMINE_KERNEL_ADDRESS_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests_end")))
static volatile LIMINE_REQUESTS_END_MARKER;

/* ---- Freestanding Memory Primitives ---- */

typedef uint64_t __attribute__((may_alias)) u64_alias;

void *memcpy(void *dest, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dest;
    const uint8_t *s = (const uint8_t *)src;
    if ((((uintptr_t)d | (uintptr_t)s) & 7u) == 0) {
        u64_alias *d64 = (u64_alias *)d;
        const u64_alias *s64 = (const u64_alias *)s;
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

/* ---- Low-level x86_64 Port I/O, MSR, Halt, Idle, Reboot ---- */

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}
static inline uint8_t inb(uint16_t port) {
    uint8_t ret;
    __asm__ volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}
static inline void outw(uint16_t port, uint16_t val) {
    __asm__ volatile ("outw %0, %1" : : "a"(val), "Nd"(port));
}
static inline uint16_t inw(uint16_t port) {
    uint16_t ret;
    __asm__ volatile ("inw %1, %0" : "=a"(ret) : "Nd"(port));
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
static inline void io_wait(void) { outb(0x80, 0); }

static inline void wrmsr(uint32_t msr, uint64_t value) {
    uint32_t lo = (uint32_t)value;
    uint32_t hi = (uint32_t)(value >> 32);
    __asm__ volatile ("wrmsr" : : "c"(msr), "a"(lo), "d"(hi));
}

void hal_halt(void) {
    for (;;) { __asm__ volatile ("cli; hlt"); }
}

void hal_cpu_pause(void) { __asm__ volatile ("pause"); }

static volatile uint64_t g_ticks_ms = 0;
static bool g_irq0_alive = false;

uint64_t hal_ticks_ms(void) {
    return g_ticks_ms;
}

static void delay_ms_pit2(uint32_t ms) {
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

void hal_delay_ms(uint32_t ms) {
    uint64_t flags = 0;
    __asm__ volatile ("pushfq; pop %0" : "=r"(flags));
    if (g_irq0_alive && (flags & 0x200u)) {
        uint64_t target = g_ticks_ms + (uint64_t)ms;
        while (g_ticks_ms < target) {
            __asm__ volatile ("hlt");
        }
        return;
    }
    delay_ms_pit2(ms);
}

/* Hardware PC Speaker Beep (PIT Ch2 + Port 0x61) */
void hal_beep(uint32_t freq_hz, uint32_t ms) {
    if (freq_hz < 20u || freq_hz > 20000u || ms == 0) return;
    if (ms > 1000u) ms = 1000u;
    uint32_t div = 1193180u / freq_hz;
    if (div < 1u) div = 1u;
    if (div > 65535u) div = 65535u;
    outb(0x43, 0xB6); /* Ch2, lobyte/hibyte, mode 3 square wave */
    outb(0x42, (uint8_t)(div & 0xFFu));
    outb(0x42, (uint8_t)((div >> 8) & 0xFFu));
    uint8_t spk = inb(0x61);
    outb(0x61, (uint8_t)(spk | 0x03u));
    uint64_t flags = 0;
    __asm__ volatile ("pushfq; pop %0" : "=r"(flags));
    if (g_irq0_alive && (flags & 0x200u)) {
        uint64_t target = g_ticks_ms + (uint64_t)ms;
        while (g_ticks_ms < target) __asm__ volatile ("hlt");
    } else {
        for (uint32_t i = 0; i < ms * 4000u; i++) __asm__ volatile ("pause");
    }
    outb(0x61, (uint8_t)(spk & ~0x03u));
}

static uint32_t g_volume = 70u;

uint32_t hal_get_volume(void) { return g_volume; }
void hal_set_volume(uint32_t pct) {
    if (pct > 100u) pct = 100u;
    g_volume = pct;
}
void hal_play_tone(uint32_t freq_hz, uint32_t ms) {
    if (g_volume == 0u) return;
    hal_beep(freq_hz, ms);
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
            while (g_cpu_brand[start + j]) { g_cpu_brand[j] = g_cpu_brand[start + j]; j++; }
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
    return (idx < g_cpu_brand_len) ? (uint32_t)(uint8_t)g_cpu_brand[idx] : 0;
}

/* ---- Limine Physical Memory Map ---- */

static uint64_t g_ram_usable_mb = 0;
static uint64_t g_ram_total_mb = 0;
static uint32_t g_memmap_count = 0;

static void memmap_init(void) {
    if (!memmap_request.response) return;
    uint64_t usable = 0, total = 0;
    uint64_t cnt = memmap_request.response->entry_count;
    g_memmap_count = (cnt > 64) ? 64u : (uint32_t)cnt;
    for (uint64_t i = 0; i < cnt; i++) {
        struct limine_memmap_entry *e = memmap_request.response->entries[i];
        if (e->type == LIMINE_MEMMAP_USABLE) { usable += e->length; total += e->length; }
        else if (e->type == LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE ||
                 e->type == LIMINE_MEMMAP_KERNEL_AND_MODULES ||
                 e->type == LIMINE_MEMMAP_ACPI_RECLAIMABLE) { total += e->length; }
    }
    g_ram_usable_mb = usable / (1024ull * 1024ull);
    g_ram_total_mb  = total / (1024ull * 1024ull);
}

uint32_t hal_ram_usable_mb(void) { return (uint32_t)g_ram_usable_mb; }
uint32_t hal_ram_total_mb(void)  { return (uint32_t)g_ram_total_mb; }
uint32_t hal_memmap_count(void)  { return g_memmap_count; }
uint64_t hal_memmap_base(uint32_t idx) { return (memmap_request.response && idx < g_memmap_count) ? memmap_request.response->entries[idx]->base : 0; }
uint64_t hal_memmap_len(uint32_t idx)  { return (memmap_request.response && idx < g_memmap_count) ? memmap_request.response->entries[idx]->length : 0; }
uint32_t hal_memmap_type(uint32_t idx) { return (memmap_request.response && idx < g_memmap_count) ? (uint32_t)memmap_request.response->entries[idx]->type : 0; }

/* ---- Real PCI Bus Scanner (Ports 0xCF8 / 0xCFC) ---- */

#define MAX_PCI_DEVS 64
struct PciDev {
    uint8_t bus, slot, func, class_code, subclass;
    uint16_t vendor_id, device_id;
};
static struct PciDev g_pci_devs[MAX_PCI_DEVS];
static uint32_t g_pci_count = 0;

static uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    uint32_t addr = (1u << 31) | ((uint32_t)bus << 16) | ((uint32_t)slot << 11) |
                    ((uint32_t)func << 8) | ((uint32_t)offset & 0xFCu);
    outl(0xCF8, addr);
    return inl(0xCFC);
}

static void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val) {
    uint32_t addr = (1u << 31) | ((uint32_t)bus << 16) | ((uint32_t)slot << 11) |
                    ((uint32_t)func << 8) | ((uint32_t)offset & 0xFCu);
    outl(0xCF8, addr);
    outl(0xCFC, val);
}

static void pci_scan_init(void) {
    g_pci_count = 0;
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
                p->bus = (uint8_t)bus; p->slot = slot; p->func = func;
                p->vendor_id = ven; p->device_id = dev;
                p->class_code = (uint8_t)((cls >> 24) & 0xFFu);
                p->subclass   = (uint8_t)((cls >> 16) & 0xFFu);
            }
        }
    }
}

uint32_t hal_pci_count(void) { return g_pci_count; }

/* AMD Family 10h/12h/14h/15h (K10/Llano) Northbridge PCI 00:18.3 reg 0xA4 Tctl thermal sensor */
uint32_t hal_cpu_temp_c(void) {
    uint32_t id = pci_read32(0, 24, 3, 0x00);
    uint16_t ven = (uint16_t)(id & 0xFFFFu);
    uint16_t dev = (uint16_t)(id >> 16);
    if (ven != 0x1022u) return 0;
    if (dev != 0x1203u && dev != 0x1303u && dev != 0x1703u && dev != 0x1603u && dev != 0x1403u) return 0;
    uint32_t reg = pci_read32(0, 24, 3, 0xA4);
    uint32_t deg = reg >> 24; /* bits [31:21] in 0.125 C units -> >> 24 = integer C */
    return (deg >= 10u && deg <= 120u) ? deg : 0;
}
uint32_t hal_pci_vendor(uint32_t i)   { return (i < g_pci_count) ? g_pci_devs[i].vendor_id : 0; }
uint32_t hal_pci_device(uint32_t i)   { return (i < g_pci_count) ? g_pci_devs[i].device_id : 0; }
uint32_t hal_pci_class(uint32_t i)    { return (i < g_pci_count) ? g_pci_devs[i].class_code : 0; }
uint32_t hal_pci_subclass(uint32_t i) { return (i < g_pci_count) ? g_pci_devs[i].subclass : 0; }
uint32_t hal_pci_bdf(uint32_t i) {
    return (i < g_pci_count) ? (((uint32_t)g_pci_devs[i].bus << 8) | ((uint32_t)g_pci_devs[i].slot << 3) | (uint32_t)g_pci_devs[i].func) : 0;
}

/* ---- CMOS Real-Time Clock (RTC) ---- */

static uint8_t cmos_read(uint8_t reg) {
    outb(0x70, reg);
    io_wait();
    return inb(0x71);
}
static uint8_t bcd_to_bin(uint8_t v) { return (uint8_t)((v & 0x0F) + ((v >> 4) * 10)); }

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
        if ((reg_b & 0x02) == 0) val = (uint8_t)((val % 12) + (pm ? 12 : 0));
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
    outb(0x3F8 + 7, 0x5A); io_wait();
    if (inb(0x3F8 + 7) != 0x5A) { g_serial_ok = false; return; }
    outb(0x3F8 + 7, 0xA5); io_wait();
    if (inb(0x3F8 + 7) != 0xA5) { g_serial_ok = false; return; }
    outb(0x3F8 + 1, 0x00); outb(0x3F8 + 3, 0x80); outb(0x3F8 + 0, 0x03);
    outb(0x3F8 + 1, 0x00); outb(0x3F8 + 3, 0x03); outb(0x3F8 + 2, 0xC7); outb(0x3F8 + 4, 0x0B);
    g_serial_ok = true;
}

void hal_serial_write_byte(uint8_t b) {
    if (!g_serial_ok) return;
    for (uint32_t guard = 0; guard < 10000; guard++) {
        if ((inb(0x3F8 + 5) & 0x20) != 0) { outb(0x3F8, b); return; }
    }
}

static void serial_puts(const char *s) {
    if (!g_serial_ok) return;
    while (*s) { if (*s == '\n') hal_serial_write_byte('\r'); hal_serial_write_byte((uint8_t)*s++); }
}

/* ---- Double-Buffered 32bpp Graphics Engine + Cached Wallpaper ---- */

#define MAX_BB_PIXELS (1920u * 1080u)
static __attribute__((aligned(32))) uint32_t g_backbuf[MAX_BB_PIXELS];
static __attribute__((aligned(32))) uint32_t g_wallbuf[MAX_BB_PIXELS];
static bool g_use_bb = false;
static bool g_wall_ready = false;
static uint32_t g_wall_cached_theme = 0xFFFFFFFFu;

static struct limine_framebuffer *g_fb = NULL;
static uint32_t g_fb_w = 0, g_fb_h = 0, g_fb_stride = 0;
static uint8_t g_r_shift = 16, g_g_shift = 8, g_b_shift = 0;
static bool g_native_rgb = true;
static uint32_t g_cursor_accent = 0xDC1F3A;

static inline uint32_t pack_color(uint32_t rgb) {
    if (g_native_rgb) return rgb;
    return (((rgb >> 16) & 0xFFu) << g_r_shift) | (((rgb >> 8) & 0xFFu) << g_g_shift) | ((rgb & 0xFFu) << g_b_shift);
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
    if (g_use_bb) { uint32_t idx = y * g_fb_w + x; g_backbuf[idx] = blend_rgb(g_backbuf[idx], color, alpha); }
    else if (alpha >= 128) { ((uint32_t *)g_fb->address)[y * g_fb_stride + x] = pack_color(color); }
}

void hal_fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    if (!g_fb || w == 0 || h == 0 || x >= g_fb_w || y >= g_fb_h) return;
    uint64_t ex = (uint64_t)x + (uint64_t)w, ey = (uint64_t)y + (uint64_t)h;
    uint32_t max_x = (ex > g_fb_w) ? g_fb_w : (uint32_t)ex;
    uint32_t max_y = (ey > g_fb_h) ? g_fb_h : (uint32_t)ey;
    if (g_use_bb) {
        for (uint32_t py = y; py < max_y; py++) {
            uint32_t *row = g_backbuf + py * g_fb_w;
            for (uint32_t px = x; px < max_x; px++) row[px] = color;
        }
    } else {
        uint32_t raw = pack_color(color), *fb_ptr = (uint32_t *)g_fb->address;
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
    uint64_t ex = (uint64_t)x + (uint64_t)w, ey = (uint64_t)y + (uint64_t)h;
    uint32_t max_x = (ex > g_fb_w) ? g_fb_w : (uint32_t)ex;
    uint32_t max_y = (ey > g_fb_h) ? g_fb_h : (uint32_t)ey;
    uint32_t inv = 255u - alpha;
    uint32_t fr = ((color >> 16) & 0xFFu) * alpha, fg = ((color >> 8) & 0xFFu) * alpha, fb = (color & 0xFFu) * alpha;
    for (uint32_t py = y; py < max_y; py++) {
        uint32_t *row = g_backbuf + py * g_fb_w;
        for (uint32_t px = x; px < max_x; px++) {
            uint32_t bg = row[px];
            row[px] = (((fr + ((bg >> 16) & 0xFFu) * inv) >> 8) << 16) |
                      (((fg + ((bg >> 8) & 0xFFu) * inv) >> 8) << 8) |
                      ((fb + (bg & 0xFFu) * inv) >> 8);
        }
    }
}

void hal_draw_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    if (w == 0 || h == 0) return;
    hal_fill_rect(x, y, w, 1, color); hal_fill_rect(x, y + h - 1, w, 1, color);
    hal_fill_rect(x, y, 1, h, color); hal_fill_rect(x + w - 1, y, 1, h, color);
}

void hal_fill_rounded_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t color) {
    if (!g_fb || w == 0 || h == 0) return;
    if (r == 0 || r * 2 >= w || r * 2 >= h) { hal_fill_rect(x, y, w, h, color); return; }
    hal_fill_rect(x, y + r, w, h - 2 * r, color);
    for (uint32_t dy = 0; dy < r; dy++) {
        uint32_t dist = r - dy, inset = 0;
        while (inset < r && (r - inset) * (r - inset) + dist * dist > r * r) inset++;
        if (w > 2 * inset) { hal_fill_rect(x + inset, y + dy, w - 2 * inset, 1, color); hal_fill_rect(x + inset, y + h - 1 - dy, w - 2 * inset, 1, color); }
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
        if (w > 2 * inset) { hal_blend_rect(x + inset, y + dy, w - 2 * inset, 1, color, alpha); hal_blend_rect(x + inset, y + h - 1 - dy, w - 2 * inset, 1, color, alpha); }
    }
}

void hal_draw_rounded_border(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t color) {
    if (!g_fb || w < 4 || h < 4) return;
    if (r * 2 >= w || r * 2 >= h) { hal_draw_rect(x, y, w, h, color); return; }
    hal_fill_rect(x + r, y, w - 2 * r, 2, color); hal_fill_rect(x + r, y + h - 2, w - 2 * r, 2, color);
    hal_fill_rect(x, y + r, 2, h - 2 * r, color); hal_fill_rect(x + w - 2, y + r, 2, h - 2 * r, color);
    for (uint32_t dy = 0; dy < r; dy++) {
        uint32_t dist = r - dy, inset = 0;
        while (inset < r && (r - inset) * (r - inset) + dist * dist > r * r) inset++;
        hal_fill_rect(x + inset, y + dy, 2, 1, color); hal_fill_rect(x + w - 2 - inset, y + dy, 2, 1, color);
        hal_fill_rect(x + inset, y + h - 1 - dy, 2, 1, color); hal_fill_rect(x + w - 2 - inset, y + h - 1 - dy, 2, 1, color);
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
        uint32_t cx1 = g_fb_w / 2, cy1 = (g_fb_h * 7) / 8, cx2 = (g_fb_w * 4) / 5, cy2 = g_fb_h / 5;
        uint64_t max_r2 = (uint64_t)g_fb_w * (uint64_t)g_fb_w / 2 + 1;
        uint64_t inv_scale = (255ull << 24) / max_r2;
        for (uint32_t y = 0; y < g_fb_h; y++) {
            uint32_t *row = g_wallbuf + y * g_fb_w;
            int64_t dy1 = (int64_t)y - (int64_t)cy1, dy2 = (int64_t)y - (int64_t)cy2;
            uint64_t dy1_2 = (uint64_t)(dy1 * dy1) * 2, dy2_2 = (uint64_t)(dy2 * dy2) * 3;
            for (uint32_t x = 0; x < g_fb_w; x++) {
                int64_t dx1 = (int64_t)x - (int64_t)cx1, dx2 = (int64_t)x - (int64_t)cx2;
                uint64_t d1 = (uint64_t)(dx1 * dx1) + dy1_2, d2 = (uint64_t)(dx2 * dx2) + dy2_2;
                uint32_t g1 = 0, g2 = 0;
                if (d1 < max_r2) { uint32_t inv = (uint32_t)(((max_r2 - d1) * inv_scale) >> 24); if (inv > 255u) inv = 255u; g1 = (inv * inv) >> 8; }
                if (d2 < max_r2) { uint32_t inv = (uint32_t)(((max_r2 - d2) * inv_scale) >> 24); if (inv > 255u) inv = 255u; g2 = (inv * inv) >> 9; }
                uint32_t glow = g1 + g2; if (glow > 255u) glow = 255u;
                uint32_t r = br + ((glow * gr) >> 8), g = bg + ((glow * gg) >> 8), b = bb + ((glow * gb) >> 8);
                if (r > 255u) r = 255u; if (g > 255u) g = 255u; if (b > 255u) b = 255u;
                row[x] = (r << 16) | (g << 8) | b;
            }
        }
        for (uint32_t y = 52; y + 16 < g_fb_h; y += 28)
            for (uint32_t x = 24; x + 24 < g_fb_w; x += 28) {
                g_wallbuf[y * g_fb_w + x] = blend_rgb(g_wallbuf[y * g_fb_w + x], dot_c, 48);
                g_wallbuf[y * g_fb_w + x + 1] = blend_rgb(g_wallbuf[y * g_fb_w + x + 1], dot_c, 22);
            }
        g_wall_cached_theme = theme_id;
        g_wall_ready = true;
    }
    memcpy(g_backbuf, g_wallbuf, (size_t)g_fb_w * (size_t)g_fb_h * 4);
}

void hal_restore_wallpaper_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!g_fb || !g_use_bb || !g_wall_ready || w == 0 || h == 0 || x >= g_fb_w || y >= g_fb_h) return;
    uint64_t ex = (uint64_t)x + (uint64_t)w, ey = (uint64_t)y + (uint64_t)h;
    uint32_t max_x = (ex > g_fb_w) ? g_fb_w : (uint32_t)ex, max_y = (ey > g_fb_h) ? g_fb_h : (uint32_t)ey;
    uint32_t count = max_x - x;
    for (uint32_t py = y; py < max_y; py++) memcpy(g_backbuf + py * g_fb_w + x, g_wallbuf + py * g_fb_w + x, (size_t)count * 4);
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

/* ---- Interrupt-Driven PS/2 Keyboard (DE/US) + PS/2 Mouse + 64-bit VRAM Presenter ---- */

static uint32_t g_keymap = 1; /* 0 = US QWERTY, 1 = DE QWERTZ (default) */
static bool g_shift = false;
static bool g_altgr = false;
static bool g_e0 = false;

/* Lock-free single-producer (IRQ1) / single-consumer (main loop) scancode ring */
#define KBD_RING_SIZE 64u
static volatile uint8_t g_kbd_ring[KBD_RING_SIZE];
static volatile uint32_t g_kbd_head = 0;
static volatile uint32_t g_kbd_tail = 0;

static volatile int32_t g_mouse_x = 320;
static volatile int32_t g_mouse_y = 240;
static volatile uint32_t g_mouse_buttons = 0;
static volatile uint8_t g_mouse_cycle = 0;
static uint8_t g_mouse_pkt[3];
static volatile bool g_mouse_moved = false;
static volatile bool g_mouse_clicked_latch = false;
static volatile bool g_mouse_rclicked_latch = false;
static volatile int32_t g_click_x = 320;
static volatile int32_t g_click_y = 240;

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
    uint32_t c_fill = pack_color(0xF5F3EF), c_edge = pack_color(g_cursor_accent);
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
    g_cur_drawn_x = cx; g_cur_drawn_y = cy;
}

static uint32_t g_brightness = 100u; /* 20..100% software display brightness */

uint32_t hal_get_brightness(void) { return g_brightness; }
void     hal_set_brightness(uint32_t pct) {
    if (pct < 20u) pct = 20u;
    if (pct > 100u) pct = 100u;
    g_brightness = pct;
}

static inline uint32_t scale_rgb_brightness(uint32_t c, uint32_t s256) {
    uint32_t r = (((c >> 16) & 0xFFu) * s256) >> 8;
    uint32_t g = (((c >> 8) & 0xFFu) * s256) >> 8;
    uint32_t b = ((c & 0xFFu) * s256) >> 8;
    return (r << 16) | (g << 8) | b;
}

static inline void blit_row_u32(uint32_t *dst, const uint32_t *src, uint32_t count) {
    if (g_brightness >= 100u) {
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
    } else {
        uint32_t s256 = (g_brightness * 256u) / 100u;
        if (g_native_rgb) {
            for (uint32_t i = 0; i < count; i++) dst[i] = scale_rgb_brightness(src[i], s256);
        } else {
            for (uint32_t i = 0; i < count; i++) dst[i] = pack_color(scale_rgb_brightness(src[i], s256));
        }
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

static inline void read_mouse_xy(int32_t *ox, int32_t *oy) {
    uint64_t flags;
    __asm__ volatile ("pushfq; pop %0; cli" : "=r"(flags));
    *ox = g_mouse_x;
    *oy = g_mouse_y;
    if (flags & 0x200u) __asm__ volatile ("sti");
}

void hal_present(void) {
    if (!g_fb) return;
    int32_t mx, my;
    read_mouse_xy(&mx, &my);
    if (g_use_bb) {
        uint32_t *fb_ptr = (uint32_t *)g_fb->address;
        for (uint32_t y = 0; y < g_fb_h; y++) blit_row_u32(fb_ptr + y * g_fb_stride, g_backbuf + y * g_fb_w, g_fb_w);
    }
    vram_draw_cursor_at(mx, my);
}

void hal_present_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!g_fb) return;
    int32_t mx, my;
    read_mouse_xy(&mx, &my);
    if (g_use_bb) {
        if (g_cur_drawn_x >= 0 && (g_cur_drawn_x != mx || g_cur_drawn_y != my)) {
            vram_restore_rect_from_bb(g_cur_drawn_x, g_cur_drawn_y, CUR_W, CUR_H);
        }
        vram_restore_rect_from_bb((int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h);
    }
    vram_draw_cursor_at(mx, my);
}

void hal_present_cursor(void) {
    if (!g_fb) return;
    int32_t mx, my;
    read_mouse_xy(&mx, &my);
    if (g_use_bb && g_cur_drawn_x >= 0) {
        vram_restore_rect_from_bb(g_cur_drawn_x, g_cur_drawn_y, CUR_W, CUR_H);
    }
    vram_draw_cursor_at(mx, my);
}

/* US QWERTY & German (DE) QWERTZ Set-1 scancode tables */
static const char scancode_us_lower[128] = {
    0,  27, '1','2','3','4','5','6','7','8','9','0','-','=','\b',
    '\t','q','w','e','r','t','y','u','i','o','p','[',']','\n',
    0, 'a','s','d','f','g','h','j','k','l',';','\'','`',
    0, '\\','z','x','c','v','b','n','m',',','.','/', 0,
    '*', 0, ' '
};
static const char scancode_us_upper[128] = {
    0,  27, '!','@','#','$','%','^','&','*','(',')','_','+','\b',
    '\t','Q','W','E','R','T','Y','U','I','O','P','{','}','\n',
    0, 'A','S','D','F','G','H','J','K','L',':','"','~',
    0, '|','Z','X','C','V','B','N','M','<','>','?', 0,
    '*', 0, ' '
};
static const char scancode_de_lower[128] = {
    0,  27, '1','2','3','4','5','6','7','8','9','0','-','\'','\b',
    '\t','q','w','e','r','t','z','u','i','o','p','[','+','\n',
    0, 'a','s','d','f','g','h','j','k','l',';','\'','^',
    0, '#','y','x','c','v','b','n','m',',','.','-', 0,
    '*', 0, ' ',
    [0x56] = '<'
};
static const char scancode_de_upper[128] = {
    0,  27, '!','"','#','$','%','&','/','(',')','=','?','`','\b',
    '\t','Q','W','E','R','T','Z','U','I','O','P','{','*','\n',
    0, 'A','S','D','F','G','H','J','K','L',':','\"','~',
    0, '\'','Y','X','C','V','B','N','M',';',':','_', 0,
    '*', 0, ' ',
    [0x56] = '>'
};

static const char scancode_de_altgr[128] = {
    [0x08] = '{', [0x09] = '[', [0x0A] = ']', [0x0B] = '}', [0x0C] = '\\',
    [0x10] = '@', [0x1B] = '~', [0x56] = '|'
};

static bool g_ctrl = false;

uint32_t hal_get_keymap(void) { return g_keymap; }
void hal_set_keymap(uint32_t km) { g_keymap = (km != 0) ? 1u : 0u; }

/* Race-free atomic idle sleep (prevents lost wakeup if IRQ arrives right before hlt) */
void hal_cpu_idle(void) {
    if (!g_irq0_alive) { __asm__ volatile ("pause"); return; }
    __asm__ volatile ("cli");
    if (g_kbd_head == g_kbd_tail && !g_mouse_moved && !g_mouse_clicked_latch && !g_mouse_rclicked_latch) {
        __asm__ volatile ("sti; hlt");
    } else {
        __asm__ volatile ("sti");
    }
}

uint32_t hal_poll_key(void) {
    while (g_kbd_tail != g_kbd_head) {
        uint8_t sc = g_kbd_ring[g_kbd_tail];
        g_kbd_tail = (g_kbd_tail + 1u) & (KBD_RING_SIZE - 1u);

        if (sc == 0xE0) { g_e0 = true; continue; }
        if (g_e0) {
            g_e0 = false;
            if (sc == 0x38) { g_altgr = true; continue; }
            if (sc == 0xB8) { g_altgr = false; continue; }
            if (sc == 0x1D) { g_ctrl = true; continue; }
            if (sc == 0x9D) { g_ctrl = false; continue; }
            if (sc & 0x80) continue;
            if (sc == 0x48) return 128; /* Up */
            if (sc == 0x50) return 129; /* Down */
            if (sc == 0x4B) return 130; /* Left */
            if (sc == 0x4D) return 131; /* Right */
            if (sc == 0x49) return 145; /* PageUp */
            if (sc == 0x51) return 146; /* PageDown */
            continue;
        }
        if (sc == 0x2A || sc == 0x36) { g_shift = true; continue; }
        if (sc == 0xAA || sc == 0xB6) { g_shift = false; continue; }
        if (sc == 0x1D) { g_ctrl = true; continue; }
        if (sc == 0x9D) { g_ctrl = false; continue; }
        if (sc & 0x80) continue;
        if (sc >= 0x3B && sc <= 0x44) return 132u + (sc - 0x3Bu); /* F1..F10 (132..141) */
        if (sc == 0x58) return 151; /* F12 */
        if (g_ctrl) {
            if (sc == 0x1F) return 142; /* Ctrl+S */
            if (sc == 0x26) return 143; /* Ctrl+L */
            if (sc == 0x2E) return 144; /* Ctrl+C */
            if (sc == 0x2F) return 147; /* Ctrl+V */
            if (sc == 0x21) return 148; /* Ctrl+F */
            if (sc == 0x20) return 149; /* Ctrl+D */
            if (sc == 0x13) return 150; /* Ctrl+R */
            if (sc == 0x2C) return (g_keymap != 0) ? 153u : 152u; /* US: Ctrl+Z (152), DE: Ctrl+Y (153) */
            if (sc == 0x15) return (g_keymap != 0) ? 152u : 153u; /* US: Ctrl+Y (153), DE: Ctrl+Z (152) */
            if (sc == 0x14) return 154; /* Ctrl+T */
            if (sc == 0x11) return 155; /* Ctrl+W */
            continue;
        }
        char c = 0;
        if (g_keymap != 0 && g_altgr) {
            c = scancode_de_altgr[sc & 0x7Fu];
        }
        if (c == 0) {
            const char *tbl = (g_keymap != 0)
                ? (g_shift ? scancode_de_upper : scancode_de_lower)
                : (g_shift ? scancode_us_upper : scancode_us_lower);
            c = tbl[sc & 0x7Fu];
        }
        if (c != 0) return (uint32_t)(uint8_t)c;
    }
    return 0;
}

uint32_t hal_mouse_x(void) { return (uint32_t)g_mouse_x; }
uint32_t hal_mouse_y(void) { return (uint32_t)g_mouse_y; }
uint32_t hal_click_x(void) { return (uint32_t)g_click_x; }
uint32_t hal_click_y(void) { return (uint32_t)g_click_y; }
uint32_t hal_mouse_buttons(void) { return g_mouse_buttons; }
uint32_t hal_mouse_moved(void)   { return __atomic_exchange_n(&g_mouse_moved, false, __ATOMIC_ACQ_REL) ? 1u : 0u; }
uint32_t hal_mouse_clicked(void)  { return __atomic_exchange_n(&g_mouse_clicked_latch, false, __ATOMIC_ACQ_REL) ? 1u : 0u; }
uint32_t hal_mouse_rclicked(void) { return __atomic_exchange_n(&g_mouse_rclicked_latch, false, __ATOMIC_ACQ_REL) ? 1u : 0u; }

static bool ps2_wait_write(void) {
    for (uint32_t i = 0; i < 50000; i++) { if ((inb(0x64) & 0x02) == 0) return true; __asm__ volatile ("pause"); }
    return false;
}
static bool ps2_wait_read_any(void) {
    for (uint32_t i = 0; i < 50000; i++) { if ((inb(0x64) & 0x01) != 0) return true; __asm__ volatile ("pause"); }
    return false;
}
static void ps2_drain(void) {
    for (int i = 0; i < 64; i++) { if ((inb(0x64) & 0x01) == 0) break; (void)inb(0x60); io_wait(); }
}
static void ps2_mouse_write(uint8_t val) {
    if (!ps2_wait_write()) return;
    outb(0x64, 0xD4);
    if (!ps2_wait_write()) return;
    outb(0x60, val);
    for (uint32_t i = 0; i < 50000; i++) {
        uint8_t st = inb(0x64);
        if (st & 0x01) { uint8_t b = inb(0x60); if ((st & 0x20) && b == 0xFA) return; }
        __asm__ volatile ("pause");
    }
}

static void ps2_init(void) {
    if (g_fb) { g_mouse_x = (int32_t)(g_fb_w / 2); g_mouse_y = (int32_t)(g_fb_h / 2); }
    if (ps2_wait_write()) outb(0x64, 0xAD);
    if (ps2_wait_write()) outb(0x64, 0xA7);
    ps2_drain();

    /* Step 1: keep IRQ1/IRQ12 disabled while configuring devices */
    uint8_t cmd = 0x40u;
    if (ps2_wait_write()) {
        outb(0x64, 0x20);
        if (ps2_wait_read_any()) {
            cmd = (uint8_t)((inb(0x60) & ~0x33u) | 0x40u);
            if (ps2_wait_write()) { outb(0x64, 0x60); if (ps2_wait_write()) outb(0x60, cmd); }
        }
    }
    if (ps2_wait_write()) outb(0x64, 0xAE);
    if (ps2_wait_write()) outb(0x64, 0xA8);
    ps2_drain();
    ps2_mouse_write(0xF6);
    ps2_mouse_write(0xF4);
    delay_ms_pit2(5);
    ps2_drain();

    /* Step 2: now enable IRQ1 + IRQ12 right before sti */
    cmd |= 0x03u;
    if (ps2_wait_write()) { outb(0x64, 0x60); if (ps2_wait_write()) outb(0x60, cmd); }
    ps2_drain();

    g_mouse_cycle = 0; g_mouse_buttons = 0; g_mouse_moved = false; g_mouse_clicked_latch = false; g_mouse_rclicked_latch = false;
    g_kbd_head = 0; g_kbd_tail = 0;
}

/* ---- Static Kernel Storage (256 KB, Zero Heap) + Native AHCI SATA & ATA PIO Persistence ---- */

static uint8_t g_scratch_mem[262144];

uint32_t hal_mem_read(uint32_t idx) { return (idx < sizeof(g_scratch_mem)) ? (uint32_t)g_scratch_mem[idx] : 0; }
void hal_mem_write(uint32_t idx, uint32_t val) { if (idx < sizeof(g_scratch_mem)) g_scratch_mem[idx] = (uint8_t)(val & 0xFFu); }

#define ATA_BASE 0x1F0u
#define ATA_CTRL 0x3F6u
#define BLOODFS_LBA_START 1024u /* 512 KB offset: clear of Limine (0..128 KB) & sda1 (LBA 2048 = 1 MB) */
#define BLOODFS_LBA_END   1286u /* v2: 1 hdr + 4 meta + 256 data = 261 sectors (1024..1284) */
#define BLOODFS_MAGIC_V6  0x424C4436u /* "BLD6" (v0.7.0: 16 x 2KB) */
#define BLOODFS_MAGIC_V7  0x424C4437u /* "BLD7" (v0.8.0: 16 x 2KB + tz) */
#define BLOODFS_MAGIC_V8  0x424C4438u /* "BLD8" (v0.9.0: 32 x 4KB + tz + brightness) */

static uint32_t g_disk_mode = 0; /* 0 = RAM-only, 1 = ATA PIO, 2 = Native AHCI SATA */
static char     g_disk_model[41];
static uint32_t g_disk_model_len = 0;
static uint32_t g_disk_gb = 0;
static uint64_t g_hhdm_offset = 0;
static uint64_t g_kern_virt = 0;
static uint64_t g_kern_phys = 0;
static uint32_t g_saved_theme = 0;
static uint32_t g_saved_keymap = 1;
static uint32_t g_tz_enc = 13; /* encoded UTC offset = tz + 12 (13 => UTC+1 CET, range 0..26 => -12..+14) */

static void parse_ata_identify_info(const uint8_t *id_bytes, uint64_t total_sectors) {
    /* ATA IDENTIFY words 27..46 (bytes 54..93): 40-char ASCII model string, byte-swapped per word */
    for (uint32_t w = 0; w < 20; w++) {
        uint8_t hi = id_bytes[54 + w * 2 + 1];
        uint8_t lo = id_bytes[54 + w * 2];
        g_disk_model[w * 2]     = (hi >= 32 && hi <= 126) ? (char)hi : ' ';
        g_disk_model[w * 2 + 1] = (lo >= 32 && lo <= 126) ? (char)lo : ' ';
    }
    g_disk_model[40] = '\0';
    uint32_t end = 40;
    while (end > 0 && g_disk_model[end - 1] == ' ') end--;
    g_disk_model[end] = '\0';
    g_disk_model_len = end;
    /* Overflow-safe GB conversion: (sectors * 512) / 1e9 == (sectors / 15625) * 8 / 1000 */
    g_disk_gb = (uint32_t)(((total_sectors / 15625ULL) * 8ULL) / 1000ULL);
}

static inline uint64_t virt_to_phys(const void *ptr) {
    return ((uint64_t)(uintptr_t)ptr - g_kern_virt) + g_kern_phys;
}

/* ---- Shared Higher-Half Uncacheable MMIO Page Mapper (PML4[511]->PDPT[511]->PD[slot]) ---- */

static __attribute__((aligned(4096))) uint64_t g_mmio_pd[512];
static __attribute__((aligned(4096))) uint64_t g_mmio_pt[512];
static bool g_mmio_pd_ready = false;

static volatile uint32_t *mmio_map_uc(uint32_t pd_slot, uint64_t *pt, uint64_t vbase, uint64_t phys_addr, uint32_t num_pages) {
    if (pd_slot >= 512u || num_pages == 0 || num_pages > 512u) return NULL;
    if (vbase != (0xFFFFFFFFC0000000ULL + ((uint64_t)pd_slot << 21))) return NULL;
    uint64_t cr4 = 0, cr3 = 0;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    if (cr4 & (1ULL << 12)) return NULL; /* LA57 5-level paging unsupported here */
    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));

    uint64_t *pml4 = (uint64_t *)(uintptr_t)(g_hhdm_offset + (cr3 & 0x000FFFFFFFFFF000ULL));
    if ((pml4[511] & 1ULL) == 0) return NULL;
    uint64_t *pdpt = (uint64_t *)(uintptr_t)(g_hhdm_offset + (pml4[511] & 0x000FFFFFFFFFF000ULL));

    uint64_t pd_phys = virt_to_phys(g_mmio_pd);
    uint64_t pt_phys = virt_to_phys(pt);
    if ((pdpt[511] & 1ULL) != 0 && (pdpt[511] & 0x000FFFFFFFFFF000ULL) != pd_phys) {
        return NULL; /* Slot already in use by bootloader */
    }
    if (!g_mmio_pd_ready) {
        memset(g_mmio_pd, 0, sizeof(g_mmio_pd));
        g_mmio_pd_ready = true;
    }

    uint64_t page_base = phys_addr & ~0xFFFULL;
    memset(pt, 0, 4096);
    for (uint32_t p = 0; p < num_pages; p++) {
        pt[p] = (page_base + (uint64_t)p * 0x1000ULL) | 0x1BULL; /* P | RW | PWT | PCD */
    }
    g_mmio_pd[pd_slot] = pt_phys | 0x03ULL;
    pdpt[511]          = pd_phys | 0x03ULL;

    for (uint32_t p = 0; p < num_pages; p++) {
        uint64_t va = vbase + (uint64_t)p * 0x1000ULL;
        __asm__ volatile ("invlpg (%0)" :: "r"(va) : "memory");
    }
    __asm__ volatile ("mfence" ::: "memory");

    return (volatile uint32_t *)(uintptr_t)(vbase + (phys_addr & 0xFFFULL));
}

/* ---- Native AHCI SATA DMA Driver (PCI Class 01:06:01 BAR5 UC MMIO) ---- */

static __attribute__((aligned(4096))) uint8_t  g_ahci_clb[1024];
static __attribute__((aligned(4096))) uint8_t  g_ahci_fb[256];
static __attribute__((aligned(4096))) uint8_t  g_ahci_ctba[256];
static __attribute__((aligned(4096))) uint8_t  g_ahci_dma[512];
static volatile uint32_t *g_ahci_port = NULL;

#define AHCI_MMIO_VBASE 0xFFFFFFFFC0000000ULL

static volatile uint32_t *ahci_map_mmio_uc(uint64_t phys_addr) {
    return mmio_map_uc(0u, g_mmio_pt, AHCI_MMIO_VBASE, phys_addr, 3u);
}

/* AHCI Port Register DWORD indices (base = ABAR + 0x100 + port * 0x80) */
#define AP_CLB  0x00
#define AP_CLBU 0x01
#define AP_FB   0x02
#define AP_FBU  0x03
#define AP_IS   0x04
#define AP_IE   0x05
#define AP_CMD  0x06
#define AP_TFD  0x08
#define AP_SIG  0x09
#define AP_SSTS 0x0A
#define AP_SERR 0x0C
#define AP_CI   0x0E

#define AP_IS_FATAL 0x78000000u /* TFES (30) | HBFS (29) | HBDS (28) | IFS (27) */

static bool ahci_wait_clear_ms(volatile uint32_t *reg, uint32_t mask, uint32_t timeout_ms) {
    for (uint32_t ms = 0; ms < timeout_ms; ms++) {
        for (uint32_t spin = 0; spin < 2000; spin++) {
            if ((*reg & mask) == 0) return true;
            __asm__ volatile ("pause");
        }
        hal_delay_ms(1);
    }
    return (*reg & mask) == 0;
}

static bool ahci_stop_port(volatile uint32_t *p) {
    p[AP_CMD] &= ~0x01u; /* ST = 0 */
    (void)p[AP_CMD];
    if (!ahci_wait_clear_ms(&p[AP_CMD], (1u << 15), 500u)) return false; /* CR == 0 */
    p[AP_CMD] &= ~0x10u; /* FRE = 0 */
    (void)p[AP_CMD];
    return ahci_wait_clear_ms(&p[AP_CMD], (1u << 14), 500u); /* FR == 0 */
}

static bool ahci_start_port(volatile uint32_t *p) {
    if (!ahci_wait_clear_ms(&p[AP_CMD], (1u << 15), 500u)) return false;
    if ((p[AP_TFD] & 0x88u) != 0) return false; /* Must have BSY==0 && DRQ==0 */
    p[AP_CMD] |= 0x10u; /* FRE = 1 */
    (void)p[AP_CMD];
    p[AP_CMD] |= 0x01u; /* ST = 1 */
    (void)p[AP_CMD];
    return true;
}

static void ahci_recover_port(volatile uint32_t *p) {
    p[AP_CMD] &= ~0x01u; /* ST = 0 */
    (void)p[AP_CMD];
    (void)ahci_wait_clear_ms(&p[AP_CMD], (1u << 15), 500u);
    p[AP_SERR] = 0xFFFFFFFFu;
    p[AP_IS]   = 0xFFFFFFFFu;
    if ((p[AP_TFD] & 0x88u) == 0) {
        p[AP_CMD] |= 0x01u; /* ST = 1 */
        (void)p[AP_CMD];
    }
}

static bool ahci_exec_cmd(uint8_t ata_cmd, uint64_t lba, bool is_write, bool has_data, uint32_t timeout_ms) {
    if (!g_ahci_port) return false;
    volatile uint32_t *p = g_ahci_port;

    /* Wait until port is not busy (BSY | DRQ) and slot 0 is free */
    if (!ahci_wait_clear_ms(&p[AP_TFD], 0x88u, 2000u)) return false;
    if (!ahci_wait_clear_ms(&p[AP_CI], 1u, 2000u)) return false;

    p[AP_IS] = 0xFFFFFFFFu;
    memset(g_ahci_clb, 0, 32);
    memset(g_ahci_ctba, 0, sizeof(g_ahci_ctba));

    /* Command Header slot 0 (32 bytes): CFL=5 dwords, W bit (bit 6), PRDTL = has_data ? 1 : 0 */
    uint16_t flags = 5u | (is_write ? (1u << 6) : 0u);
    uint16_t prdtl = has_data ? 1u : 0u;
    uint64_t ctba_phys = virt_to_phys(g_ahci_ctba);
    g_ahci_clb[0]  = (uint8_t)(flags & 0xFFu);
    g_ahci_clb[1]  = (uint8_t)(flags >> 8);
    g_ahci_clb[2]  = (uint8_t)(prdtl & 0xFFu);
    g_ahci_clb[3]  = (uint8_t)(prdtl >> 8);
    g_ahci_clb[8]  = (uint8_t)(ctba_phys & 0xFFu);
    g_ahci_clb[9]  = (uint8_t)((ctba_phys >> 8) & 0xFFu);
    g_ahci_clb[10] = (uint8_t)((ctba_phys >> 16) & 0xFFu);
    g_ahci_clb[11] = (uint8_t)((ctba_phys >> 24) & 0xFFu);
    g_ahci_clb[12] = (uint8_t)((ctba_phys >> 32) & 0xFFu);
    g_ahci_clb[13] = (uint8_t)((ctba_phys >> 40) & 0xFFu);
    g_ahci_clb[14] = (uint8_t)((ctba_phys >> 48) & 0xFFu);
    g_ahci_clb[15] = (uint8_t)((ctba_phys >> 56) & 0xFFu);

    /* Host-to-Device Register FIS (0x27) at g_ahci_ctba[0..19] */
    g_ahci_ctba[0]  = 0x27u; /* FIS_TYPE_REG_H2D */
    g_ahci_ctba[1]  = 0x80u; /* Command bit = 1 */
    g_ahci_ctba[2]  = ata_cmd;
    g_ahci_ctba[4]  = (uint8_t)(lba & 0xFFu);
    g_ahci_ctba[5]  = (uint8_t)((lba >> 8) & 0xFFu);
    g_ahci_ctba[6]  = (uint8_t)((lba >> 16) & 0xFFu);
    g_ahci_ctba[7]  = (ata_cmd == 0xECu) ? 0x00u : 0x40u; /* LBA mode */
    g_ahci_ctba[8]  = (uint8_t)((lba >> 24) & 0xFFu);
    g_ahci_ctba[9]  = (uint8_t)((lba >> 32) & 0xFFu);
    g_ahci_ctba[10] = (uint8_t)((lba >> 40) & 0xFFu);
    g_ahci_ctba[12] = (ata_cmd == 0x25u || ata_cmd == 0x35u) ? 1u : 0u; /* sector count */

    /* PRDT entry 0 at g_ahci_ctba[0x80..0x8F] */
    if (has_data) {
        uint64_t dma_phys = virt_to_phys(g_ahci_dma);
        uint32_t dbc = 511u; /* 512 bytes - 1 */
        g_ahci_ctba[0x80] = (uint8_t)(dma_phys & 0xFFu);
        g_ahci_ctba[0x81] = (uint8_t)((dma_phys >> 8) & 0xFFu);
        g_ahci_ctba[0x82] = (uint8_t)((dma_phys >> 16) & 0xFFu);
        g_ahci_ctba[0x83] = (uint8_t)((dma_phys >> 24) & 0xFFu);
        g_ahci_ctba[0x84] = (uint8_t)((dma_phys >> 32) & 0xFFu);
        g_ahci_ctba[0x85] = (uint8_t)((dma_phys >> 40) & 0xFFu);
        g_ahci_ctba[0x86] = (uint8_t)((dma_phys >> 48) & 0xFFu);
        g_ahci_ctba[0x87] = (uint8_t)((dma_phys >> 56) & 0xFFu);
        g_ahci_ctba[0x8C] = (uint8_t)(dbc & 0xFFu);
        g_ahci_ctba[0x8D] = (uint8_t)((dbc >> 8) & 0xFFu);
        g_ahci_ctba[0x8E] = (uint8_t)((dbc >> 16) & 0xFFu);
        g_ahci_ctba[0x8F] = (uint8_t)((dbc >> 24) & 0xFFu);
    }

    __asm__ volatile ("mfence" ::: "memory");
    p[AP_CI] = 1u; /* Issue slot 0 */
    (void)p[AP_CI];

    bool done = false, fatal = false;
    for (uint32_t ms = 0; ms < timeout_ms; ms++) {
        for (uint32_t spin = 0; spin < 2000; spin++) {
            if ((p[AP_CI] & 1u) == 0) { done = true; break; }
            if (p[AP_IS] & AP_IS_FATAL) { fatal = true; break; }
            __asm__ volatile ("pause");
        }
        if (done || fatal) break;
        hal_delay_ms(1);
    }
    if (!done || fatal || (p[AP_IS] & AP_IS_FATAL) || (p[AP_TFD] & 0x01u)) {
        ahci_recover_port(p);
        return false;
    }
    __asm__ volatile ("mfence" ::: "memory");
    return true;
}

static bool ahci_read_sector(uint32_t lba, uint8_t *buf) {
    if (!ahci_exec_cmd(0x25u, (uint64_t)lba, false, true, 5000u)) return false;
    memcpy(buf, g_ahci_dma, 512);
    return true;
}

static bool ahci_write_sector(uint32_t lba, const uint8_t *buf) {
    memcpy(g_ahci_dma, buf, 512);
    return ahci_exec_cmd(0x35u, (uint64_t)lba, true, true, 5000u);
}

static bool ahci_flush(void) {
    return ahci_exec_cmd(0xEAu, 0, false, false, 15000u);
}

static bool mbr_lba_gap_safe(const uint8_t *mbr) {
    if (mbr[510] == 0x55 && mbr[511] == 0xAA) {
        for (int p = 0; p < 4; p++) {
            uint32_t off = 446u + (uint32_t)p * 16u;
            uint32_t pstart = (uint32_t)mbr[off + 8] | ((uint32_t)mbr[off + 9] << 8) |
                              ((uint32_t)mbr[off + 10] << 16) | ((uint32_t)mbr[off + 11] << 24);
            uint32_t plen   = (uint32_t)mbr[off + 12] | ((uint32_t)mbr[off + 13] << 8) |
                              ((uint32_t)mbr[off + 14] << 16) | ((uint32_t)mbr[off + 15] << 24);
            if (plen > 0 && pstart < BLOODFS_LBA_END && ((uint64_t)pstart + (uint64_t)plen) > (uint64_t)BLOODFS_LBA_START) {
                return false;
            }
        }
        return true;
    }
    /* Non-MBR disk: only allow if sector 0 is completely zeroed (fresh blank disk) */
    for (int i = 0; i < 512; i++) {
        if (mbr[i] != 0) return false;
    }
    return true;
}

static bool ahci_init(void) {
    if (g_hhdm_offset == 0 || g_kern_virt == 0) return false;
    for (uint32_t i = 0; i < g_pci_count; i++) {
        if (g_pci_devs[i].class_code != 0x01 || g_pci_devs[i].subclass != 0x06) continue;
        uint8_t bus = g_pci_devs[i].bus, slot = g_pci_devs[i].slot, func = g_pci_devs[i].func;
        uint32_t class_reg = pci_read32(bus, slot, func, 0x08);
        if (((class_reg >> 8) & 0xFFu) != 0x01u) continue; /* Must be AHCI 1.0 prog_if */
        uint32_t bar5 = pci_read32(bus, slot, func, 0x24);
        if ((bar5 & 0x07u) != 0) continue; /* Must be 32-bit MMIO BAR */
        uint32_t abar_phys = bar5 & 0xFFFFFFF0u;
        if (abar_phys == 0) continue;

        /* Enable PCI Memory Space + Bus Master */
        uint32_t pcmd = pci_read32(bus, slot, func, 0x04);
        pci_write32(bus, slot, func, 0x04, pcmd | 0x06u);

        volatile uint32_t *hba = ahci_map_mmio_uc((uint64_t)abar_phys);
        if (!hba) continue;

        /* Enable AHCI mode (GHC.AE=1), disable HBA IRQ (GHC.IE=0) */
        hba[1] = (hba[1] & ~(1u << 1)) | (1u << 31);
        (void)hba[1];
        if ((hba[1] & (1u << 31)) == 0) continue;
        hba[2] = 0xFFFFFFFFu; /* Clear HBA.IS */

        /* AHCI 1.3.1 §10.6.3 BIOS/OS Handoff (BOHC) */
        uint32_t vs = hba[4];
        if (vs >= 0x00010200u && (hba[9] & 1u) != 0 && (hba[10] & 1u) != 0) {
            hba[10] |= (1u << 1); /* BOHC.OOS = 1 */
            (void)hba[10];
            if (!ahci_wait_clear_ms(&hba[10], 1u, 25u) && (hba[10] & (1u << 4))) {
                (void)ahci_wait_clear_ms(&hba[10], 1u, 2000u);
            }
        }

        uint32_t cap = hba[0];
        uint32_t pi  = hba[3]; /* Ports Implemented */

        for (uint32_t port = 0; port < 32; port++) {
            if ((pi & (1u << port)) == 0) continue;
            volatile uint32_t *p = (volatile uint32_t *)((uintptr_t)hba + 0x100u + port * 0x80u);
            uint32_t ssts = p[AP_SSTS];
            if ((ssts & 0x0Fu) != 3u || ((ssts >> 8) & 0x0Fu) != 1u) continue;
            if (p[AP_SIG] != 0x00000101u) continue; /* SATA disk only (skip ATAPI/CD-ROM) */

            uint64_t clb_phys  = virt_to_phys(g_ahci_clb);
            uint64_t fb_phys   = virt_to_phys(g_ahci_fb);
            uint64_t ctba_phys = virt_to_phys(g_ahci_ctba);
            uint64_t dma_phys  = virt_to_phys(g_ahci_dma);
            if ((cap & (1u << 31)) == 0 &&
                ((clb_phys >> 32) || (fb_phys >> 32) || (ctba_phys >> 32) || (dma_phys >> 32))) {
                continue; /* HBA does not support 64-bit DMA addresses */
            }

            if (!ahci_stop_port(p)) continue;
            memset(g_ahci_clb, 0, sizeof(g_ahci_clb));
            memset(g_ahci_fb, 0, sizeof(g_ahci_fb));
            p[AP_CLB]  = (uint32_t)(clb_phys & 0xFFFFFFFFu);
            p[AP_CLBU] = (uint32_t)(clb_phys >> 32);
            p[AP_FB]   = (uint32_t)(fb_phys & 0xFFFFFFFFu);
            p[AP_FBU]  = (uint32_t)(fb_phys >> 32);
            p[AP_IE]   = 0; /* polled mode, no AHCI IRQ */
            p[AP_SERR] = 0xFFFFFFFFu;
            p[AP_IS]   = 0xFFFFFFFFu;
            if (!ahci_start_port(p)) { ahci_stop_port(p); continue; }

            g_ahci_port = p;
            /* Verify IDENTIFY + LBA48 + 512B logical sectors + capacity >= 1092 + safe MBR gap */
            if (!ahci_exec_cmd(0xECu, 0, false, true, 5000u)) {
                ahci_stop_port(p); g_ahci_port = NULL; continue;
            }
            uint16_t w83  = (uint16_t)g_ahci_dma[166] | ((uint16_t)g_ahci_dma[167] << 8);
            uint16_t w106 = (uint16_t)g_ahci_dma[212] | ((uint16_t)g_ahci_dma[213] << 8);
            if ((w83 & (1u << 10)) == 0) { /* Must support LBA48 for 0x25/0x35/0xEA */
                ahci_stop_port(p); g_ahci_port = NULL; continue;
            }
            if ((w106 & 0xC000u) == 0x4000u && (w106 & (1u << 12)) != 0) { /* Reject >512B logical sectors (4Kn) */
                ahci_stop_port(p); g_ahci_port = NULL; continue;
            }
            uint32_t lba28 = (uint32_t)g_ahci_dma[120] | ((uint32_t)g_ahci_dma[121] << 8) |
                             ((uint32_t)g_ahci_dma[122] << 16) | ((uint32_t)g_ahci_dma[123] << 24);
            uint64_t lba48 = (uint64_t)g_ahci_dma[200] | ((uint64_t)g_ahci_dma[201] << 8) |
                             ((uint64_t)g_ahci_dma[202] << 16) | ((uint64_t)g_ahci_dma[203] << 24) |
                             ((uint64_t)g_ahci_dma[204] << 32) | ((uint64_t)g_ahci_dma[205] << 40);
            if (lba28 < BLOODFS_LBA_END && lba48 < BLOODFS_LBA_END) {
                ahci_stop_port(p); g_ahci_port = NULL; continue;
            }
            uint64_t total_sec = (lba48 > (uint64_t)lba28) ? lba48 : (uint64_t)lba28;
            uint8_t id_copy[512];
            memcpy(id_copy, g_ahci_dma, 512);
            uint8_t mbr[512];
            if (!ahci_read_sector(0, mbr) || !mbr_lba_gap_safe(mbr)) {
                ahci_stop_port(p); g_ahci_port = NULL; continue;
            }

            parse_ata_identify_info(id_copy, total_sec);
            g_disk_mode = 2; /* Native AHCI SATA online! */
            return true;
        }
    }
    return false;
}

/* ---- Legacy ATA PIO Fallback ---- */

static void ata_delay_400ns(void) {
    for (int i = 0; i < 4; i++) (void)inb(ATA_CTRL);
}

static bool ata_wait_not_busy(uint32_t limit) {
    for (uint32_t i = 0; i < limit; i++) {
        uint8_t st = inb(ATA_BASE + 7);
        if (st == 0xFFu || st == 0x00u) return false;
        if ((st & 0x80u) == 0) return true;
        __asm__ volatile ("pause");
    }
    return false;
}

static bool ata_wait_drq(void) {
    for (uint32_t i = 0; i < 200000; i++) {
        uint8_t st = inb(ATA_BASE + 7);
        if (st == 0xFFu || st == 0x00u) return false;
        if (st & 0x80u) { __asm__ volatile ("pause"); continue; }
        if (st & 0x21u) return false;
        if (st & 0x08u) return true;
        __asm__ volatile ("pause");
    }
    return false;
}

static bool ata_read_sector_raw(uint32_t lba, uint8_t *buf) {
    if (!ata_wait_not_busy(200000)) return false;
    outb(ATA_BASE + 6, (uint8_t)(0xE0u | ((lba >> 24) & 0x0Fu)));
    ata_delay_400ns();
    outb(ATA_BASE + 2, 1);
    outb(ATA_BASE + 3, (uint8_t)(lba & 0xFFu));
    outb(ATA_BASE + 4, (uint8_t)((lba >> 8) & 0xFFu));
    outb(ATA_BASE + 5, (uint8_t)((lba >> 16) & 0xFFu));
    outb(ATA_BASE + 7, 0x20);
    ata_delay_400ns();
    if (!ata_wait_drq()) return false;
    for (int i = 0; i < 256; i++) {
        uint16_t w = inw(ATA_BASE);
        buf[i * 2]     = (uint8_t)(w & 0xFFu);
        buf[i * 2 + 1] = (uint8_t)(w >> 8);
    }
    return true;
}

static bool ata_write_sector_raw(uint32_t lba, const uint8_t *buf) {
    if (!ata_wait_not_busy(200000)) return false;
    outb(ATA_BASE + 6, (uint8_t)(0xE0u | ((lba >> 24) & 0x0Fu)));
    ata_delay_400ns();
    outb(ATA_BASE + 2, 1);
    outb(ATA_BASE + 3, (uint8_t)(lba & 0xFFu));
    outb(ATA_BASE + 4, (uint8_t)((lba >> 8) & 0xFFu));
    outb(ATA_BASE + 5, (uint8_t)((lba >> 16) & 0xFFu));
    outb(ATA_BASE + 7, 0x30);
    ata_delay_400ns();
    if (!ata_wait_drq()) return false;
    for (int i = 0; i < 256; i++) {
        uint16_t w = (uint16_t)buf[i * 2] | ((uint16_t)buf[i * 2 + 1] << 8);
        outw(ATA_BASE, w);
    }
    return ata_wait_not_busy(200000) && ((inb(ATA_BASE + 7) & 0x21u) == 0);
}

static bool ata_flush(void) {
    if (!ata_wait_not_busy(200000)) return false;
    outb(ATA_BASE + 6, 0xE0);
    ata_delay_400ns();
    outb(ATA_BASE + 7, 0xE7);
    ata_delay_400ns();
    return ata_wait_not_busy(1000000) && ((inb(ATA_BASE + 7) & 0x21u) == 0);
}

static void ata_init(void) {
    outb(ATA_CTRL, 0x02);
    outb(ATA_BASE + 6, 0xA0);
    ata_delay_400ns();
    uint8_t st = inb(ATA_BASE + 7);
    if (st == 0xFFu || st == 0x00u) return;
    outb(ATA_BASE + 2, 0); outb(ATA_BASE + 3, 0); outb(ATA_BASE + 4, 0); outb(ATA_BASE + 5, 0);
    outb(ATA_BASE + 7, 0xEC);
    ata_delay_400ns();
    if (!ata_wait_not_busy(200000)) return;
    if (inb(ATA_BASE + 4) != 0 || inb(ATA_BASE + 5) != 0) return;
    if (!ata_wait_drq()) return;
    uint16_t id[256];
    for (int i = 0; i < 256; i++) id[i] = inw(ATA_BASE);
    if ((id[49] & (1u << 9)) == 0) return;
    uint32_t lba28 = (uint32_t)id[60] | ((uint32_t)id[61] << 16);
    if (lba28 < BLOODFS_LBA_END) return;
    uint8_t mbr[512];
    if (!ata_read_sector_raw(0, mbr) || !mbr_lba_gap_safe(mbr)) return;
    uint8_t id_bytes[512];
    for (int i = 0; i < 256; i++) {
        id_bytes[i * 2]     = (uint8_t)(id[i] & 0xFFu);
        id_bytes[i * 2 + 1] = (uint8_t)(id[i] >> 8);
    }
    parse_ata_identify_info(id_bytes, (uint64_t)lba28);
    g_disk_mode = 1;
}

static void disk_init(void) {
    g_disk_mode = 0;
    if (!ahci_init()) {
        ata_init();
    }
}

static bool disk_read_sector(uint32_t lba, uint8_t *buf) {
    if (g_disk_mode == 2) return ahci_read_sector(lba, buf);
    if (g_disk_mode == 1) return ata_read_sector_raw(lba, buf);
    return false;
}

static bool disk_write_sector(uint32_t lba, const uint8_t *buf) {
    if (g_disk_mode == 2) return ahci_write_sector(lba, buf);
    if (g_disk_mode == 1) return ata_write_sector_raw(lba, buf);
    return false;
}

static bool disk_flush(void) {
    if (g_disk_mode == 2) return ahci_flush();
    if (g_disk_mode == 1) return ata_flush();
    return false;
}

static uint32_t bloodfs_checksum_v6(const uint8_t *meta, const uint8_t *data, uint8_t theme_id, uint8_t keymap) {
    uint32_t h = 2166136261u;
    h ^= theme_id; h *= 16777619u;
    h ^= keymap;   h *= 16777619u;
    for (uint32_t i = 0; i < 1024; i++) { h ^= meta[i]; h *= 16777619u; }
    for (uint32_t i = 0; i < 32768; i++) { h ^= data[i]; h *= 16777619u; }
    return h;
}

static uint32_t bloodfs_checksum_v7(const uint8_t *meta, const uint8_t *data, uint8_t theme_id, uint8_t keymap, uint8_t tz_enc) {
    uint32_t h = 2166136261u;
    h ^= theme_id; h *= 16777619u;
    h ^= keymap;   h *= 16777619u;
    h ^= tz_enc;   h *= 16777619u;
    for (uint32_t i = 0; i < 1024; i++) { h ^= meta[i]; h *= 16777619u; }
    for (uint32_t i = 0; i < 32768; i++) { h ^= data[i]; h *= 16777619u; }
    return h;
}

static uint32_t bloodfs_checksum_v8(const uint8_t *meta, const uint8_t *data, uint8_t theme_id, uint8_t keymap, uint8_t tz_enc, uint8_t bright) {
    uint32_t h = 2166136261u;
    h ^= theme_id; h *= 16777619u;
    h ^= keymap;   h *= 16777619u;
    h ^= tz_enc;   h *= 16777619u;
    h ^= bright;   h *= 16777619u;
    for (uint32_t i = 0; i < 2048; i++) { h ^= meta[i]; h *= 16777619u; }
    for (uint32_t i = 0; i < 131072; i++) { h ^= data[i]; h *= 16777619u; }
    return h;
}

static inline void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu); p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu); p[3] = (uint8_t)((v >> 24) & 0xFFu);
}
static inline uint32_t get_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t hal_disk_present(void) { return g_disk_mode; } /* 0=RAM, 1=ATA, 2=AHCI */
uint32_t hal_disk_peek_sector(uint32_t lba, uint32_t dst_off) {
    if (g_disk_mode == 0 || dst_off > sizeof(g_scratch_mem) - 512u) return 0;
    return disk_read_sector(lba, &g_scratch_mem[dst_off]) ? 1u : 0u;
}
uint32_t hal_net_is_wifi(void) { return 0; }
uint32_t hal_save_screenshot(void) { return 0; }
uint32_t hal_wifi_scan(void) { return 0; }
uint32_t hal_wifi_ssid_count(void) { return 0; }
uint32_t hal_wifi_ssid_len(uint32_t idx) { (void)idx; return 0; }
uint32_t hal_wifi_ssid_byte(uint32_t idx, uint32_t off) { (void)idx; (void)off; return 0; }
uint32_t hal_wifi_rssi(uint32_t idx) { (void)idx; return 0; }
uint32_t hal_wifi_connect(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { (void)a; (void)b; (void)c; (void)d; return 0; }
uint32_t hal_battery_pct(void) { return 255u; }
uint32_t hal_battery_charging(void) { return 0; }
uint32_t hal_disk_model_len(void) { return g_disk_model_len; }
uint32_t hal_disk_model_byte(uint32_t idx) { return (idx < g_disk_model_len) ? (uint32_t)(uint8_t)g_disk_model[idx] : 0; }
uint32_t hal_disk_gb(void) { return g_disk_gb; }
uint32_t hal_disk_saved_theme(void)  { return g_saved_theme; }
uint32_t hal_disk_saved_keymap(void) { return g_saved_keymap; }
uint32_t hal_get_tz(void) { return g_tz_enc; }
void     hal_set_tz(uint32_t enc) { if (enc <= 26u) g_tz_enc = enc; }

uint32_t hal_disk_save(uint32_t theme_id) {
    if (g_disk_mode == 0) return 0;
    /* BloodFS v2: 4 sectors meta (2 KB) + 256 sectors data (128 KB) */
    for (uint32_t s = 0; s < 4; s++) {
        if (!disk_write_sector(BLOODFS_LBA_START + 1u + s, &g_scratch_mem[1024 + s * 512])) return 0;
    }
    for (uint32_t s = 0; s < 256; s++) {
        if (!disk_write_sector(BLOODFS_LBA_START + 5u + s, &g_scratch_mem[4096 + s * 512])) return 0;
    }
    uint8_t hdr[512];
    memset(hdr, 0, sizeof(hdr));
    uint8_t tid = (uint8_t)(theme_id & 3u);
    uint8_t km  = (uint8_t)(g_keymap ? 1u : 0u);
    uint8_t tz  = (uint8_t)(g_tz_enc <= 26u ? g_tz_enc : 13u);
    uint8_t br  = (uint8_t)(g_brightness >= 20u && g_brightness <= 100u ? g_brightness : 100u);
    put_le32(hdr, BLOODFS_MAGIC_V8);
    put_le32(hdr + 4, bloodfs_checksum_v8(&g_scratch_mem[1024], &g_scratch_mem[4096], tid, km, tz, br));
    hdr[8]  = tid;
    hdr[9]  = km;
    hdr[10] = tz;
    hdr[11] = br;
    if (!disk_write_sector(BLOODFS_LBA_START, hdr)) return 0;
    return disk_flush() ? 1u : 0u;
}

static uint8_t g_stage_meta[2048];
static uint8_t g_stage_data[131072];

uint32_t hal_disk_load(void) {
    if (g_disk_mode == 0) return 0;
    uint8_t hdr[512];
    if (!disk_read_sector(BLOODFS_LBA_START, hdr)) return 0;
    uint32_t magic = get_le32(hdr);
    uint32_t saved_csum = get_le32(hdr + 4);
    uint8_t tid = hdr[8] & 3u;
    uint8_t km  = hdr[9] ? 1u : 0u;

    if (magic == BLOODFS_MAGIC_V8) {
        if (hdr[10] > 26u) return 0;
        uint8_t tz = hdr[10];
        uint8_t br = (hdr[11] >= 20u && hdr[11] <= 100u) ? hdr[11] : 100u;
        for (uint32_t s = 0; s < 4; s++) {
            if (!disk_read_sector(BLOODFS_LBA_START + 1u + s, &g_stage_meta[s * 512])) return 0;
        }
        for (uint32_t s = 0; s < 256; s++) {
            if (!disk_read_sector(BLOODFS_LBA_START + 5u + s, &g_stage_data[s * 512])) return 0;
        }
        if (bloodfs_checksum_v8(g_stage_meta, g_stage_data, tid, km, tz, br) != saved_csum) return 0;
        memcpy(&g_scratch_mem[1024], g_stage_meta, 2048);
        memcpy(&g_scratch_mem[4096], g_stage_data, 131072);
        g_saved_theme  = tid;
        g_saved_keymap = km;
        g_keymap       = km;
        g_tz_enc       = tz;
        g_brightness   = br;
        return 1;
    }

    /* Seamless migration from v0.7.0 (BLD6) or v0.8.0 (BLD7): 16 x 2 KB -> 32 x 4 KB */
    if (magic == BLOODFS_MAGIC_V7 || magic == BLOODFS_MAGIC_V6) {
        if (magic == BLOODFS_MAGIC_V7 && hdr[10] > 26u) return 0;
        uint8_t tz = (magic == BLOODFS_MAGIC_V7) ? hdr[10] : 13u;
        for (uint32_t s = 0; s < 2; s++) {
            if (!disk_read_sector(BLOODFS_LBA_START + 1u + s, &g_stage_meta[s * 512])) return 0;
        }
        for (uint32_t s = 0; s < 64; s++) {
            if (!disk_read_sector(BLOODFS_LBA_START + 3u + s, &g_stage_data[s * 512])) return 0;
        }
        uint32_t calc_csum = (magic == BLOODFS_MAGIC_V7)
            ? bloodfs_checksum_v7(g_stage_meta, g_stage_data, tid, km, tz)
            : bloodfs_checksum_v6(g_stage_meta, g_stage_data, tid, km);
        if (calc_csum != saved_csum) return 0;
        memset(&g_scratch_mem[1024], 0, 2048);
        memcpy(&g_scratch_mem[1024], g_stage_meta, 1024);
        memset(&g_scratch_mem[4096], 0, 131072);
        for (uint32_t id = 0; id < 16; id++) {
            memcpy(&g_scratch_mem[4096 + id * 4096], &g_stage_data[id * 2048], 2048);
        }
        g_saved_theme  = tid;
        g_saved_keymap = km;
        g_keymap       = km;
        g_tz_enc       = tz;
        return 1;
    }
    return 0;
}

#include "net.h"

/* ---- Real 64-bit x86_64 IDT (48 vectors: 32 Exceptions + 16 PIC IRQs) ---- */

struct IdtEntry {
    uint16_t off_lo, sel;
    uint8_t  ist, attr;
    uint16_t off_mid;
    uint32_t off_hi, zero;
} __attribute__((packed));

struct IdtPtr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

static struct IdtEntry g_idt[48];

static void draw_hex64(uint32_t x, uint32_t y, uint64_t val, uint32_t fg, uint32_t bg) {
    static const char hex[] = "0123456789ABCDEF";
    hal_draw_char(x, y, '0', fg, bg, 1); hal_draw_char(x + 8, y, 'x', fg, bg, 1);
    for (int i = 0; i < 16; i++) hal_draw_char(x + 16 + (uint32_t)i * 8, y, (uint32_t)hex[(val >> (60 - i * 4)) & 0xFu], fg, bg, 1);
}
static void draw_str_raw(uint32_t x, uint32_t y, const char *s, uint32_t fg, uint32_t bg, uint32_t scale) {
    for (uint32_t i = 0; s[i]; i++) hal_draw_char(x + i * 8 * scale, y, (uint32_t)s[i], fg, bg, scale);
}

static void blood_exception_screen(const char *name, uint64_t rip, uint64_t rsp, uint64_t cr2) {
    __asm__ volatile ("cli");
    serial_puts("\n[BLOODOS CPU EXCEPTION] "); serial_puts(name); serial_puts("\n");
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

__attribute__((interrupt)) static void isr_de(void *frame) { uint64_t *f = (uint64_t *)frame; blood_exception_screen("#DE Divide Error", f[0], f[3], 0); }
__attribute__((interrupt)) static void isr_ud(void *frame) { uint64_t *f = (uint64_t *)frame; blood_exception_screen("#UD Invalid Opcode", f[0], f[3], 0); }
__attribute__((interrupt)) static void isr_df(void *frame, uint64_t err) { (void)err; uint64_t *f = (uint64_t *)frame; blood_exception_screen("#DF Double Fault", f[0], f[3], 0); }
__attribute__((interrupt)) static void isr_gp(void *frame, uint64_t err) { (void)err; uint64_t *f = (uint64_t *)frame; blood_exception_screen("#GP General Protection", f[0], f[3], 0); }
__attribute__((interrupt)) static void isr_pf(void *frame, uint64_t err) {
    (void)err; uint64_t *f = (uint64_t *)frame; uint64_t cr2 = 0;
    __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
    blood_exception_screen("#PF Page Fault", f[0], f[3], cr2);
}
__attribute__((interrupt)) static void isr_generic_err(void *frame, uint64_t err) { (void)err; uint64_t *f = (uint64_t *)frame; blood_exception_screen("CPU Exception (err)", f[0], f[3], 0); }
__attribute__((interrupt)) static void isr_generic(void *frame) { uint64_t *f = (uint64_t *)frame; blood_exception_screen("Hardware Exception", f[0], f[3], 0); }

/* Hardware IRQ Handlers (Vectors 32..47) */
__attribute__((interrupt)) static void isr_irq0(void *frame) {
    (void)frame;
    g_ticks_ms++;
    outb(0x20, 0x20);
}

__attribute__((interrupt)) static void isr_irq1(void *frame) {
    (void)frame;
    uint8_t st = inb(0x64);
    if ((st & 0x01) && !(st & 0x20)) {
        uint8_t sc = inb(0x60);
        uint32_t next = (g_kbd_head + 1u) & (KBD_RING_SIZE - 1u);
        if (next != g_kbd_tail) {
            g_kbd_ring[g_kbd_head] = sc;
            g_kbd_head = next;
        }
    }
    outb(0x20, 0x20);
}

__attribute__((interrupt)) static void isr_irq12(void *frame) {
    (void)frame;
    uint8_t st = inb(0x64);
    if ((st & 0x21) == 0x21) {
        uint8_t b = inb(0x60);
        if (g_mouse_cycle == 0 && (b & 0x08) == 0) {
            /* out of sync */
        } else {
            g_mouse_pkt[g_mouse_cycle++] = b;
            if (g_mouse_cycle == 3) {
                g_mouse_cycle = 0;
                uint8_t flags = g_mouse_pkt[0];
                if ((flags & 0xC0) == 0) {
                    int32_t dx = (int32_t)g_mouse_pkt[1] - ((flags & 0x10) ? 256 : 0);
                    int32_t dy = (int32_t)g_mouse_pkt[2] - ((flags & 0x20) ? 256 : 0);
                    int32_t nx = g_mouse_x + dx;
                    int32_t ny = g_mouse_y - dy;
                    if (g_fb) {
                        if (nx < 0) nx = 0;
                        if (ny < 0) ny = 0;
                        if (nx >= (int32_t)g_fb_w - 2) nx = (int32_t)g_fb_w - 2;
                        if (ny >= (int32_t)g_fb_h - 2) ny = (int32_t)g_fb_h - 2;
                    }
                    g_mouse_x = nx; g_mouse_y = ny;
                    g_mouse_moved = true;
                }
                uint32_t new_btns = (uint32_t)(flags & 0x07);
                if ((new_btns & 1u) != 0 && (g_mouse_buttons & 1u) == 0) {
                    g_mouse_clicked_latch = true;
                    g_click_x = g_mouse_x;
                    g_click_y = g_mouse_y;
                }
                if ((new_btns & 2u) != 0 && (g_mouse_buttons & 2u) == 0) {
                    g_mouse_rclicked_latch = true;
                    g_click_x = g_mouse_x;
                    g_click_y = g_mouse_y;
                }
                g_mouse_buttons = new_btns;
            }
        }
    }
    outb(0xA0, 0x20);
    outb(0x20, 0x20);
}

__attribute__((interrupt)) static void isr_irq7(void *frame) {
    (void)frame;
    outb(0x20, 0x0B);
    if (inb(0x20) & 0x80) outb(0x20, 0x20);
}
__attribute__((interrupt)) static void isr_irq15(void *frame) {
    (void)frame;
    outb(0xA0, 0x0B);
    if (inb(0xA0) & 0x80) outb(0xA0, 0x20);
    outb(0x20, 0x20);
}
__attribute__((interrupt)) static void isr_irq_master(void *frame) { (void)frame; outb(0x20, 0x20); }
__attribute__((interrupt)) static void isr_irq_slave(void *frame)  { (void)frame; outb(0xA0, 0x20); outb(0x20, 0x20); }

static void idt_set_gate(int vec, uint64_t handler, uint16_t cs) {
    g_idt[vec].off_lo  = (uint16_t)(handler & 0xFFFFu);
    g_idt[vec].sel     = cs;
    g_idt[vec].ist     = 0;
    g_idt[vec].attr    = 0x8Eu;
    g_idt[vec].off_mid = (uint16_t)((handler >> 16) & 0xFFFFu);
    g_idt[vec].off_hi  = (uint32_t)((handler >> 32) & 0xFFFFFFFFu);
    g_idt[vec].zero    = 0;
}

static void pic_and_pit_init(void) {
    /* Remap 8259 PIC: Master -> 0x20..0x27, Slave -> 0x28..0x2F */
    outb(0x20, 0x11); io_wait();
    outb(0xA0, 0x11); io_wait();
    outb(0x21, 0x20); io_wait();
    outb(0xA1, 0x28); io_wait();
    outb(0x21, 0x04); io_wait();
    outb(0xA1, 0x02); io_wait();
    outb(0x21, 0x01); io_wait();
    outb(0xA1, 0x01); io_wait();

    /* Unmask IRQ0 (PIT), IRQ1 (KBD), IRQ2 (Cascade), IRQ12 (PS/2 Mouse) */
    outb(0x21, 0xF8);
    outb(0xA1, 0xEF);

    /* Program PIT Channel 0 to 1000 Hz (1193182 / 1000 = 1193) */
    outb(0x43, 0x36);
    outb(0x40, (uint8_t)(1193 & 0xFF));
    outb(0x40, (uint8_t)((1193 >> 8) & 0xFF));
}

static void idt_init(void) {
    uint16_t cs = 0;
    __asm__ volatile ("mov %%cs, %0" : "=r"(cs));
    for (int i = 0; i < 32; i++) idt_set_gate(i, (uint64_t)isr_generic, cs);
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

    for (int i = 32; i < 40; i++) idt_set_gate(i, (uint64_t)isr_irq_master, cs);
    for (int i = 40; i < 48; i++) idt_set_gate(i, (uint64_t)isr_irq_slave, cs);
    idt_set_gate(32, (uint64_t)isr_irq0, cs);
    idt_set_gate(33, (uint64_t)isr_irq1, cs);
    idt_set_gate(39, (uint64_t)isr_irq7, cs);
    idt_set_gate(44, (uint64_t)isr_irq12, cs);
    idt_set_gate(47, (uint64_t)isr_irq15, cs);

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
    __asm__ volatile ("cli");
    serial_puts("\n[BLOOD KERNEL PANIC] "); serial_puts(reason); serial_puts("\n");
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

uint32_t hal_cpu_load_pct(void) {
    /* Bare-metal event-driven kernel spends >95% of time in hlt */
    return g_irq0_alive ? 2u : 15u;
}
uint32_t hal_launch_browser(uint32_t url_off, uint32_t url_len) {
    (void)url_off; (void)url_len;
    return 0u;
}
uint32_t hal_web_embed_start(uint32_t w, uint32_t h, uint32_t url_off, uint32_t url_len) {
    (void)w; (void)h; (void)url_off; (void)url_len;
    return 0u;
}
uint32_t hal_web_embed_active(void) { return 0u; }
void hal_web_embed_blit(uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh) {
    (void)dx; (void)dy; (void)dw; (void)dh;
}
void hal_web_embed_mouse(uint32_t type, uint32_t x, uint32_t y, uint32_t btn) {
    (void)type; (void)x; (void)y; (void)btn;
}
void hal_web_embed_key(uint32_t key) { (void)key; }

void _start(void) {
    serial_init();
    serial_puts("[BloodOS] Limine handoff OK\n");
    if (!LIMINE_BASE_REVISION_SUPPORTED) hal_halt();
    if (!framebuffer_request.response || framebuffer_request.response->framebuffer_count < 1) hal_halt();

    g_fb = framebuffer_request.response->framebuffers[0];
    if (g_fb->bpp != 32) hal_halt();
    g_fb_w = (uint32_t)g_fb->width;
    g_fb_h = (uint32_t)g_fb->height;
    g_fb_stride = (uint32_t)(g_fb->pitch / 4);
    g_r_shift = g_fb->red_mask_shift;
    g_g_shift = g_fb->green_mask_shift;
    g_b_shift = g_fb->blue_mask_shift;
    g_native_rgb = (g_r_shift == 16 && g_g_shift == 8 && g_b_shift == 0);
    g_use_bb = ((uint64_t)g_fb_w * (uint64_t)g_fb_h <= MAX_BB_PIXELS);

    if (hhdm_request.response) g_hhdm_offset = hhdm_request.response->offset;
    if (kaddr_request.response) {
        g_kern_virt = kaddr_request.response->virtual_base;
        g_kern_phys = kaddr_request.response->physical_base;
    }

    idt_init();
    memmap_init();
    pci_scan_init();
    cpu_brand_init();
    disk_init(); /* Probes Native AHCI SATA first, then legacy ATA PIO */
    net_init();  /* Probes Atheros AR8152/AR8132 Fast Ethernet (1969:2062) */
    pic_and_pit_init(); /* PIC/PIT must be initialized BEFORE ps2_init enables IRQ1/IRQ12 */
    ps2_init();

    uint64_t fs_base = (uint64_t)(kernel_tls_area + sizeof(kernel_tls_area) - 64);
    *(uint64_t *)fs_base = fs_base;
    wrmsr(0xC0000100, fs_base);

    /* Enable hardware interrupts and probe IRQ0 liveness */
    uint64_t t0 = g_ticks_ms;
    __asm__ volatile ("sti");
    delay_ms_pit2(5);
    g_irq0_alive = (g_ticks_ms != t0);

    serial_puts("[BloodOS] v2.0.0 Bare-Metal Blood OS HAL ready -> blood_kmain\n");
    (void)blood_kmain();
    hal_halt();
}
