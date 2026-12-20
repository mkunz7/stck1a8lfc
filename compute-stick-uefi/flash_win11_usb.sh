#!/bin/bash
# Safe USB SSD flasher for Windows 11 Pro 22000.120 (LiteOS Superlite) x64 Windows-To-Go
# Includes dual-mode F10 auto-boot:
#   - 32-bit UEFI mode: EfiThunk32to64.efi (\EFI\Microsoft\Boot\bootmgfw.efi & \EFI\BOOT\BOOTIA32.EFI)
#   - 64-bit UEFI mode: BayTrailWin64Shim  (\EFI\BOOT\BOOTX64.EFI)
# Usage: sudo bash ./flash_win11_usb.sh [/dev/diskN]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IMG="${2:-$SCRIPT_DIR/build/win11_wtg.raw}"
if [ ! -f "$IMG" ]; then
    echo "ERROR: Image not found at $IMG" >&2
    exit 1
fi

echo "=== External physical disks currently detected ==="
diskutil list external

TARGET="${1:-}"
if [ -z "$TARGET" ]; then
    TARGET="$(diskutil list external | awk '/^\/dev\/disk[0-9]+ \(external, physical\)/{print $1; exit}')"
fi

if [ -z "$TARGET" ]; then
    echo ""
    echo "ERROR: No external physical USB disk detected! Plug in the USB SSD and re-run." >&2
    exit 1
fi

case "$TARGET" in
    /dev/disk0|/dev/disk1|/dev/disk2|/dev/disk3|/dev/disk0s*|/dev/disk1s*|/dev/disk2s*|/dev/disk3s*)
        echo "CRITICAL SAFETY ABORT: Refusing to touch internal system disk $TARGET!" >&2
        exit 1
        ;;
esac

if ! diskutil info "$TARGET" | grep -q -E "Device Location:.*External|Internal:.*No"; then
    echo "CRITICAL SAFETY ABORT: $TARGET is not marked as an external drive!" >&2
    exit 1
fi

RAW_DEV="${TARGET/\/dev\/disk/\/dev\/rdisk}"

echo ""
echo "Target USB SSD: $TARGET (raw device: $RAW_DEV)"
diskutil list "$TARGET"
echo ""
read -r -p "Type YES to erase $TARGET and write Windows 11 22000.120 x64 Windows-To-Go (10 GiB): " CONFIRM
if [ "$CONFIRM" != "YES" ]; then
    echo "Aborted."
    exit 1
fi

echo "[*] Clearing any stale GPT/backup-GPT headers on $TARGET..."
diskutil unmountDisk force "$TARGET" >/dev/null 2>&1 || true
diskutil eraseDisk FAT32 BLANK MBRFormat "$TARGET"

echo "[*] Unmounting $TARGET for raw image write..."
diskutil unmountDisk force "$TARGET"

echo "[*] Writing $IMG -> $RAW_DEV ..."
sudo dd if="$IMG" of="$RAW_DEV" bs=16m status=progress
sync

echo "[*] Safely ejecting $TARGET..."
diskutil unmountDisk force "$TARGET" >/dev/null 2>&1 || true
diskutil eject "$TARGET"
echo ""
echo "[+] Done! Your Windows 11 x64 USB SSD is ready to boot on the Intel Compute Stick."
echo "    - Works via F10 in BOTH 'Windows 8.1/10 32-bit' mode AND 'Ubuntu 14.04 64-bit' mode (no UEFI Shell needed)."
echo "    - Once on the Desktop, right-click 'Expand_C_Drive_To_Full_SSD.cmd' -> Run as administrator to use the full SSD."
