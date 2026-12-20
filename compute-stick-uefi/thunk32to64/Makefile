# Makefile for EfiThunk32to64 (BOOTIA32.EFI)
# Universal 42 KB 32-bit IA32 UEFI -> 64-bit X64 UEFI Boot-Services, IRQ, & Runtime Thunk (Clover #509)

CC       ?= $(shell command -v clang 2>/dev/null || echo /usr/bin/clang)
PYTHON   ?= python3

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

CFLAGS_COMMON := -ffreestanding \
                 -fno-stack-protector \
                 -fno-strict-aliasing \
                 -fshort-wchar \
                 -Os -Wall -Wextra

CFLAGS64 := -target x86_64-unknown-windows -mno-red-zone $(CFLAGS_COMMON)
CFLAGS32 := -target i686-unknown-windows -mno-sse $(CFLAGS_COMMON)

LDFLAGS_EFI := /subsystem:efi_application /nodefaultlib /dll /fixed:no

BUILD_DIR  := build
BOOTIA32   := $(BUILD_DIR)/BOOTIA32.EFI
RT64_EFI   := $(BUILD_DIR)/rt64.efi
CORE64_EFI := $(BUILD_DIR)/core64.efi
TEST64_EFI := $(BUILD_DIR)/test_payload_x64.efi

.PHONY: all clean test-qemu-unit check-deps

all: check-deps $(BOOTIA32)

check-deps:
	@if [ -z "$(LLD_BIN)" ] || [ ! -x "$(LLD_BIN)" ]; then \
		echo "ERROR: Could not find lld-link or rust-lld (macOS: brew install llvm | Linux: sudo apt install clang lld)." >&2; \
		exit 1; \
	fi

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# 1. Pure 64-bit Runtime Services module -> rt64_blob.h
$(BUILD_DIR)/rt64.obj: src/rt64.c include/efi_defs.h include/efi64_types.h | $(BUILD_DIR)
	$(CC) $(CFLAGS64) -c $< -o $@

$(RT64_EFI): $(BUILD_DIR)/rt64.obj
	$(LLD_LINK) $(LDFLAGS_EFI) /entry:rt64_entry /out:$@ $<

$(BUILD_DIR)/rt64_blob.h: $(RT64_EFI) tools/bin2h.py
	$(PYTHON) tools/bin2h.py $(RT64_EFI) $@ gRt64PeBlob

# 2. 64-bit Boot Services & Protocol Thunk Core -> core64_blob.h
$(BUILD_DIR)/trampoline64.obj: src/trampoline64.S | $(BUILD_DIR)
	$(CC) -target x86_64-unknown-windows -c $< -o $@

$(BUILD_DIR)/core64.obj: src/core64.c include/efi_defs.h include/efi64_types.h | $(BUILD_DIR)
	$(CC) $(CFLAGS64) -c $< -o $@

$(CORE64_EFI): $(BUILD_DIR)/core64.obj $(BUILD_DIR)/trampoline64.obj
	$(LLD_LINK) $(LDFLAGS_EFI) /entry:core64_entry /out:$@ $^

$(BUILD_DIR)/core64_blob.h: $(CORE64_EFI) tools/bin2h.py
	$(PYTHON) tools/bin2h.py $(CORE64_EFI) $@ gCore64PeBlob

# 3. 32-bit IA32 UEFI Application (BOOTIA32.EFI / EfiThunk32to64.efi)
$(BUILD_DIR)/switch32to64.obj: src/switch32to64.S | $(BUILD_DIR)
	$(CC) -target i686-unknown-windows -c $< -o $@

$(BUILD_DIR)/entry32.obj: src/entry32.c include/efi_defs.h $(BUILD_DIR)/rt64_blob.h $(BUILD_DIR)/core64_blob.h | $(BUILD_DIR)
	$(CC) $(CFLAGS32) -c $< -o $@

$(BOOTIA32): $(BUILD_DIR)/entry32.obj $(BUILD_DIR)/switch32to64.obj
	$(LLD_LINK) $(LDFLAGS_EFI) /safeseh:no /entry:efi_main32 /out:$@ $^
	cp $@ $(BUILD_DIR)/EfiThunk32to64.efi

clean:
	rm -rf $(BUILD_DIR)
