#!/usr/bin/env bash
# Cross-platform (macOS & Linux) safe USB flasher for Debian 13 + Fluxbox + 3D
# Automatically relocates the backup GPT header to the physical end of the target USB drive
# after streaming the compressed image so both AMI Aptio UEFI and macOS diskutil validate 100%.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IMG_GZ="$SCRIPT_DIR/debian-fluxbox-computestick-x86_64.img.gz"

if [[ $EUID -ne 0 ]]; then
    echo "Please run with sudo:"
    echo "  sudo bash $0 [diskN | /dev/sdX] [--yes]"
    exit 1
fi

if [[ ! -f "$IMG_GZ" ]]; then
    echo "ERROR: Image not found at $IMG_GZ (run 'bash $SCRIPT_DIR/build.sh' first)."
    exit 1
fi

AUTO_YES=0
TARGET_DISK=""
for arg in "$@"; do
    case "$arg" in
        --yes|-y) AUTO_YES=1 ;;
        *)        [[ -z "$TARGET_DISK" ]] && TARGET_DISK="$arg" ;;
    esac
done

fix_gpt_backup_to_disk_end() {
    local dev="$1"
    local total_bytes="${2:-0}"
    if ! command -v python3 >/dev/null 2>&1; then
        return 0
    fi
    python3 - "$dev" "$total_bytes" <<'PYEOF'
import os, struct, sys, zlib

dev = sys.argv[1]
total_bytes = int(sys.argv[2])

with open(dev, "r+b", buffering=0) as f:
    if total_bytes <= 0:
        try:
            total_bytes = f.seek(0, os.SEEK_END)
        except Exception:
            total_bytes = 0
    if total_bytes < 4 * 1024 * 1024:
        sys.exit(0)

    total_lbas = total_bytes // 512
    new_alt_lba = total_lbas - 1

    f.seek(512)
    hdr = bytearray(f.read(512))
    if hdr[:8] != b"EFI PART":
        sys.exit(0)

    hdr_size = struct.unpack_from("<I", hdr, 12)[0]
    cur_lba, old_alt_lba, first_usable, old_last_usable = struct.unpack_from("<QQQQ", hdr, 24)
    part_lba, num_parts, part_sz, parts_crc = struct.unpack_from("<QIII", hdr, 72)

    if old_alt_lba == new_alt_lba:
        sys.exit(0)

    entries_bytes = num_parts * part_sz
    entries_sectors = (entries_bytes + 511) // 512
    new_backup_entries_lba = new_alt_lba - entries_sectors
    new_last_usable = new_backup_entries_lba - 1

    f.seek(part_lba * 512)
    entries_data = bytearray(f.read(entries_sectors * 512))
    if (zlib.crc32(bytes(entries_data[:entries_bytes])) & 0xFFFFFFFF) != parts_crc:
        print("[!] GPT partition array CRC mismatch; leaving GPT untouched", file=sys.stderr)
        sys.exit(0)

    # Also expand Partition 2 (index 1, DEBIAN_ROOT) to new_last_usable
    p2_off = 1 * part_sz
    p2_start, p2_end = struct.unpack_from("<QQ", entries_data, p2_off + 32)
    if p2_start > 0 and p2_end < new_last_usable:
        struct.pack_into("<Q", entries_data, p2_off + 40, new_last_usable)
        parts_crc = zlib.crc32(bytes(entries_data[:entries_bytes])) & 0xFFFFFFFF

    # Update Primary GPT Header at LBA 1
    struct.pack_into("<Q", hdr, 32, new_alt_lba)
    struct.pack_into("<Q", hdr, 48, new_last_usable)
    struct.pack_into("<I", hdr, 88, parts_crc)
    struct.pack_into("<I", hdr, 16, 0)
    struct.pack_into("<I", hdr, 16, zlib.crc32(bytes(hdr[:hdr_size])) & 0xFFFFFFFF)
    f.seek(part_lba * 512)
    f.write(bytes(entries_data))
    f.seek(512)
    f.write(bytes(hdr))

    # Write Backup Partition Array + Backup GPT Header at physical end of USB disk
    bhdr = bytearray(hdr)
    struct.pack_into("<Q", bhdr, 24, new_alt_lba)
    struct.pack_into("<Q", bhdr, 32, 1)
    struct.pack_into("<Q", bhdr, 72, new_backup_entries_lba)
    struct.pack_into("<I", bhdr, 16, 0)
    struct.pack_into("<I", bhdr, 16, zlib.crc32(bytes(bhdr[:hdr_size])) & 0xFFFFFFFF)

    f.seek(new_backup_entries_lba * 512)
    f.write(bytes(entries_data))
    f.seek(new_alt_lba * 512)
    f.write(bytes(bhdr))

    # Clear old mid-disk backup GPT header LBA so no firmware scans stale metadata
    if old_alt_lba < new_backup_entries_lba:
        f.seek(old_alt_lba * 512)
        f.write(b"\x00" * 512)

    # Update Protective MBR 0xEE span at LBA 0
    f.seek(0)
    mbr = bytearray(f.read(512))
    if mbr[446 + 4] == 0xEE:
        mbr[446 + 5 : 446 + 8] = b"\xff\xff\xff"
        struct.pack_into("<I", mbr, 446 + 12, min(total_lbas - 1, 0xFFFFFFFF))
        f.seek(0)
        f.write(bytes(mbr))

    print(f"[*] Relocated backup GPT header LBA {old_alt_lba} -> {new_alt_lba} ({total_bytes // (1024*1024)} MiB full disk)")
PYEOF
}

OS="$(uname -s)"

if [[ "$OS" == "Darwin" ]]; then
    echo "=== External physical USB drives attached to this Mac ==="
    diskutil list external physical
    echo ""
    if [[ -z "$TARGET_DISK" ]]; then
        read -r -p "Enter target disk identifier (e.g. disk4 or /dev/disk4): " TARGET_DISK
    fi
    TARGET_DISK="/dev/${TARGET_DISK#/dev/}"
    case "$TARGET_DISK" in
        /dev/disk0|/dev/disk1|/dev/disk2|/dev/disk3|/dev/disk0s*|/dev/disk3s*)
            echo "CRITICAL SAFETY ABORT: Refusing to touch internal system disk $TARGET_DISK!"
            exit 1
            ;;
    esac
    RAW_DISK="${TARGET_DISK/\/dev\/disk/\/dev\/rdisk}"
    if ! diskutil info "$TARGET_DISK" | grep -qiE "Internal:[[:space:]]*No|Device Location:[[:space:]]*External"; then
        echo "CRITICAL SAFETY ABORT: $TARGET_DISK is not marked as an external drive!"
        exit 1
    fi
    DISK_BYTES="$(diskutil info -plist "$TARGET_DISK" | python3 -c 'import plistlib,sys; p=plistlib.loads(sys.stdin.buffer.read()); print(p.get("TotalSize", p.get("Size", 0)))' 2>/dev/null || echo 0)"
    diskutil list "$TARGET_DISK"
    echo ""
    if [[ "$AUTO_YES" -ne 1 ]]; then
        read -r -p "Type YES (all caps) to ERASE $TARGET_DISK and write Debian 13 + Fluxbox + 3D: " CONFIRM
        [[ "$CONFIRM" == "YES" ]] || { echo "Aborted."; exit 1; }
    fi
    diskutil unmountDisk force "$TARGET_DISK"
    echo "[*] Streaming $IMG_GZ -> $RAW_DISK (1 MiB blocks)..."
    gzip -dc "$IMG_GZ" | dd of="$RAW_DISK" bs=1m status=progress
    sync
    diskutil unmountDisk force "$TARGET_DISK" >/dev/null 2>&1 || true

    echo "[*] Verifying written image on $RAW_DISK against $IMG_GZ..."
    python3 - "$IMG_GZ" "$RAW_DISK" <<'PYEOF'
import gzip, hashlib, sys

gz_path, dev_path = sys.argv[1], sys.argv[2]
h_src = hashlib.sha256()
total = 0
with gzip.open(gz_path, "rb") as f:
    while True:
        buf = f.read(1024 * 1024)
        if not buf:
            break
        h_src.update(buf)
        total += len(buf)

h_dst = hashlib.sha256()
rem = total
with open(dev_path, "rb", buffering=0) as d:
    while rem > 0:
        chunk = d.read(min(1024 * 1024, rem))
        if not chunk:
            break
        h_dst.update(chunk)
        rem -= len(chunk)

if h_src.hexdigest() != h_dst.hexdigest() or rem != 0:
    print(f"ERROR: USB readback verification FAILED! (src={h_src.hexdigest()}, usb={h_dst.hexdigest()}, rem={rem})", file=sys.stderr)
    print("       Your USB stick may have bad flash blocks or dropped writes.", file=sys.stderr)
    sys.exit(1)
print(f"[OK] Verified {total // (1024*1024)} MiB written cleanly (SHA-256 {h_dst.hexdigest()[:16]}...)")
PYEOF

    fix_gpt_backup_to_disk_end "$RAW_DISK" "$DISK_BYTES"
    sync

    # Force macOS kernel to re-read the expanded Partition 2 size before resize2fs
    diskutil unmountDisk force "$TARGET_DISK" >/dev/null 2>&1 || true
    E2FSCK=""
    RESIZE2FS=""
    for d in /opt/homebrew/opt/e2fsprogs/sbin /usr/local/opt/e2fsprogs/sbin /opt/homebrew/sbin /usr/local/sbin; do
        [ -x "$d/e2fsck" ]    && E2FSCK="$d/e2fsck"
        [ -x "$d/resize2fs" ] && RESIZE2FS="$d/resize2fs"
    done
    if [[ -n "$E2FSCK" && -n "$RESIZE2FS" ]]; then
        echo "[*] Expanding ext4 root filesystem (${TARGET_DISK}s2) to 100% of disk..."
        # Refresh macOS IOKit GPT partition map if needed and pass explicit 4K-block count to resize2fs
        P2_BLOCKS_4K="$(python3 - "$RAW_DISK" <<'PYEOF'
import struct, sys
with open(sys.argv[1], "rb", buffering=0) as f:
    f.seek(512)
    hdr = f.read(512)
    part_lba, num_parts, part_sz = struct.unpack_from("<QII", hdr, 72)
    f.seek(part_lba * 512)
    sec = f.read(512)
    p2 = sec[part_sz : part_sz * 2]
    s, e = struct.unpack_from("<QQ", p2, 32)
    print(((e - s + 1) * 512) // 4096)
PYEOF
)"
        "$E2FSCK" -f -p "${TARGET_DISK}s2" || true
        "$RESIZE2FS" -f "${TARGET_DISK}s2" "$P2_BLOCKS_4K" || "$RESIZE2FS" "${TARGET_DISK}s2" || echo "[note] Run 'sudo expand-rootfs' on first boot if macOS cached old P2 size."
    else
        echo "[note] Install Homebrew e2fsprogs ('brew install e2fsprogs') to auto-expand ext4 on Mac, or run 'sudo expand-rootfs' after boot."
    fi

    diskutil verifyDisk "$TARGET_DISK" || true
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
    DISK_BYTES="$(blockdev --getsize64 "$TARGET_DISK" 2>/dev/null || echo 0)"
    lsblk "$TARGET_DISK"
    echo ""
    if [[ "$AUTO_YES" -ne 1 ]]; then
        read -r -p "Type YES (all caps) to ERASE $TARGET_DISK and write Debian 13 + Fluxbox + 3D: " CONFIRM
        [[ "$CONFIRM" == "YES" ]] || { echo "Aborted."; exit 1; }
    fi
    for mp in "$TARGET_DISK"?*; do
        [[ -b "$mp" ]] && umount -f "$mp" 2>/dev/null || true
    done
    echo "[*] Streaming $IMG_GZ -> $TARGET_DISK ..."
    gzip -dc "$IMG_GZ" | dd of="$TARGET_DISK" bs=4M conv=fsync status=progress
    if command -v sgdisk >/dev/null 2>&1; then
        sgdisk -e "$TARGET_DISK" >/dev/null 2>&1 || true
        P2_START="$(cat "/sys/block/${BNAME}/${BNAME}2/start" 2>/dev/null || cat "/sys/block/${BNAME}/${BNAME}p2/start" 2>/dev/null || echo 411648)"
        sgdisk -d 2 -n "2:${P2_START}:0" -t 2:8300 -c 2:DEBIAN_ROOT "$TARGET_DISK" >/dev/null 2>&1 || fix_gpt_backup_to_disk_end "$TARGET_DISK" "$DISK_BYTES"
    else
        fix_gpt_backup_to_disk_end "$TARGET_DISK" "$DISK_BYTES"
    fi
    partprobe "$TARGET_DISK" 2>/dev/null || true
    sleep 1
    P2_DEV="${TARGET_DISK}2"
    [ -b "${TARGET_DISK}p2" ] && P2_DEV="${TARGET_DISK}p2"
    if [[ -b "$P2_DEV" ]] && command -v resize2fs >/dev/null 2>&1; then
        e2fsck -f -p "$P2_DEV" || true
        resize2fs "$P2_DEV" || true
    fi
    sync
fi

echo ""
echo "======================================================================="
echo " DONE! Plug the USB drive into your Intel Compute Stick:"
echo "  - Boots in BOTH 'Windows 32-bit' AND 'Ubuntu 64-bit' BIOS modes!"
echo "  - Default login: stick / debian (passwordless 'sudo' enabled)"
echo "  - App launcher:  Super+Space or Alt+Space (Rofi)"
echo "  - Browser / 3D:  falkon (Intel Gen7 Mesa 3D enabled by default)"
echo "  - Wi-Fi setup:   sudo connect-wifi"
echo "  - Install eMMC:  sudo install-to-emmc"
echo "======================================================================="
