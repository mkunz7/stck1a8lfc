# Makefile for XpVtx.efi (BOOTX64.EFI) — Bare-Metal UEFI Intel VT-x + EPT Legacy PC Hypervisor
# Cross-compiles cleanly on macOS (Apple Silicon / Intel) and Linux (x86_64 / arm64) via Clang + LLD.

CLANG      ?= $(shell command -v clang 2>/dev/null || echo /usr/bin/clang)
HOST_CC    ?= $(CLANG)
PYTHON     ?= python3

# Auto-detect PE32+ UEFI COFF linker: lld-link (LLVM) or rust-lld (Rust toolchain)
LLD_LINK   ?= $(shell \
	for p in "$$(command -v lld-link 2>/dev/null)" \
	         /opt/homebrew/opt/llvm/bin/lld-link \
	         /usr/local/opt/llvm/bin/lld-link \
	         "$$(command -v lld 2>/dev/null)" \
	         "$$(rustc --print sysroot 2>/dev/null)/lib/rustlib/$$(rustc -vV 2>/dev/null | awk '/^host:/ {print $$2}')/bin/rust-lld" \
	         $$(ls -1 "$(HOME)"/.rustup/toolchains/*/lib/rustlib/*/bin/rust-lld 2>/dev/null); do \
		if [ -n "$$p" ] && [ -x "$$p" ]; then echo "$$p"; break; fi; \
	done)

# lld-link is already in COFF link mode; generic lld / rust-lld needs '-flavor link'
LLD_FLAVOR := $(if $(findstring lld-link,$(notdir $(LLD_LINK))),,-flavor link)

# Auto-detect QEMU / SeaBIOS 256 KB BIOS + Bochs StdVGA BIOS ROMs across macOS & Linux
SEABIOS    ?= $(shell \
	for p in /opt/homebrew/share/qemu/bios-256k.bin \
	         /usr/local/share/qemu/bios-256k.bin \
	         /usr/share/qemu/bios-256k.bin \
	         /usr/share/seabios/bios-256k.bin; do \
		if [ -f "$$p" ]; then echo "$$p"; break; fi; \
	done)

VGABIOS    ?= $(shell \
	for p in /opt/homebrew/share/qemu/vgabios-stdvga.bin \
	         /usr/local/share/qemu/vgabios-stdvga.bin \
	         /usr/share/qemu/vgabios-stdvga.bin \
	         /usr/share/vgabios/vgabios-stdvga.bin \
	         /usr/share/seabios/vgabios-stdvga.bin; do \
		if [ -f "$$p" ]; then echo "$$p"; break; fi; \
	done)

BUILD_DIR  := build
STAGE_DIR  := usb_stage

UEFI_CFLAGS := -target x86_64-unknown-windows \
               -ffreestanding -fno-builtin -fno-stack-protector \
               -mno-stack-arg-probe -fshort-wchar -mno-red-zone -DXPVTX_FREESTANDING \
               -O2 -Wall -Wextra -Iinclude -I$(BUILD_DIR)

UEFI_LDFLAGS := $(LLD_FLAVOR) /subsystem:efi_application /nodefaultlib /dll /entry:efi_main

OBJS := $(BUILD_DIR)/pc_chipset.obj \
        $(BUILD_DIR)/vga_render.obj \
        $(BUILD_DIR)/vtx_uefi.obj \
        $(BUILD_DIR)/vmx_asm.obj

.PHONY: all clean test stage check-deps

all: check-deps $(BUILD_DIR)/BOOTX64.EFI

check-deps:
	@if [ -z "$(LLD_LINK)" ] || [ ! -x "$(LLD_LINK)" ]; then \
		echo "ERROR: Could not find lld-link or rust-lld." >&2; \
		echo "  macOS : brew install llvm   (or install Rust via rustup)" >&2; \
		echo "  Linux : sudo apt install clang lld" >&2; \
		exit 1; \
	fi
	@if [ -z "$(SEABIOS)" ] || [ ! -f "$(SEABIOS)" ] || [ -z "$(VGABIOS)" ] || [ ! -f "$(VGABIOS)" ]; then \
		echo "ERROR: Could not find bios-256k.bin / vgabios-stdvga.bin." >&2; \
		echo "  macOS : brew install qemu" >&2; \
		echo "  Linux : sudo apt install seabios qemu-system-data" >&2; \
		exit 1; \
	fi

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

include/vga_font8x16.h: tools/gen_font.py $(VGABIOS)
	$(PYTHON) tools/gen_font.py $(VGABIOS) include/vga_font8x16.h

$(BUILD_DIR)/seabios_blob.h: tools/bin2h.py $(SEABIOS) | $(BUILD_DIR)
	$(PYTHON) tools/bin2h.py $(SEABIOS) $(BUILD_DIR)/seabios_blob.h gSeaBiosBlob 262144

$(BUILD_DIR)/vgabios_blob.h: tools/bin2h.py $(VGABIOS) | $(BUILD_DIR)
	$(PYTHON) tools/bin2h.py $(VGABIOS) $(BUILD_DIR)/vgabios_blob.h gVgaBiosBlob 65536

$(BUILD_DIR)/pc_chipset.obj: src/pc_chipset.c include/pc_machine.h | $(BUILD_DIR)
	$(CLANG) $(UEFI_CFLAGS) -c src/pc_chipset.c -o $@

$(BUILD_DIR)/vga_render.obj: src/vga_render.c include/pc_machine.h include/vga_font8x16.h | $(BUILD_DIR)
	$(CLANG) $(UEFI_CFLAGS) -c src/vga_render.c -o $@

$(BUILD_DIR)/vtx_uefi.obj: src/vtx_uefi.c include/pc_machine.h $(BUILD_DIR)/seabios_blob.h $(BUILD_DIR)/vgabios_blob.h | $(BUILD_DIR)
	$(CLANG) $(UEFI_CFLAGS) -c src/vtx_uefi.c -o $@

$(BUILD_DIR)/vmx_asm.obj: src/vmx_asm.S | $(BUILD_DIR)
	$(CLANG) -target x86_64-unknown-windows -c src/vmx_asm.S -o $@

$(BUILD_DIR)/BOOTX64.EFI: $(OBJS)
	$(LLD_LINK) $(UEFI_LDFLAGS) /out:$@ $(OBJS)
	cp $@ $(BUILD_DIR)/XpVtx.efi

$(BUILD_DIR)/test_chipset_host: tests/test_chipset_host.c src/pc_chipset.c src/vga_render.c include/pc_machine.h include/vga_font8x16.h | $(BUILD_DIR)
	$(HOST_CC) -O2 -Wall -Wextra -Iinclude tests/test_chipset_host.c src/pc_chipset.c src/vga_render.c -o $@

test: $(BUILD_DIR)/test_chipset_host
	./$(BUILD_DIR)/test_chipset_host

stage: all
	mkdir -p $(STAGE_DIR)/EFI/BOOT
	cp $(BUILD_DIR)/BOOTX64.EFI $(STAGE_DIR)/EFI/BOOT/BOOTX64.EFI

clean:
	rm -rf $(BUILD_DIR)
