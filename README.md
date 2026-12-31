# BloodOS

**BloodOS** is a bare-metal x86_64 operating system and tiling desktop environment written in the **[Blood](https://github.com/anomalyco/blood)** programming language (`v0.0.28`), booted via **Limine v9** with **zero heap allocation** (`0 B` heap, zero `libc`) and running on real AMD hardware.

![BloodOS v1.2.1 running on real AMD A6-3400M hardware (1366x768 32bpp)](screenshots/bloodos-desktop.png)

## Highlights (v1.2.1)

- **100% Blood Kernel & Desktop (`kernel/lib.blood`)**: Compiled via `blood build --emit ir` -> freestanding baseline `x86-64` (zero SSE/AVX/MMX/x87/red-zone instructions) using explicit `extern service Hal` effect boundaries.
- **Two Editions from One Blood Codebase**:
  1. **Pure Bare-Metal (`build/bloodos.elf` / `build/bloodos.iso`)**: Boots directly on raw x86_64 hardware (UEFI + BIOS via Limine v9) with a custom 48-entry IDT, 8259 PIC (1000 Hz PIT `IRQ0` + atomic `sti; hlt` idle), interrupt-driven PS/2 Keyboard (`DE` QWERTZ w/ `AltGr` & `US` QWERTY) + PS/2 Touchpad (`IRQ12`), Limine E820 Memory Map, PCI Bus Scanner, AMD Family 12h Northbridge CPU thermal sensor (`00:18.3` reg `0xA4`), **Native AHCI SATA DMA driver** (PCI `BAR5` uncacheable MMIO + `BOHC` handoff + ATA PIO fallback), and a bare-metal **Atheros AR8152 Fast Ethernet** driver + zero-heap ARP/IPv4/UDP/DHCP/DNS/TCP/HTTP/1.0 stack.
  2. **Wi-Fi Edition (`build/bloodos-wifi`)**: Links the exact same `kernel/lib.blood` IR against a minimal Linux framebuffer (`/dev/fb0`) + `evdev` + hardware `radeon_bl0` backlight + Wi-Fi/HTTPS HAL (`hal/hal_linux.c`).
- **5 Productivity Workspaces (`F1`–`F5`) + Command Palette (`F8`)**:
  - **`1 DEV`**: 64-line scrolling Terminal (`PageUp`/`PageDown`, `Tab` autocomplete, 8-slot `Up`/`Down` history, **BloodScript** `run <script>`, `diskdump <lba>`, `grep`, `wc`, `head`, `tail`, `stat`, `hexdump`, `find`, `cp`, `mv`) + Live System Monitor (CPU sparkline, live CPU °C, BloodFS usage).
  - **`2 FILE`**: **BloodFS v2** (32 files × 4 KB = 128 KB persisted across reboots with FNV-1a integrity verification) + Syntax-Highlighted Cursor Text Editor (`.blood`, `.html`, `.md`, click-to-place cursor, arrow navigation, global `Ctrl+C`/`Ctrl+V` clipboard, `Ctrl+S` save).
  - **`3 HW`**: PCI Hardware Inspector (Vendor:Device database + SATA `IDENTIFY` drive model & GB) + Limine E820 Physical Memory Map.
  - **`4 TOOL`**: Overflow-safe 64-bit Calculator + CMOS RTC Clock, persisted UTC Timezone offset, Hardware Brightness Slider (`20%–100%`), Stopwatch, and Monthly Calendar.
  - **`5 WEB`**: **BloodWeb** — a 100% Blood HTML/hypertext browser with tag parser (`<h1>`, `<h2>`, `<h3>`, `<p>`, `<b>`, `<code>`, `<ul>`, `<li>`, `<table>`, `<hr>`, `<a href>`), clickable relative & external links, DuckDuckGo Lite search, word-boundary wrapping, and `blood://`, `file://`, `http://`, and `https://` support.
- **4 Live Themes**: `Obsidian` (official Blood palette), `Bloodmoon`, `TokyoRed`, and `Amber`, with real-time hover highlights and auto-dismissing toast notifications.

## Tested Hardware
- **Laptop**: AMD A6-3400M APU with Radeon(tm) HD Graphics, 4 GB RAM (3,541 MB usable), 27 PCI devices, 500 GB SATA HDD (native AHCI), German QWERTZ keyboard, `1024×768` (BIOS VESA) / `1366×768` (native `fb0`) 32bpp.

## Repository Layout
```
├── boot/limine.conf          # Limine v9 bootloader config
├── hal/
│   ├── hal.c                 # Bare-metal x86_64 HAL (IDT, PIC, PS/2, PCI, AHCI, ATA, BloodFS v2, Blood runtime)
│   ├── net.h                 # Bare-metal Atheros AR8152 Ethernet driver + ARP/DHCP/DNS/TCP/HTTP stack
│   ├── hal_linux.c           # Linux /dev/fb0 + evdev + Wi-Fi/HTTPS HAL (Wi-Fi Edition)
│   └── font8x16.h            # Crisp 8x16 bitmap font
├── kernel/
│   ├── lib.blood             # 100% Blood OS kernel, WM, apps, shell, BloodScript & BloodWeb
│   └── package.blood         # Blood package manifest
├── linker.ld                 # Higher-half x86_64 ELF linker script
├── Makefile                  # Builds bare-metal ELF/ISO and static Wi-Fi Edition ELF
└── screenshots/
    └── bloodos-desktop.png   # Real 1366x768 capture from the AMD A6-3400M laptop
```

## Building from Source

Requires the **[Blood compiler](https://github.com/anomalyco/blood)** (`~/.blood/bin/blood`), `clang`, `ld`, and `xorriso` (for ISO creation).

```bash
# Build pure bare-metal x86_64 kernel ELF (build/bloodos.elf)
make kernel

# Build bootable UEFI + BIOS ISO (requires ./limine/ checkout)
make iso

# Build BloodOS Wi-Fi Edition (static Linux x86_64 /dev/fb0 ELF)
make wifi

# Boot in QEMU
make run
```
