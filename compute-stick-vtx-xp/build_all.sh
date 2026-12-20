#!/usr/bin/env bash
# ==============================================================================
# build_all.sh — Build & Verify XpVtx Bare-Metal UEFI VT-x + EPT Hypervisor
# Cross-platform: macOS (Apple Silicon / Intel) & Linux (x86_64 / arm64)
# Outputs:
#   - build/XpVtx.efi     (PE32+ x86_64 UEFI micro-hypervisor w/ embedded BIOS)
#   - build/BOOTX64.EFI   (Identical copy for standalone \EFI\BOOT\BOOTX64.EFI)
#   - build/test_chipset_host (Native host virtual chipset & VGA unit test suite)
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export PATH="/opt/homebrew/bin:/opt/homebrew/opt/llvm/bin:/usr/local/bin:$PATH"

cd "$SCRIPT_DIR"

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$@"
    else
        shasum -a 256 "$@"
    fi
}

echo "=== [1/3] Cleaning & Building XpVtx.efi (PE32+ x86_64 UEFI Application) ==="
make clean
make all

echo ""
echo "=== [2/3] Running Host Virtual PC Chipset, VGA/VBE, & i8042 Verification Suite ==="
make test

echo ""
echo "=== [3/3] Staging Standalone UEFI Boot Tree (usb_stage/EFI/BOOT/BOOTX64.EFI) ==="
make stage

echo ""
echo "=== XpVtx Build Summary ==="
ls -lh build/XpVtx.efi build/BOOTX64.EFI build/test_chipset_host
file build/XpVtx.efi
echo ""
echo "=== SHA-256 Checksums ==="
sha256_file build/XpVtx.efi build/BOOTX64.EFI
