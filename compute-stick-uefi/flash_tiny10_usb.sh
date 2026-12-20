#!/bin/bash
# Safe USB flasher for Tiny10 x64 Windows-To-Go + BayTrailWin64Shim image
# Usage: bash ./flash_tiny10_usb.sh [/dev/diskN]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IMG="${2:-$SCRIPT_DIR/build/wtg/tiny10_wtg.raw}"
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
    echo "ERROR: No external physical USB disk detected! Plug in the 32 GB USB stick and re-run." >&2
    exit 1
fi

case "$TARGET" in
    /dev/disk0|/dev/disk1|/dev/disk2|/dev/disk3|/dev/disk0s*|/dev/disk3s*)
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
echo "Target USB drive: $TARGET (raw device: $RAW_DEV)"
diskutil list "$TARGET"
echo ""
read -r -p "Type YES to erase $TARGET and write Tiny10 x64 Windows-To-Go (12 GiB): " CONFIRM
if [ "$CONFIRM" != "YES" ]; then
    echo "Aborted."
    exit 1
fi

echo "[*] Clearing any stale GPT/backup-GPT headers on $TARGET..."
diskutil unmountDisk force "$TARGET" >/dev/null 2>&1 || true
diskutil eraseDisk FAT32 BLANK MBRFormat "$TARGET"

echo "[*] Unmounting $TARGET for raw image write..."
diskutil unmountDisk force "$TARGET"

echo "[*] Writing $IMG -> $RAW_DEV (enter your macOS password if prompted by sudo)..."
sudo dd if="$IMG" of="$RAW_DEV" bs=16m status=progress
sync

echo "[*] Safely ejecting $TARGET..."
diskutil unmountDisk force "$TARGET" >/dev/null 2>&1 || true
diskutil eject "$TARGET"
echo "[+] Done! Your 32 GB Tiny10 x64 USB stick is ready to boot on the Compute Stick."
