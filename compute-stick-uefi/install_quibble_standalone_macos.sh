#!/usr/bin/env bash
# Deploys Dual-Mode Standalone Quibble (zero BayTrailWin64Shim, zero EfiThunk32to64)
# directly onto a mounted USB SSD EFI System Partition on macOS, preserving backups.
set -euo pipefail

if [[ $# -lt 1 ]]; then
    echo "Usage: $0 <mounted-ESP-path>   (e.g. /Volumes/EFI)"
    exit 1
fi

ESP_MOUNT="$1"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PAYLOAD_DIR="${SCRIPT_DIR}/quibble_standalone_installer/payload"

if [[ ! -d "${ESP_MOUNT}" ]]; then
    echo "[ERROR] Mount point '${ESP_MOUNT}' does not exist."
    exit 1
fi

mkdir -p "${ESP_MOUNT}/EFI/BOOT/drivers_x64" \
         "${ESP_MOUNT}/EFI/BOOT/drivers_ia32" \
         "${ESP_MOUNT}/EFI/Backup_PreStandalone"

if [[ -f "${ESP_MOUNT}/EFI/BOOT/BOOTX64.EFI" && ! -f "${ESP_MOUNT}/EFI/Backup_PreStandalone/BOOTX64.EFI.bak" ]]; then
    cp "${ESP_MOUNT}/EFI/BOOT/BOOTX64.EFI" "${ESP_MOUNT}/EFI/Backup_PreStandalone/BOOTX64.EFI.bak"
fi
if [[ -f "${ESP_MOUNT}/EFI/BOOT/BOOTIA32.EFI" && ! -f "${ESP_MOUNT}/EFI/Backup_PreStandalone/BOOTIA32.EFI.bak" ]]; then
    cp "${ESP_MOUNT}/EFI/BOOT/BOOTIA32.EFI" "${ESP_MOUNT}/EFI/Backup_PreStandalone/BOOTIA32.EFI.bak"
fi

if [[ -f "${ESP_MOUNT}/EFI/Microsoft/Boot/bootmgfw.efi" ]]; then
    if python3 -c '
import struct, sys
b = open(sys.argv[1], "rb").read(1024)
off = struct.unpack_from("<I", b, 0x3C)[0]
mach = struct.unpack_from("<H", b, off + 4)[0]
sys.exit(0 if mach == 0x8664 else 1)
' "${ESP_MOUNT}/EFI/Microsoft/Boot/bootmgfw.efi"; then
        cp "${ESP_MOUNT}/EFI/Microsoft/Boot/bootmgfw.efi" "${ESP_MOUNT}/EFI/Microsoft/Boot/bootmgfw_x64.efi"
        cp "${ESP_MOUNT}/EFI/Microsoft/Boot/bootmgfw.efi" "${ESP_MOUNT}/EFI/Backup_PreStandalone/bootmgfw_ms_x64.efi"
        echo "[*] Backed up 64-bit Microsoft bootmgfw.efi -> bootmgfw_x64.efi"
    fi
fi

cp "${PAYLOAD_DIR}/BOOTX64.EFI"          "${ESP_MOUNT}/EFI/BOOT/BOOTX64.EFI"
cp "${PAYLOAD_DIR}/BOOTIA32.EFI"         "${ESP_MOUNT}/EFI/BOOT/BOOTIA32.EFI"
cp "${PAYLOAD_DIR}/drivers_x64/ntfs.efi" "${ESP_MOUNT}/EFI/BOOT/drivers_x64/ntfs.efi"
cp "${PAYLOAD_DIR}/drivers_ia32/ntfs.efi" "${ESP_MOUNT}/EFI/BOOT/drivers_ia32/ntfs.efi"
cp "${PAYLOAD_DIR}/freeldr.ini"          "${ESP_MOUNT}/EFI/BOOT/freeldr.ini"

if [[ -d "${ESP_MOUNT}/EFI/Microsoft/Boot" ]]; then
    mkdir -p "${ESP_MOUNT}/EFI/Microsoft/Boot/drivers_ia32"
    cp "${PAYLOAD_DIR}/BOOTIA32.EFI"          "${ESP_MOUNT}/EFI/Microsoft/Boot/bootmgfw.efi"
    cp "${PAYLOAD_DIR}/drivers_ia32/ntfs.efi" "${ESP_MOUNT}/EFI/Microsoft/Boot/drivers_ia32/ntfs.efi"
    cp "${PAYLOAD_DIR}/freeldr.ini"           "${ESP_MOUNT}/EFI/Microsoft/Boot/freeldr.ini"
fi

dot_clean -m "${ESP_MOUNT}" 2>/dev/null || true
find "${ESP_MOUNT}/EFI" -name '._*' -delete 2>/dev/null || true
sync
echo "[OK] Installed Dual-Mode Standalone Quibble onto ${ESP_MOUNT}!"
