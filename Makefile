BLOOD ?= $(HOME)/.blood/bin/blood
CC := clang
LD := ld

BUILD := build
IR_DIR := $(BUILD)/ir
ISO_ROOT := $(BUILD)/iso_root
KERNEL_ELF := $(BUILD)/bloodos.elf
ISO := $(BUILD)/bloodos.iso

CFLAGS := -std=gnu11 -march=x86-64 -ffreestanding -fno-strict-aliasing -fno-stack-protector -fno-stack-check \
          -fno-lto -fno-PIC -mno-80387 -mno-mmx -mno-sse -mno-sse2 \
          -mno-red-zone -mcmodel=kernel -O2 -Wall -Wextra

BLOOD_IR_FLAGS := -march=x86-64 -ffreestanding -mno-80387 -mno-mmx -mno-sse -mno-sse2 \
                  -mno-red-zone -mcmodel=kernel -O2 -Wno-override-module

GFX_HDRS := hal/gfx_aa.h hal/font_aa.h hal/font_aa_2x.h hal/icons_aa.h hal/icons_aa_2x.h hal/blood_art.bin hal/blood_art_2x.bin

LDFLAGS := -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 -T linker.ld

.PHONY: all kernel iso wifi desktop files run-desktop run run-uefi deploy clean

# The machine `make deploy` copies the kernel to, e.g. make deploy DEPLOY_HOST=root@laptop
DEPLOY_HOST ?=

all: kernel wifi

wifi: $(BUILD)/bloodos-wifi

desktop: $(BUILD)/bloodos-desktop

$(BUILD)/bloodos-desktop: $(BUILD)/blood_wifi.a $(BUILD)/blood_wifi_glue.a hal/hal_linux.c $(GFX_HDRS) | $(BUILD)
	$(CC) -std=gnu11 -march=x86-64 -O2 -Wall -Wextra -DBLOODOS_SDL $$(sdl2-config --cflags) hal/hal_linux.c \
		-Wl,--whole-archive $(BUILD)/blood_wifi.a -Wl,--no-whole-archive $(BUILD)/blood_wifi_glue.a $$(sdl2-config --libs) -o $@
	@echo "==> Built BloodOS Native Desktop Window: $@"
	@ls -lh $@

# The file manager the dock opens in the windowed edition; lives entirely in apps/bloodyfiles
files:
	apps/bloodyfiles/build.sh

run-desktop: $(BUILD)/bloodos-desktop
	./$(BUILD)/bloodos-desktop

$(BUILD)/bloodos-wifi: $(IR_DIR)/.emitted hal/hal_linux.c $(GFX_HDRS) | $(BUILD)
	rm -rf $(BUILD)/wifi_objs $(BUILD)/wifi_glue $(BUILD)/blood_wifi.a $(BUILD)/blood_wifi_glue.a
	mkdir -p $(BUILD)/wifi_objs $(BUILD)/wifi_glue
	for f in $(IR_DIR)/*-shard_[0-9]*.ll; do \
		base=$$(basename "$$f" .ll); \
		sed 's/"target-cpu"="[^"]*"/"target-cpu"="x86-64"/g' "$$f" > "$(BUILD)/wifi_objs/$$base.ll"; \
		$(CC) -march=x86-64 -O2 -Wno-override-module -x ir -c "$(BUILD)/wifi_objs/$$base.ll" -o "$(BUILD)/wifi_objs/$$base.o"; \
	done
	for f in $(IR_DIR)/*-glue_shard_*.ll; do \
		base=$$(basename "$$f" .ll); \
		sed 's/"target-cpu"="[^"]*"/"target-cpu"="x86-64"/g' "$$f" > "$(BUILD)/wifi_glue/$$base.ll"; \
		$(CC) -march=x86-64 -O2 -Wno-override-module -x ir -c "$(BUILD)/wifi_glue/$$base.ll" -o "$(BUILD)/wifi_glue/$$base.o"; \
	done
	$(CC) -march=x86-64 -O2 -Wno-override-module -x ir -c $(IR_DIR)/blame_names.ll -o $(BUILD)/wifi_objs/blood_blame.o
	ar rcs $(BUILD)/blood_wifi.a $(BUILD)/wifi_objs/*.o
	ar rcs $(BUILD)/blood_wifi_glue.a $(BUILD)/wifi_glue/*.o
	$(CC) -std=gnu11 -march=x86-64 -O2 -Wall -Wextra -static hal/hal_linux.c \
		-Wl,--whole-archive $(BUILD)/blood_wifi.a -Wl,--no-whole-archive $(BUILD)/blood_wifi_glue.a -o $@
	@echo "==> Built BloodOS Wi-Fi Edition (static Linux ELF): $@"
	@ls -lh $@

$(BUILD):
	mkdir -p $(BUILD)

$(IR_DIR)/.emitted: kernel/lib.blood kernel/v2_apps.blood kernel/package.blood | $(BUILD)
	rm -rf $(IR_DIR)
	cd kernel && $(BLOOD) build bloodos.main --emit ir -o ../$(IR_DIR)
	grep '^@\.fn_' $(IR_DIR)/0004-entry.ll > $(IR_DIR)/blame_names.ll
	grep -h -o 'blood\$$std\.rt\.str_free_val\$$[0-9a-f]*' $(IR_DIR)/*-glue_shard_*.ll | sort -u | \
		awk '{ printf "define hidden fastcc i8 @%s(i64 %%a, i64 %%b) { ret i8 0 }\n", $$0 }' >> $(IR_DIR)/blame_names.ll
	touch $@

$(BUILD)/blood_kernel.a: $(IR_DIR)/.emitted
	rm -rf $(BUILD)/objs $(BUILD)/glue_objs $@ $(BUILD)/blood_glue.a
	mkdir -p $(BUILD)/objs $(BUILD)/glue_objs
	for f in $(IR_DIR)/*-shard_[0-9]*.ll; do \
		base=$$(basename "$$f" .ll); \
		sed 's/"target-cpu"="[^"]*"/"target-cpu"="x86-64" "target-features"="-x87,-mmx,-sse,-sse2,-avx,-avx2" noredzone/g' "$$f" > "$(BUILD)/objs/$$base.ll"; \
		$(CC) $(BLOOD_IR_FLAGS) -x ir -c "$(BUILD)/objs/$$base.ll" -o "$(BUILD)/objs/$$base.o"; \
	done
	for f in $(IR_DIR)/*-glue_shard_*.ll; do \
		base=$$(basename "$$f" .ll); \
		sed 's/"target-cpu"="[^"]*"/"target-cpu"="x86-64" "target-features"="-x87,-mmx,-sse,-sse2,-avx,-avx2" noredzone/g' "$$f" > "$(BUILD)/glue_objs/$$base.ll"; \
		$(CC) $(BLOOD_IR_FLAGS) -x ir -c "$(BUILD)/glue_objs/$$base.ll" -o "$(BUILD)/glue_objs/$$base.o"; \
	done
	grep '^@\.fn_' $(IR_DIR)/0004-entry.ll > $(IR_DIR)/blame_names.ll
	grep -h -o 'blood\$$std\.rt\.str_free_val\$$[0-9a-f]*' $(IR_DIR)/*-glue_shard_*.ll | sort -u | \
		awk '{ printf "define hidden fastcc i8 @%s(i64 %%a, i64 %%b) { ret i8 0 }\n", $$0 }' >> $(IR_DIR)/blame_names.ll
	$(CC) $(BLOOD_IR_FLAGS) -x ir -c $(IR_DIR)/blame_names.ll -o $(BUILD)/objs/blood_blame.o
	ar rcs $@ $(BUILD)/objs/*.o
	ar rcs $(BUILD)/blood_glue.a $(BUILD)/glue_objs/*.o

$(BUILD)/hal.o: hal/hal.c hal/net.h $(GFX_HDRS) limine/limine.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

kernel: $(KERNEL_ELF)

$(KERNEL_ELF): $(BUILD)/hal.o $(BUILD)/blood_kernel.a linker.ld
	$(LD) $(LDFLAGS) $(BUILD)/hal.o --whole-archive $(BUILD)/blood_kernel.a --no-whole-archive $(BUILD)/blood_glue.a -o $@
	@echo "==> Built freestanding kernel: $@"
	@ls -lh $@

iso: $(ISO)

$(ISO): $(KERNEL_ELF) boot/limine.conf
	@command -v xorriso >/dev/null 2>&1 || { echo "Install xorriso first: sudo pacman -S xorriso"; exit 1; }
	rm -rf $(ISO_ROOT)
	mkdir -p $(ISO_ROOT)/boot $(ISO_ROOT)/boot/limine $(ISO_ROOT)/EFI/BOOT
	cp $(KERNEL_ELF) $(ISO_ROOT)/boot/bloodos.elf
	cp boot/limine.conf $(ISO_ROOT)/boot/limine/limine.conf
	cp limine/limine-bios.sys limine/limine-bios-cd.bin limine/limine-uefi-cd.bin $(ISO_ROOT)/boot/limine/
	cp limine/BOOTX64.EFI $(ISO_ROOT)/EFI/BOOT/
	xorriso -as mkisofs -b boot/limine/limine-bios-cd.bin \
		-no-emul-boot -boot-load-size 4 -boot-info-table \
		--efi-boot boot/limine/limine-uefi-cd.bin \
		-efi-boot-part --efi-boot-image --protective-msdos-label \
		$(ISO_ROOT) -o $(ISO)
	./limine/limine bios-install $(ISO)
	@echo "==> Built bootable ISO: $@ (BIOS + UEFI)"

run: $(ISO)
	@command -v qemu-system-x86_64 >/dev/null 2>&1 || { echo "Install QEMU first: sudo pacman -S qemu-system-x86"; exit 1; }
	qemu-system-x86_64 -cdrom $(ISO) -m 256M -serial stdio

run-uefi: $(ISO)
	@command -v qemu-system-x86_64 >/dev/null 2>&1 || { echo "Install QEMU first: sudo pacman -S qemu-system-x86 edk2-ovmf"; exit 1; }
	qemu-system-x86_64 -bios /usr/share/edk2/x64/OVMF.4m.fd -cdrom $(ISO) -m 256M -serial stdio

deploy: $(KERNEL_ELF)
	@test -n "$(DEPLOY_HOST)" || { echo "Set DEPLOY_HOST=user@machine"; exit 1; }
	scp $(KERNEL_ELF) $(DEPLOY_HOST):/boot/bloodos.elf
	ssh $(DEPLOY_HOST) 'sync && reboot'
	@echo "==> Deployed $(KERNEL_ELF) to $(DEPLOY_HOST) over Wi-Fi and rebooted!"

clean:
	rm -rf $(BUILD)
