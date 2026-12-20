#!/usr/bin/env bash
# ==============================================================================
# build_all.sh — Build All Three 64-Bit Windows UEFI Bootloaders for STCK1A8LFC
#
# Builds:
#   1. BayTrailWin64Shim   -> EFI/BOOT/BOOTX64.EFI (64-bit Ubuntu BIOS mode ACPI/LPSS shim)
#   2. EfiThunk32to64.efi  -> thunk32to64/build/BOOTIA32.EFI (Universal 32->64 UEFI Thunk, Clover #509)
#   3. Dual-Mode Quibble   -> quibble/build/quibble.efi (X64) + quibble/build_ia32/quibble_ia32.efi (IA32->Win64)
#                             + ntfs.efi drivers, staged into quibble_standalone_installer/payload/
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

echo "=== [1/3] Building BayTrailWin64Shim (EFI/BOOT/BOOTX64.EFI) ==="
make clean
make all

echo ""
echo "=== [2/3] Building EfiThunk32to64 (thunk32to64/build/BOOTIA32.EFI) ==="
make -C thunk32to64 clean all

echo ""
echo "=== [3/3] Building Standalone Dual-Mode Quibble (X64 + Thunk-less IA32->Win64) ==="
bash "$SCRIPT_DIR/quibble/bootstrap_deps.sh"
python3 "$SCRIPT_DIR/quibble/build_macos.py"

mkdir -p "$SCRIPT_DIR/quibble_standalone_installer/payload/drivers_x64" \
         "$SCRIPT_DIR/quibble_standalone_installer/payload/drivers_ia32"
cp "$SCRIPT_DIR/quibble/build/quibble.efi"              "$SCRIPT_DIR/quibble_standalone_installer/payload/BOOTX64.EFI"
cp "$SCRIPT_DIR/quibble/build/drivers/ntfs.efi"         "$SCRIPT_DIR/quibble_standalone_installer/payload/drivers_x64/ntfs.efi"
cp "$SCRIPT_DIR/quibble/build_ia32/quibble_ia32.efi"    "$SCRIPT_DIR/quibble_standalone_installer/payload/BOOTIA32.EFI"
cp "$SCRIPT_DIR/quibble/build_ia32/drivers/ntfs.efi"    "$SCRIPT_DIR/quibble_standalone_installer/payload/drivers_ia32/ntfs.efi"

echo ""
echo "=== All 64-Bit Windows UEFI Bootloaders Built Successfully ==="
ls -lh EFI/BOOT/BOOTX64.EFI \
       thunk32to64/build/EfiThunk32to64.efi \
       quibble_standalone_installer/payload/BOOTX64.EFI \
       quibble_standalone_installer/payload/BOOTIA32.EFI \
       quibble_standalone_installer/payload/drivers_x64/ntfs.efi \
       quibble_standalone_installer/payload/drivers_ia32/ntfs.efi
echo ""
echo "=== SHA-256 Checksums ==="
sha256_file EFI/BOOT/BOOTX64.EFI \
            thunk32to64/build/EfiThunk32to64.efi \
            quibble_standalone_installer/payload/BOOTX64.EFI \
            quibble_standalone_installer/payload/BOOTIA32.EFI \
            quibble_standalone_installer/payload/drivers_x64/ntfs.efi \
            quibble_standalone_installer/payload/drivers_ia32/ntfs.efi
