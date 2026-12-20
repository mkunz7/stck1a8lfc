#!/usr/bin/env bash
# copy_to_usb.sh — copy XpVtx + Windows XP SP3 (and/or FreeDOS 1.3) onto a FAT32 USB drive
# Portable across macOS (e.g. /Volumes/XPVTX) and Linux (e.g. /mnt/xpvtx or /media/$USER/XPVTX).
# Usage: bash copy_to_usb.sh [/Volumes/XPVTX] [--no-eject]
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$ROOT_DIR/usb_stage"
DST="${1:-/Volumes/XPVTX}"
NO_EJECT="${2:-}"

[[ -d "$DST" ]] || { echo "ERROR: Mount point '$DST' does not exist. Plug in and mount your FAT32 USB drive."; exit 1; }

IS_MAC=0
[[ "$(uname -s)" == "Darwin" ]] && IS_MAC=1

cp_clean() {
    if [[ "$IS_MAC" -eq 1 ]]; then
        COPYFILE_DISABLE=1 cp -X "$1" "$2"
    else
        cp -f "$1" "$2"
    fi
}

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        shasum -a 256 "$1" | awk '{print $1}'
    fi
}

if [[ "$IS_MAC" -eq 1 ]] && command -v diskutil >/dev/null 2>&1; then
    FS=$(diskutil info "$DST" | awk -F: '/File System Personality/{gsub(/^ +/,"",$2);print $2}')
    [[ "$FS" == *FAT* || "$FS" == *MS-DOS* ]] || { echo "ERROR: $DST is '$FS', not FAT32."; exit 1; }
    diskutil info "$DST" | grep -q "Protocol:.*USB" || { echo "ERROR: $DST is not a USB device."; exit 1; }
elif command -v findmnt >/dev/null 2>&1; then
    FS=$(findmnt -n -o FSTYPE --target "$DST" 2>/dev/null || true)
    if [[ -n "$FS" && "$FS" != "vfat" && "$FS" != "msdos" ]]; then
        echo "ERROR: $DST is mounted as '$FS' (expected FAT32 / vfat)." >&2
        exit 1
    fi
fi

if [[ ! -f "$SRC/EFI/BOOT/BOOTX64.EFI" && -f "$ROOT_DIR/build/BOOTX64.EFI" ]]; then
    mkdir -p "$SRC/EFI/BOOT"
    cp -f "$ROOT_DIR/build/BOOTX64.EFI" "$SRC/EFI/BOOT/BOOTX64.EFI"
fi

[[ -f "$SRC/EFI/BOOT/BOOTX64.EFI" ]] || { echo "ERROR: missing $SRC/EFI/BOOT/BOOTX64.EFI (run ./build_all.sh first)"; exit 1; }

if [[ ! -f "$SRC/winxp.img" && ! -f "$SRC/freedos.img" ]]; then
    echo "ERROR: Neither $SRC/winxp.img nor $SRC/freedos.img exists yet." >&2
    echo "  - For Windows XP SP3 : ./tools/preinstall_winxp_qemu.sh /path/to/winxp_sp3.iso" >&2
    echo "  - For FreeDOS 1.3    : python3 ./tools/prepare_freedos_img.py" >&2
    exit 1
fi

echo "[*] Copying XpVtx to $DST ..."
mkdir -p "$DST/EFI/BOOT"
cp_clean "$SRC/EFI/BOOT/BOOTX64.EFI" "$DST/EFI/BOOT/BOOTX64.EFI"
[[ -f "$SRC/README.txt" ]] && cp_clean "$SRC/README.txt" "$DST/README.txt"

VERIFY_LIST=("EFI/BOOT/BOOTX64.EFI")

if [[ -f "$SRC/freedos.img" ]]; then
    echo "[*] Copying freedos.img (32 MB)..."
    cp_clean "$SRC/freedos.img" "$DST/freedos.img"
    VERIFY_LIST+=("freedos.img")
fi

if [[ -f "$SRC/winxp.img" ]]; then
    echo "[*] Copying winxp.img (~2.5 GB)..."
    if command -v rsync >/dev/null 2>&1; then
        rsync --progress "$SRC/winxp.img" "$DST/winxp.img"
    else
        cp_clean "$SRC/winxp.img" "$DST/winxp.img"
    fi
    VERIFY_LIST+=("winxp.img")
fi

echo "[*] Verifying SHA-256 checksums..."
for f in "${VERIFY_LIST[@]}"; do
    a=$(sha256_of "$SRC/$f")
    b=$(sha256_of "$DST/$f")
    [[ "$a" == "$b" ]] && echo "  [OK] $f ($a)" || { echo "  [FAIL] $f"; exit 1; }
done

if [[ "$IS_MAC" -eq 1 ]]; then
    dot_clean -m "$DST" 2>/dev/null || true
fi
find "$DST" -name '._*' -delete 2>/dev/null || true
rm -rf "$DST/.fseventsd" "$DST/.Spotlight-V100" 2>/dev/null || true
sync

if [[ "$IS_MAC" -eq 1 && "$NO_EJECT" != "--no-eject" ]] && command -v diskutil >/dev/null 2>&1; then
    diskutil eject "$DST"
else
    echo "[*] Synced. Safely unmount '$DST' before unplugging."
fi
echo "[+] Done. Plug into Compute Stick, press F10, pick the USB drive (UEFI)."
