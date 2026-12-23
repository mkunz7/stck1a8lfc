#!/bin/sh
# ==============================================================================
# clean_emmc.sh (/usr/bin/clean-emmc, symlinked at /usr/bin/wipe-emmc)
#
# Safe, Hardware-Verified Internal 8 GB eMMC Cleaner / Wiper for XpLinux-3D
# Target: Intel Compute Stick STCK1A8LFC (Bay Trail Atom Z3735F, eMMC S10008)
#
# Completely removes all partitions, GPT/MBR tables, FAT32 UEFI ESP bootloaders,
# and exFAT/NTFS/ext4 data signatures from the soldered internal 8 GB eMMC
# (/dev/mmcblk0) while strictly protecting:
#   - Hardware eMMC boot & RPMB regions (mmcblk0boot0, mmcblk0boot1, mmcblk0rpmb)
#   - Removable microSD cards (/sys/block/mmcblk*/device/type == SD)
#   - External USB drives and the active boot disk (/mnt/usb, /mnt/esp)
#
# Usage:
#   clean-emmc                          # Interactive confirmation on auto-detected eMMC
#   clean-emmc --yes                    # Non-interactive fast wipe + hardware blkdiscard
#   clean-emmc --zero                   # Also write zeroes across every sector (with progress)
#   clean-emmc --target-disk /dev/vda   # Override target whole disk (e.g. QEMU test harness)
# ==============================================================================
set -eu

export PATH=/sbin:/usr/sbin:/bin:/usr/bin

AUTO_YES=0
ZERO_FILL=0
TARGET_DISK="${TARGET_DISK:-}"

while [ $# -gt 0 ]; do
    case "$1" in
        --yes|-y)
            AUTO_YES=1
            shift
            ;;
        --zero|-z)
            ZERO_FILL=1
            shift
            ;;
        --target-disk)
            TARGET_DISK="${2:?--target-disk requires a block device path}"
            shift 2
            ;;
        -h|--help)
            sed -n '2,21p' "$0"
            exit 0
            ;;
        *)
            echo "[!] Unknown option: $1 (try --help)" >&2
            exit 1
            ;;
    esac
done

if [ "$(id -u)" -ne 0 ]; then
    echo "[!] ERROR: clean-emmc must be run as root." >&2
    exit 1
fi

parent_disk() {
    case "$1" in
        /dev/mmcblk*p[0-9]*|/dev/nvme*n*p[0-9]*|/dev/loop*p[0-9]*)
            echo "${1%p[0-9]*}"
            ;;
        /dev/sd[a-z][0-9]*|/dev/vd[a-z][0-9]*|/dev/hd[a-z][0-9]*)
            echo "$1" | sed 's/[0-9]*$//'
            ;;
        *)
            echo "$1"
            ;;
    esac
}

# 1. Auto-detect soldered internal eMMC (/sys/block/mmcblk*/device/type == MMC)
detect_internal_emmc() {
    for sysb in /sys/block/mmcblk[0-9]; do
        [ -d "$sysb" ] || continue
        bname=$(basename "$sysb")
        case "$bname" in
            *boot*|*rpmb*) continue ;;
        esac
        mtype=$(cat "$sysb/device/type" 2>/dev/null || echo "")
        if [ "$mtype" = "MMC" ] && [ -b "/dev/$bname" ]; then
            echo "/dev/$bname"
            return 0
        fi
    done
    # Fallback only if sysfs device/type attribute is absent on older kernels (never match SD!)
    if [ -b /dev/mmcblk0 ] && [ ! -f /sys/block/mmcblk0/device/type ]; then
        echo "/dev/mmcblk0"
        return 0
    fi
    return 1
}

EXPLICIT_TARGET=0
if [ -n "$TARGET_DISK" ]; then
    EXPLICIT_TARGET=1
else
    TARGET_DISK=$(detect_internal_emmc || true)
fi

if [ -z "$TARGET_DISK" ] || [ ! -b "$TARGET_DISK" ]; then
    echo "========================================================================" >&2
    echo " [!] ERROR: Could not detect internal soldered eMMC (/dev/mmcblk0)!" >&2
    echo "     Ensure sdhci-acpi & mmc_block are loaded, or pass --target-disk." >&2
    echo "     Detected block devices:" >&2
    cat /proc/partitions >&2 || true
    echo "========================================================================" >&2
    exit 1
fi

case "$TARGET_DISK" in
    *boot0*|*boot1*|*rpmb*)
        echo "[!] CRITICAL SAFETY ABORT: Refusing to touch hardware eMMC boot/RPMB partition $TARGET_DISK!" >&2
        exit 1
        ;;
esac

DISK_BASENAME=$(basename "$TARGET_DISK")
if [ -f "/sys/class/block/$DISK_BASENAME/partition" ]; then
    SUGGEST_WHOLE=$(parent_disk "$TARGET_DISK")
    echo "[!] ERROR: $TARGET_DISK is a partition, not a whole disk (did you mean $SUGGEST_WHOLE?)." >&2
    exit 1
fi

if [ "$EXPLICIT_TARGET" -eq 0 ]; then
    DEV_TYPE_CHK=$(cat "/sys/block/$DISK_BASENAME/device/type" 2>/dev/null || echo "")
    if [ "$DEV_TYPE_CHK" = "SD" ]; then
        echo "[!] CRITICAL SAFETY ABORT: $TARGET_DISK is an SD card (type=SD), not soldered internal eMMC!" >&2
        exit 1
    fi
fi

# 2. Refuse to wipe if currently booted from $TARGET_DISK (/mnt/usb, /mnt/esp, or /run/boot_*)
BOOT_USB_DEV=$(awk '$2 == "/mnt/usb" {print $1; exit}' /proc/mounts 2>/dev/null || true)
BOOT_ESP_DEV=$(awk '$2 == "/mnt/esp" {print $1; exit}' /proc/mounts 2>/dev/null || true)
RUN_BOOT_DISK=$(cat /run/boot_disk 2>/dev/null | tr -d '\r\n ' || true)
RUN_BOOT_ESP=$(cat /run/boot_esp_dev 2>/dev/null | tr -d '\r\n ' || true)
RUN_BOOT_DATA=$(cat /run/boot_data_dev 2>/dev/null | tr -d '\r\n ' || true)

TARGET_REAL=$(readlink -f "$TARGET_DISK" 2>/dev/null || echo "$TARGET_DISK")
TARGET_REAL_BASE=$(basename "$TARGET_REAL")

for active_ref in "$BOOT_USB_DEV" "$BOOT_ESP_DEV" "$RUN_BOOT_DISK" "$RUN_BOOT_ESP" "$RUN_BOOT_DATA"; do
    [ -n "$active_ref" ] || continue
    active_real=$(readlink -f "$active_ref" 2>/dev/null || echo "$active_ref")
    active_parent=$(parent_disk "$active_real")
    if [ "$active_ref" = "$TARGET_DISK" ] || [ "$active_real" = "$TARGET_REAL" ] || \
       [ "$active_parent" = "$TARGET_DISK" ] || [ "$active_parent" = "$TARGET_REAL" ]; then
        echo "" >&2
        echo "============================================================================" >&2
        echo " [!] SAFETY REFUSAL: Cannot wipe $TARGET_DISK while booted from it!" >&2
        echo "     Active boot/data volume: $active_ref" >&2
        echo "     Boot from your XpLinux-3D USB drive first, then run clean-emmc." >&2
        echo "============================================================================" >&2
        exit 1
    fi
done

DISK_SECTORS=$(cat "/sys/block/$TARGET_REAL_BASE/size" 2>/dev/null || cat "/sys/block/$DISK_BASENAME/size" 2>/dev/null || blockdev --getsz "$TARGET_DISK" 2>/dev/null || echo 0)
if [ -z "$DISK_SECTORS" ] || [ "$DISK_SECTORS" -le 0 ]; then
    DISK_SECTORS=$(blockdev --getsz "$TARGET_DISK" 2>/dev/null || echo 0)
fi
if [ "$DISK_SECTORS" -le 0 ]; then
    echo "[!] ERROR: Could not determine sector count for $TARGET_DISK!" >&2
    exit 1
fi
DISK_MIB=$((DISK_SECTORS / 2048))
MMC_MODEL=$(cat "/sys/block/$TARGET_REAL_BASE/device/name" 2>/dev/null || cat "/sys/block/$TARGET_REAL_BASE/device/model" 2>/dev/null || echo "Internal Flash")
MMC_MODEL=$(printf '%s' "$MMC_MODEL" | sed 's/[[:space:]]*$//')
MMC_TYPE=$(cat "/sys/block/$TARGET_REAL_BASE/device/type" 2>/dev/null || echo "Disk")

list_child_partitions() {
    SEEN_PARTS=" "
    for sysp in "/sys/block/$TARGET_REAL_BASE/$TARGET_REAL_BASE"*; do
        [ -d "$sysp" ] || continue
        [ -f "$sysp/partition" ] || continue
        pb=$(basename "$sysp")
        case "$pb" in
            *boot*|*rpmb*) continue ;;
        esac
        if [ -b "/dev/$pb" ]; then
            SEEN_PARTS="${SEEN_PARTS}/dev/${pb} "
            echo "/dev/$pb"
        fi
    done
    for devp in "${TARGET_DISK}"p[0-9]* "${TARGET_DISK}"[0-9]*; do
        [ -b "$devp" ] || continue
        case "$devp" in
            *boot*|*rpmb*) continue ;;
        esac
        case "$SEEN_PARTS" in
            *" $devp "*) continue ;;
        esac
        SEEN_PARTS="${SEEN_PARTS}${devp} "
        echo "$devp"
    done
}

EXISTING_PARTS=$(list_child_partitions || true)
MODE_DESC="Fast wipe (partition tables + FS headers + hardware eMMC TRIM/blkdiscard)"
[ "$ZERO_FILL" -eq 1 ] && MODE_DESC="Full zero-fill (--zero: every sector overwritten with 0x00 + TRIM)"

echo ""
echo "============================================================================"
echo "  Intel Compute Stick (STCK1A8LFC) — Clean / Wipe Internal 8 GB eMMC"
echo "============================================================================"
echo "  Target Device  : $TARGET_DISK ($MMC_TYPE: ${MMC_MODEL:-Flash}, ${DISK_MIB} MiB)"
echo "  Active Boot    : ${RUN_BOOT_DISK:-${BOOT_USB_DEV:-external USB}} (untouched)"
echo "  Erase Mode     : $MODE_DESC"
if [ -b "/dev/${TARGET_REAL_BASE}boot0" ] || [ -b "/dev/${TARGET_REAL_BASE}rpmb" ]; then
    echo "  Protected HW   : ${TARGET_REAL_BASE}boot0 / boot1 / rpmb (never touched)"
fi
if [ -n "$EXISTING_PARTS" ]; then
    echo "  Partitions Found on $TARGET_DISK:"
    for p in $EXISTING_PARTS; do
        p_info=$(blkid "$p" 2>/dev/null | sed "s|^$p: ||" || true)
        p_sz_sec=$(cat "/sys/class/block/$(basename "$p")/size" 2>/dev/null || echo 0)
        echo "    - $p ($((p_sz_sec / 2048)) MiB) ${p_info}"
    done
else
    echo "  Partitions     : none currently present"
fi
echo "============================================================================"
echo ""
echo "  WARNING: ALL PARTITIONS, WINDOWS XP IMAGES, AND DATA ON $TARGET_DISK"
echo "           WILL BE PERMANENTLY ERASED AND CANNOT BE RECOVERED!"
echo ""

if [ "$AUTO_YES" -ne 1 ]; then
    printf "  Type YES (in all caps) to permanently wipe %s: " "$TARGET_DISK"
    read -r CONFIRM
    if [ "$CONFIRM" != "YES" ]; then
        echo "  [Aborted] $TARGET_DISK was NOT modified."
        exit 1
    fi
fi

zero_fill_progress() {
    zf_dst="$1"
    zf_sectors="$2"
    zf_total_mib=$((zf_sectors / 2048))
    zf_chunks_4m=$((zf_sectors / 8192))
    zf_rem_sectors=$((zf_sectors % 8192))

    : > /run/dd_wipe_prog.txt
    echo $((48 * 1048576)) > /proc/sys/vm/dirty_bytes 2>/dev/null || true
    echo $((16 * 1048576)) > /proc/sys/vm/dirty_background_bytes 2>/dev/null || true

    if [ "$zf_chunks_4m" -gt 0 ]; then
        dd if=/dev/zero of="$zf_dst" bs=4M count="$zf_chunks_4m" 2>/run/dd_wipe_prog.txt &
        zf_pid=$!
        zf_t0=$(date +%s)
        while kill -0 "$zf_pid" 2>/dev/null; do
            sleep 1
            kill -USR1 "$zf_pid" 2>/dev/null || true
            sleep 0.2
            zf_bytes=$(awk '/ bytes/ {b=$1} END {print b+0}' /run/dd_wipe_prog.txt 2>/dev/null)
            zf_mib=$((zf_bytes / 1048576))
            zf_pct=0
            [ "$zf_total_mib" -gt 0 ] && zf_pct=$((zf_mib * 100 / zf_total_mib))
            [ "$zf_pct" -gt 100 ] && zf_pct=100
            zf_el=$(( $(date +%s) - zf_t0 ))
            zf_rate=0
            [ "$zf_el" -gt 0 ] && zf_rate=$((zf_mib / zf_el))
            zf_eta=0
            [ "$zf_rate" -gt 0 ] && zf_eta=$(( (zf_total_mib - zf_mib) / zf_rate ))
            printf "\r      Zeroing: %5d / %5d MiB (%3d%%)  %3d MiB/s  ETA %4ds   " "$zf_mib" "$zf_total_mib" "$zf_pct" "$zf_rate" "$zf_eta"
        done
        zf_rc=0
        wait "$zf_pid" || zf_rc=$?
        if [ "$zf_rc" -ne 0 ]; then
            echo ""
            echo 0 > /proc/sys/vm/dirty_bytes 2>/dev/null || true
            echo 0 > /proc/sys/vm/dirty_background_bytes 2>/dev/null || true
            rm -f /run/dd_wipe_prog.txt
            return "$zf_rc"
        fi
    fi

    if [ "$zf_rem_sectors" -gt 0 ]; then
        dd if=/dev/zero of="$zf_dst" bs=512 seek=$((zf_chunks_4m * 8192)) count="$zf_rem_sectors" conv=fsync >/dev/null 2>&1
    fi
    printf "\r      Zeroing: %5d / %5d MiB (100%%) - flushing to flash...                    \n" "$zf_total_mib" "$zf_total_mib"
    sync
    echo 0 > /proc/sys/vm/dirty_bytes 2>/dev/null || true
    echo 0 > /proc/sys/vm/dirty_background_bytes 2>/dev/null || true
    rm -f /run/dd_wipe_prog.txt
    return 0
}

# Collect any existing partition PARTUUIDs so we can clean up stale XpLinux-3D UEFI NVRAM entries
OLD_PARTUUIDS=""
for p in $EXISTING_PARTS; do
    pu=$(blkid -o export "$p" 2>/dev/null | awk -F= '$1=="PARTUUID"{print tolower($2)}' || true)
    [ -n "$pu" ] && OLD_PARTUUIDS="$OLD_PARTUUIDS $pu"
done

# 3. Unmount and swapoff any active partitions or loop files backed by $TARGET_DISK
echo "[1/5] Unmounting any mounted partitions or swap on $TARGET_DISK..."
TARGET_MP_LIST=$(awk -v td="$TARGET_DISK" -v tr="$TARGET_REAL" '
    index($1, td) == 1 || index($1, tr) == 1 { print $2 }
' /proc/mounts 2>/dev/null || true)

for mp in $TARGET_MP_LIST; do
    [ -n "$mp" ] || continue
    # Deactivate swapfiles or loop devices backed by files on this mountpoint
    awk -v m="$mp/" 'index($1, m) == 1 {print $1}' /proc/swaps 2>/dev/null | while read -r swf; do
        [ -n "$swf" ] && swapoff "$swf" 2>/dev/null || true
    done
    for lsys in /sys/block/loop[0-9]*; do
        [ -f "$lsys/loop/backing_file" ] || continue
        bf=$(cat "$lsys/loop/backing_file" 2>/dev/null || echo "")
        case "$bf" in
            "$mp"/*)
                ldev="/dev/$(basename "$lsys")"
                swapoff "$ldev" 2>/dev/null || true
                umount -f "$ldev" 2>/dev/null || true
                losetup -d "$ldev" 2>/dev/null || true
                ;;
        esac
    done
    umount "$mp" 2>/dev/null || umount -f "$mp" 2>/dev/null || umount -l "$mp" 2>/dev/null || true
done

for p in $EXISTING_PARTS; do
    swapoff "$p" 2>/dev/null || true
    umount "$p" 2>/dev/null || umount -f "$p" 2>/dev/null || umount -l "$p" 2>/dev/null || true
done

STILL_MOUNTED=$(awk -v td="$TARGET_DISK" -v tr="$TARGET_REAL" '
    (index($1, td) == 1 || index($1, tr) == 1) && $1 !~ /(boot0|boot1|rpmb)/ { print $1 " on " $2 }
' /proc/mounts 2>/dev/null || true)
if [ -n "$STILL_MOUNTED" ]; then
    echo "[!] ERROR: Could not unmount active filesystem(s) on $TARGET_DISK:" >&2
    echo "    $STILL_MOUNTED" >&2
    exit 1
fi

# 4. Erase filesystem superblocks & headers inside each child partition BEFORE deleting GPT
echo "[2/5] Wiping filesystem signatures on child partitions..."
for p in $EXISTING_PARTS; do
    [ -b "$p" ] || continue
    if command -v wipefs >/dev/null 2>&1; then
        wipefs -a "$p" >/dev/null 2>&1 || true
    fi
    p_sec=$(cat "/sys/class/block/$(basename "$p")/size" 2>/dev/null || blockdev --getsz "$p" 2>/dev/null || echo 0)
    if [ "$p_sec" -gt 0 ]; then
        head_sec=8192
        [ "$p_sec" -lt "$head_sec" ] && head_sec="$p_sec"
        dd if=/dev/zero of="$p" bs=512 count="$head_sec" conv=fsync >/dev/null 2>&1 || true
        if [ "$p_sec" -gt 10240 ]; then
            dd if=/dev/zero of="$p" bs=512 seek=$((p_sec - 2048)) count=2048 conv=fsync >/dev/null 2>&1 || true
        fi
    fi
    echo "      Cleared signatures & superblocks on $p"
done

# 5. Erase whole-disk GPT / backup GPT / MBR partition tables (first & last 16 MiB)
echo "[3/5] Erasing GPT/MBR partition tables & primary/backup metadata on $TARGET_DISK..."
if command -v wipefs >/dev/null 2>&1; then
    wipefs -a "$TARGET_DISK" >/dev/null 2>&1 || true
fi
if command -v sgdisk >/dev/null 2>&1; then
    sgdisk --zap-all "$TARGET_DISK" >/dev/null 2>&1 || true
fi

if [ "$DISK_SECTORS" -le 65536 ]; then
    dd if=/dev/zero of="$TARGET_DISK" bs=512 count="$DISK_SECTORS" conv=fsync >/dev/null 2>&1
else
    # First 16 MiB (MBR, primary GPT, LBA 2048 ESP header) + exact final 16 MiB (backup GPT at final LBA)
    dd if=/dev/zero of="$TARGET_DISK" bs=1M count=16 conv=fsync >/dev/null 2>&1
    dd if=/dev/zero of="$TARGET_DISK" bs=512 seek=$((DISK_SECTORS - 32768)) count=32768 conv=fsync >/dev/null 2>&1
fi

# 6. Issue hardware TRIM/discard (blkdiscard) and optional full zero-fill
if [ "$ZERO_FILL" -eq 1 ]; then
    echo "[4/5] Running full zero-fill pass across $TARGET_DISK (${DISK_MIB} MiB)..."
    if command -v blkdiscard >/dev/null 2>&1 && blkdiscard "$TARGET_DISK" 2>/dev/null; then
        echo "      Hardware eMMC TRIM/discard completed prior to zero-fill."
    fi
    zero_fill_progress "$TARGET_DISK" "$DISK_SECTORS"
else
    echo "[4/5] Issuing hardware eMMC TRIM / discard across $TARGET_DISK..."
    if command -v blkdiscard >/dev/null 2>&1 && blkdiscard "$TARGET_DISK" 2>/dev/null; then
        echo "      Hardware TRIM/discard (blkdiscard) completed across ${DISK_MIB} MiB."
    else
        echo "      Controller does not advertise blkdiscard; partition tables & FS headers are zeroed."
    fi
fi

# 7. Refresh kernel partition table, clean up stale XpLinux-3D UEFI boot entry, and verify
echo "[5/5] Refreshing kernel partition table & verifying clean state..."
if command -v partx >/dev/null 2>&1; then
    partx -d "$TARGET_DISK" 2>/dev/null || true
fi
blockdev --rereadpt "$TARGET_DISK" 2>/dev/null || partprobe "$TARGET_DISK" 2>/dev/null || true

for p in $EXISTING_PARTS "${TARGET_DISK}"p[0-9]* "${TARGET_DISK}"[0-9]*; do
    case "$p" in
        *boot*|*rpmb*|*\**) continue ;;
    esac
    pbase=$(basename "$p")
    if [ ! -e "/sys/class/block/$pbase" ] && [ -b "$p" ]; then
        rm -f "$p" 2>/dev/null || true
    fi
done

if [ -n "$OLD_PARTUUIDS" ] && command -v efibootmgr >/dev/null 2>&1 && [ -d /sys/firmware/efi/efivars ]; then
    for pu in $OLD_PARTUUIDS; do
        efibootmgr -v 2>/dev/null | awk -v uuid="$pu" '
            /^Boot[0-9A-Fa-f]{4}/ && /XpLinux-3D/ && tolower($0) ~ uuid {
                sub(/^Boot/, "", $1); sub(/\*.*/, "", $1); print $1
            }
        ' | while read -r bnum; do
            [ -n "$bnum" ] && efibootmgr -b "$bnum" -B >/dev/null 2>&1 || true
        done
    done
fi

sync

REMAINING_PARTS=$(list_child_partitions || true)
REMAINING_SIG=$(blkid "$TARGET_DISK" 2>/dev/null || true)
if [ -n "$REMAINING_PARTS" ] || [ -n "$REMAINING_SIG" ]; then
    echo "[!] ERROR: Verification failed — residual partitions or signatures remain on $TARGET_DISK!" >&2
    [ -n "$REMAINING_PARTS" ] && echo "    Remaining partitions: $REMAINING_PARTS" >&2
    [ -n "$REMAINING_SIG" ]   && echo "    Remaining blkid     : $REMAINING_SIG" >&2
    exit 1
fi

echo ""
echo "============================================================================"
echo "  [SUCCESS] Internal eMMC ($TARGET_DISK, ${DISK_MIB} MiB) is completely clean!"
echo "============================================================================"
echo "  * All partitions, UEFI bootloaders, and filesystem signatures are erased."
echo "  * UEFI will no longer detect or boot any stale OS from $TARGET_DISK."
echo "  * Run 'install-to-emmc' anytime if you want a fresh eMMC installation."
echo "============================================================================"
exit 0
