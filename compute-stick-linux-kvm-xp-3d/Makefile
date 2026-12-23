# Makefile for BOOTX64.EFI — 3-Option UEFI Boot Selector (XpLinux-3D / eMMC Installer / XpVtx)
# Cross-compiles cleanly on macOS (Apple Silicon / Intel) and Linux (x86_64 / arm64) via Clang + LLD.

CC      ?= $(shell command -v clang 2>/dev/null || echo /usr/bin/clang)

LLD     ?= $(shell \
	for p in "$$(command -v lld-link 2>/dev/null)" \
	         /opt/homebrew/opt/llvm/bin/lld-link \
	         /usr/local/opt/llvm/bin/lld-link \
	         "$$(command -v lld 2>/dev/null)" \
	         "$$(rustc --print sysroot 2>/dev/null)/lib/rustlib/$$(rustc -vV 2>/dev/null | awk '/^host:/ {print $$2}')/bin/rust-lld" \
	         $$(ls -1 "$(HOME)"/.rustup/toolchains/*/lib/rustlib/*/bin/rust-lld 2>/dev/null); do \
		if [ -n "$$p" ] && [ -x "$$p" ]; then echo "$$p"; break; fi; \
	done)

LLD_FLAVOR := $(if $(findstring lld-link,$(notdir $(LLD))),,-flavor link)

CFLAGS  := -target x86_64-unknown-windows -ffreestanding -fno-builtin -fno-stack-protector \
           -mno-stack-arg-probe -fshort-wchar -mno-red-zone -O2 -Wall -Wextra -Iinclude

.PHONY: all clean check-deps drivers-xp

all: check-deps build/BOOTX64.EFI

drivers-xp:
	./scripts/build_drivers_xp.sh

check-deps:
	@if [ -z "$(LLD)" ] || [ ! -x "$(LLD)" ]; then \
		echo "ERROR: Could not find lld-link or rust-lld." >&2; \
		echo "  macOS : brew install llvm   (or install Rust via rustup)" >&2; \
		echo "  Linux : sudo apt install clang lld" >&2; \
		exit 1; \
	fi

build/BOOTX64.EFI: src/boot_chooser.c
	@mkdir -p build
	$(CC) $(CFLAGS) -c src/boot_chooser.c -o build/boot_chooser.obj
	$(LLD) $(LLD_FLAVOR) /subsystem:efi_application /nodefaultlib /dll /entry:efi_main \
		/out:build/BOOTX64.EFI build/boot_chooser.obj

clean:
	rm -rf build/*.obj build/BOOTX64.EFI build/BOOTX64.lib
