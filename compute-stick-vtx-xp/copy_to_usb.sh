#!/usr/bin/env bash
# copy_to_usb.sh — copy XpVtx + Windows XP SP3 onto the FAT32 USB SSD (/Volumes/XPVTX)
# Usage: bash copy_to_usb.sh [/Volumes/XPVTX]
set -euo pipefail

SRC="$(cd "$(dirname "$0")" && pwd)/usb_stage"
DST="${1:-/Volumes/XPVTX}"

[[ -d "$DST" ]] || { echo "ERROR: $DST not mounted. Plug in the USB SSD."; exit 1; }

FS=$(diskutil info "$DST" | awk -F: '/File System Personality/{gsub(/^ +/,"",$2);print $2}')
[[ "$FS" == *FAT32* ]] || { echo "ERROR: $DST is '$FS', not FAT32."; exit 1; }
diskutil info "$DST" | grep -q "Protocol:.*USB" || { echo "ERROR: $DST is not a USB device."; exit 1; }

for f in EFI/BOOT/BOOTX64.EFI winxp.img freedos.img README.txt; do
    [[ -f "$SRC/$f" ]] || { echo "ERROR: missing $SRC/$f"; exit 1; }
done

echo "[*] Copying to $DST ..."
export COPYFILE_DISABLE=1
mkdir -p "$DST/EFI/BOOT"
cp -X "$SRC/EFI/BOOT/BOOTX64.EFI" "$DST/EFI/BOOT/BOOTX64.EFI"
cp -X "$SRC/README.txt" "$SRC/freedos.img" "$DST/"
echo "[*] Copying winxp.img (2.5 GB)..."
if command -v rsync >/dev/null; then
    rsync --progress "$SRC/winxp.img" "$DST/winxp.img"
else
    cp -X "$SRC/winxp.img" "$DST/winxp.img"
fi

echo "[*] Verifying checksums..."
for f in EFI/BOOT/BOOTX64.EFI winxp.img; do
    a=$(shasum "$SRC/$f" | cut -d' ' -f1); b=$(shasum "$DST/$f" | cut -d' ' -f1)
    [[ "$a" == "$b" ]] && echo "  [OK] $f" || { echo "  [FAIL] $f"; exit 1; }
done

dot_clean -m "$DST" 2>/dev/null || true
find "$DST" -name '._*' -delete 2>/dev/null || true
rm -rf "$DST/.fseventsd" "$DST/.Spotlight-V100" 2>/dev/null || true
sync
diskutil eject "$DST"
echo "[+] Done. Plug into Compute Stick, press F10, pick the USB SSD (UEFI)."
