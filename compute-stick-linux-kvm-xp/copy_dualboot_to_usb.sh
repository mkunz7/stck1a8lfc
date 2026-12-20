#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
VTX_DIR="$(cd "$SCRIPT_DIR/../compute-stick-vtx-xp" && pwd)"
USB_VOL="${1:-/Volumes/XPVTX}"

if [ ! -d "$USB_VOL" ]; then
    echo "[!] USB volume $USB_VOL is not mounted."
    echo "    Plug in the XPVTX USB SSD (or pass its mount path as argument #1) and re-run."
    exit 1
fi

echo "=== Installing Dual-Boot Windows XP Appliance onto $USB_VOL ==="
echo "  [1] EFI-Stub Micro-Linux + KVM (RTL8723BS Wi-Fi + Audio) -> \\EFI\\LINUX\\XPLINUX.EFI"
echo "  [2] XpVtx Bare-Metal UEFI VT-x Micro-Hypervisor          -> \\EFI\\XPVTX\\XpVtx.efi"
echo "  [*] UEFI Dual-Boot Selector Menu                         -> \\EFI\\BOOT\\BOOTX64.EFI"

mkdir -p "$USB_VOL/EFI/BOOT" "$USB_VOL/EFI/LINUX" "$USB_VOL/EFI/XPVTX"

# 1. Preserve custom bare-metal VT-x hypervisor intact at \EFI\XPVTX\XpVtx.efi
COPYFILE_DISABLE=1 cp -X "$VTX_DIR/build/BOOTX64.EFI" "$USB_VOL/EFI/XPVTX/XpVtx.efi"

# 2. Copy Unified EFI-Stub Micro-Linux + KVM Appliance
COPYFILE_DISABLE=1 cp -X "$SCRIPT_DIR/build/XPLINUX.EFI"  "$USB_VOL/EFI/LINUX/XPLINUX.EFI"
COPYFILE_DISABLE=1 cp -X "$SCRIPT_DIR/build/xplinux.sqfs" "$USB_VOL/EFI/LINUX/xplinux.sqfs"

# 3. Install 6.5 KB Dual-Boot Selector at \EFI\BOOT\BOOTX64.EFI
COPYFILE_DISABLE=1 cp -X "$SCRIPT_DIR/build/BOOTX64.EFI" "$USB_VOL/EFI/BOOT/BOOTX64.EFI"

# 4. Sync wifi.txt configuration template if not already present on the USB drive
if [ ! -f "$USB_VOL/wifi.txt" ]; then
    COPYFILE_DISABLE=1 cp -X "$SCRIPT_DIR/wifi.txt" "$USB_VOL/wifi.txt"
    echo "  [+] Installed $USB_VOL/wifi.txt (edit SSID= and PSK= for onboard Wi-Fi)"
else
    echo "  [=] Preserved existing $USB_VOL/wifi.txt"
fi

# 5. Copy winxp.img if not already present on the USB drive (or pass --refresh-xp to overwrite)
if [ ! -f "$USB_VOL/winxp.img" ] || [ "${2:-}" = "--refresh-xp" ]; then
    echo "  [*] Copying clean 2.5 GiB winxp.img to $USB_VOL/winxp.img..."
    COPYFILE_DISABLE=1 cp -X "$VTX_DIR/usb_stage/winxp.img" "$USB_VOL/winxp.img"
else
    echo "  [=] Found existing $USB_VOL/winxp.img (pass --refresh-xp as 2nd arg to reset it)."
fi

dot_clean -m "$USB_VOL" 2>/dev/null || true
sync

echo ""
echo "=== SHA-1 Verification ==="
shasum "$SCRIPT_DIR/build/BOOTX64.EFI"  "$USB_VOL/EFI/BOOT/BOOTX64.EFI"
shasum "$SCRIPT_DIR/build/XPLINUX.EFI"  "$USB_VOL/EFI/LINUX/XPLINUX.EFI"
shasum "$SCRIPT_DIR/build/xplinux.sqfs" "$USB_VOL/EFI/LINUX/xplinux.sqfs"
shasum "$VTX_DIR/build/BOOTX64.EFI"     "$USB_VOL/EFI/XPVTX/XpVtx.efi"
echo "=== Ready! Remember to edit $USB_VOL/wifi.txt if you want onboard Wi-Fi, then eject. ==="
