#!/usr/bin/env bash
# Cross-platform (macOS & Linux) safe USB flasher for Alpine-Slim 3.25 + FLWM + QEMU/KVM
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IMG_GZ="$SCRIPT_DIR/alpine-slim-flwm-computestick-x86_64.img.gz"

if [[ $EUID -ne 0 ]]; then
    echo "Please run with sudo:"
    echo "  sudo bash $0 [diskN | /dev/sdX]"
    exit 1
fi

if [[ ! -f "$IMG_GZ" ]]; then
    echo "ERROR: Image not found at $IMG_GZ (run 'bash $SCRIPT_DIR/build.sh' first)."
    exit 1
fi

OS="$(uname -s)"
TARGET_DISK="${1:-}"

if [[ "$OS" == "Darwin" ]]; then
    echo "=== External physical USB drives attached to this Mac ==="
    diskutil list external physical
    echo ""
    if [[ -z "$TARGET_DISK" ]]; then
        read -r -p "Enter target disk identifier (e.g. disk4 or /dev/disk4): " TARGET_DISK
    fi
    TARGET_DISK="/dev/${TARGET_DISK#/dev/}"
    RAW_DISK="${TARGET_DISK/\/dev\/disk/\/dev\/rdisk}"
    if ! diskutil info "$TARGET_DISK" | grep -qiE "Internal:[[:space:]]*No|Device Location:[[:space:]]*External"; then
        echo "CRITICAL SAFETY ABORT: $TARGET_DISK is not marked as an external drive!"
        exit 1
    fi
    diskutil list "$TARGET_DISK"
    echo ""
    read -r -p "Type YES (all caps) to ERASE $TARGET_DISK and write Alpine-Slim + FLWM + QEMU: " CONFIRM
    [[ "$CONFIRM" == "YES" ]] || { echo "Aborted."; exit 1; }
    diskutil unmountDisk force "$TARGET_DISK"
    echo "[*] Streaming $IMG_GZ -> $RAW_DISK ..."
    gzip -dc "$IMG_GZ" | dd of="$RAW_DISK" bs=4m status=progress
    sync
    diskutil eject "$TARGET_DISK" || diskutil unmountDisk "$TARGET_DISK" || true
else
    echo "=== Removable / USB block devices detected on Linux ==="
    lsblk -d -o NAME,SIZE,MODEL,TRAN,RM,TYPE
    echo ""
    if [[ -z "$TARGET_DISK" ]]; then
        read -r -p "Enter target USB block device (e.g. sdb or /dev/sdb): " TARGET_DISK
    fi
    TARGET_DISK="/dev/${TARGET_DISK#/dev/}"
    BNAME="$(basename "$TARGET_DISK")"
    TRAN="$(lsblk -dn -o TRAN "$TARGET_DISK" 2>/dev/null || true)"
    RM_FLAG="$(cat "/sys/block/$BNAME/removable" 2>/dev/null || echo 0)"
    if [[ "$TRAN" != "usb" && "$RM_FLAG" != "1" ]]; then
        echo "CRITICAL SAFETY ABORT: $TARGET_DISK is neither transport=usb nor removable=1!"
        exit 1
    fi
    lsblk "$TARGET_DISK"
    echo ""
    read -r -p "Type YES (all caps) to ERASE $TARGET_DISK and write Alpine-Slim + FLWM + QEMU: " CONFIRM
    [[ "$CONFIRM" == "YES" ]] || { echo "Aborted."; exit 1; }
    for mp in "$TARGET_DISK"?*; do
        [[ -b "$mp" ]] && umount -f "$mp" 2>/dev/null || true
    done
    echo "[*] Streaming $IMG_GZ -> $TARGET_DISK ..."
    gzip -dc "$IMG_GZ" | dd of="$TARGET_DISK" bs=4M conv=fsync status=progress
    sync
fi

echo ""
echo "======================================================================="
echo " DONE! Plug the USB drive into your Intel Compute Stick:"
echo "  - Boots in BOTH 'Windows 32-bit' AND 'Ubuntu 64-bit' BIOS modes!"
echo "  - Default login: stick / alpine (passwordless 'doas' enabled)"
echo "  - Start a VM:    start-vm <guest.iso|disk.qcow2>"
echo "  - Toggle 3D GL:  doas enable-3d  /  doas disable-3d"
echo "  - Install eMMC:  doas install-to-emmc"
echo "======================================================================="
