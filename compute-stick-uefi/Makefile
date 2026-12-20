# Makefile for BayTrailWin64Shim (\EFI\BOOT\BOOTX64.EFI)
# Pre-boot ACPI & IOSF-Sideband silicon re-strapper for booting 64-bit Windows 10/11
# in the Intel Compute Stick STCK1A8LFC's 64-bit "Ubuntu 14.04" UEFI BIOS mode.

CC       ?= $(shell command -v clang 2>/dev/null || echo /usr/bin/clang)

LLD_BIN  ?= $(shell \
	for p in "$$(command -v lld-link 2>/dev/null)" \
	         /opt/homebrew/opt/llvm/bin/lld-link \
	         /usr/local/opt/llvm/bin/lld-link \
	         "$$(command -v lld 2>/dev/null)" \
	         "$$(rustc --print sysroot 2>/dev/null)/lib/rustlib/$$(rustc -vV 2>/dev/null | awk '/^host:/ {print $$2}')/bin/rust-lld" \
	         $$(ls -1 "$(HOME)"/.rustup/toolchains/*/lib/rustlib/*/bin/rust-lld 2>/dev/null); do \
		if [ -n "$$p" ] && [ -x "$$p" ]; then echo "$$p"; break; fi; \
	done)

LLD_FLAVOR := $(if $(findstring lld-link,$(notdir $(LLD_BIN))),,-flavor link)
LLD_LINK   := $(LLD_BIN) $(LLD_FLAVOR)

QEMU_SHARE ?= $(shell \
	for d in /opt/homebrew/share/qemu /usr/local/share/qemu /usr/share/qemu /usr/share/OVMF; do \
		if [ -d "$$d" ]; then echo "$$d"; break; fi; \
	done)

CFLAGS   := -target x86_64-unknown-windows \
            -ffreestanding \
            -fno-stack-protector \
            -fno-strict-aliasing \
            -fshort-wchar \
            -mno-red-zone \
            -Os -Wall -Wextra

LDFLAGS  := /subsystem:efi_application /nodefaultlib /dll /entry:efi_main

BUILD_DIR := build
SHIM_EFI  := EFI/BOOT/BOOTX64.EFI
TEST_EFI  := $(BUILD_DIR)/test_payload_x64.efi

.PHONY: all clean test-qemu check-deps

all: check-deps $(SHIM_EFI) $(TEST_EFI)

check-deps:
	@if [ -z "$(LLD_BIN)" ] || [ ! -x "$(LLD_BIN)" ]; then \
		echo "ERROR: Could not find lld-link or rust-lld (macOS: brew install llvm | Linux: sudo apt install clang lld)." >&2; \
		exit 1; \
	fi

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR) EFI/BOOT

$(BUILD_DIR)/BayTrailWin64Shim.obj: src/BayTrailWin64Shim.c src/win_acpi_blobs.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(SHIM_EFI): $(BUILD_DIR)/BayTrailWin64Shim.obj
	@mkdir -p EFI/BOOT
	$(LLD_LINK) $(LDFLAGS) /out:$@ $<

$(BUILD_DIR)/test_payload_x64.obj: src/test_payload_x64.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(TEST_EFI): $(BUILD_DIR)/test_payload_x64.obj
	$(LLD_LINK) $(LDFLAGS) /out:$@ $<

test-qemu: all
	rm -rf $(BUILD_DIR)/qemu_esp
	mkdir -p $(BUILD_DIR)/qemu_esp/EFI/BOOT
	cp $(SHIM_EFI) $(BUILD_DIR)/qemu_esp/EFI/BOOT/BOOTX64.EFI
	cp $(TEST_EFI) $(BUILD_DIR)/qemu_esp/EFI/BOOT/test_payload_x64.efi
	cp $(QEMU_SHARE)/edk2-i386-vars.fd $(BUILD_DIR)/ovmf_vars.fd
	qemu-system-x86_64 \
		-machine q35 \
		-m 512M \
		-nographic \
		-no-reboot \
		-drive if=pflash,format=raw,readonly=on,file=$(QEMU_SHARE)/edk2-x86_64-code.fd \
		-drive if=pflash,format=raw,file=$(BUILD_DIR)/ovmf_vars.fd \
		-drive format=raw,file=fat:rw:$(BUILD_DIR)/qemu_esp

clean:
	rm -rf $(BUILD_DIR)/*.obj $(BUILD_DIR)/*.lib $(BUILD_DIR)/*.efi $(BUILD_DIR)/qemu_esp $(BUILD_DIR)/ovmf_vars.fd
