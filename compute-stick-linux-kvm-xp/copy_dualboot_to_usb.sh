#!/usr/bin/env bash
# copy_dualboot_to_usb.sh — Install XpLinux + XpVtx + Dual-Boot Selector onto a FAT32 USB drive
# Portable across macOS (e.g. /Volumes/XPVTX) and Linux (e.g. /mnt/xpvtx or /media/$USER/XPVTX).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VTX_DIR="$(cd "$SCRIPT_DIR/../compute-stick-vtx-xp" && pwd)"
USB_VOL="${1:-/Volumes/XPVTX}"
XP_IMG_SRC="${WINXP_IMG:-$VTX_DIR/usb_stage/winxp.img}"

if [[ ! -d "$USB_VOL" ]]; then
    echo "[!] USB volume '$USB_VOL' is not mounted."
    echo "    Plug in and mount your FAT32 USB drive (pass its mount path as argument #1) and re-run."
    exit 1
fi

IS_MAC=0
[[ "$(uname -s)" == "Darwin" ]] && IS_MAC=1

cp_clean() {
    if [[ "$IS_MAC" -eq 1 ]]; then
        COPYFILE_DISABLE=1 cp -X "$1" "$2"
    else
        cp -f "$1" "$2"
    fi
}

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$@"
    else
        shasum -a 256 "$@"
    fi
}

for req in "$SCRIPT_DIR/build/BOOTX64.EFI" \
           "$SCRIPT_DIR/build/XPLINUX.EFI" \
           "$SCRIPT_DIR/build/xplinux.sqfs" \
           "$VTX_DIR/build/BOOTX64.EFI"; do
    if [[ ! -f "$req" ]]; then
        echo "[!] Missing build artifact: $req" >&2
        echo "    Run ../build_xp_projects.sh from the repository root first." >&2
        exit 1
    fi
done

echo "=== Installing Dual-Boot Windows XP Appliance onto $USB_VOL ==="
echo "  [1] EFI-Stub Micro-Linux + KVM (RTL8723BS Wi-Fi + Audio) -> \\EFI\\LINUX\\XPLINUX.EFI"
echo "  [2] XpVtx Bare-Metal UEFI VT-x Micro-Hypervisor          -> \\EFI\\XPVTX\\XpVtx.efi"
echo "  [*] UEFI Dual-Boot Selector Menu                         -> \\EFI\\BOOT\\BOOTX64.EFI"

mkdir -p "$USB_VOL/EFI/BOOT" "$USB_VOL/EFI/LINUX" "$USB_VOL/EFI/XPVTX"

# 1. Preserve custom bare-metal VT-x hypervisor intact at \EFI\XPVTX\XpVtx.efi
cp_clean "$VTX_DIR/build/BOOTX64.EFI" "$USB_VOL/EFI/XPVTX/XpVtx.efi"

# 2. Copy Unified EFI-Stub Micro-Linux + KVM Appliance
cp_clean "$SCRIPT_DIR/build/XPLINUX.EFI"  "$USB_VOL/EFI/LINUX/XPLINUX.EFI"
cp_clean "$SCRIPT_DIR/build/xplinux.sqfs" "$USB_VOL/EFI/LINUX/xplinux.sqfs"

# 3. Install 6.5 KB Dual-Boot Selector at \EFI\BOOT\BOOTX64.EFI
cp_clean "$SCRIPT_DIR/build/BOOTX64.EFI" "$USB_VOL/EFI/BOOT/BOOTX64.EFI"

# 4. Sync wifi.txt configuration template if not already present on the USB drive
if [[ ! -f "$USB_VOL/wifi.txt" ]]; then
    cp_clean "$SCRIPT_DIR/wifi.txt" "$USB_VOL/wifi.txt"
    echo "  [+] Installed $USB_VOL/wifi.txt (edit SSID= and PSK= for onboard Wi-Fi)"
else
    echo "  [=] Preserved existing $USB_VOL/wifi.txt"
fi

# 5. Copy winxp.img if not already present on the USB drive (or pass --refresh-xp to overwrite)
if [[ ! -f "$USB_VOL/winxp.img" || "${2:-}" == "--refresh-xp" ]]; then
    if [[ -f "$XP_IMG_SRC" ]]; then
        echo "  [*] Copying 2.5 GiB winxp.img to $USB_VOL/winxp.img..."
        if command -v rsync >/dev/null 2>&1; then
            rsync --progress "$XP_IMG_SRC" "$USB_VOL/winxp.img"
        else
            cp_clean "$XP_IMG_SRC" "$USB_VOL/winxp.img"
        fi
    else
        echo "  [!] Note: $USB_VOL/winxp.img is not present yet (no local $XP_IMG_SRC found)."
        echo "      Create one with: $VTX_DIR/tools/preinstall_winxp_qemu.sh /path/to/winxp_sp3.iso"
        echo "      and copy it to $USB_VOL/winxp.img before booting."
    fi
else
    echo "  [=] Found existing $USB_VOL/winxp.img (pass --refresh-xp as 2nd arg to reset it)."
fi

if [[ "$IS_MAC" -eq 1 ]]; then
    dot_clean -m "$USB_VOL" 2>/dev/null || true
fi
find "$USB_VOL/EFI" -name '._*' -delete 2>/dev/null || true
sync

echo ""
echo "=== SHA-256 Verification ==="
sha256_file "$SCRIPT_DIR/build/BOOTX64.EFI"  "$USB_VOL/EFI/BOOT/BOOTX64.EFI"
sha256_file "$SCRIPT_DIR/build/XPLINUX.EFI"  "$USB_VOL/EFI/LINUX/XPLINUX.EFI"
sha256_file "$SCRIPT_DIR/build/xplinux.sqfs" "$USB_VOL/EFI/LINUX/xplinux.sqfs"
sha256_file "$VTX_DIR/build/BOOTX64.EFI"     "$USB_VOL/EFI/XPVTX/XpVtx.efi"
echo "=== Ready! Remember to edit $USB_VOL/wifi.txt if you want onboard Wi-Fi, then safely unmount/eject. ==="
