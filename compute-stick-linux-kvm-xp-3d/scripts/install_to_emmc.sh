#!/bin/sh
# ==============================================================================
# install_to_emmc.sh (/usr/bin/install-to-emmc)
#
# Safe, Hardware-Verified Internal 8 GB eMMC Installer for XpLinux-3D
# Target: Intel Compute Stick STCK1A8LFC (Bay Trail Atom Z3735F, eMMC S10008)
#
# Installs the entire standalone XpLinux-3D appliance + Windows XP SP3 disk +
# Wi-Fi config onto the soldered 8 GB eMMC (/dev/mmcblk0, ~7.28 GiB usable):
#
#   * Partition 1 (256 MiB FAT32 ESP, label XP3D_EFI):
#       - \EFI\BOOT\BOOTX64.EFI + \EFI\ubuntu\shimx64.efi + grubx64.efi (64-bit UEFI)
#       - \EFI\BOOT\BOOTIA32.EFI + \EFI\Microsoft\Boot\bootmgfw.efi (32-bit UEFI)
#       - \EFI\LINUX3D\XPLINUX3D.EFI (+ vmlinuz & initrd.img for 32-bit mixed-mode)
#       - \EFI\XPVTX\XpVtx.efi (optional bare-metal VT-x fallback if present)
#       - \wifi.txt (editable Wi-Fi SSID/PSK & RAM_MB config)
#
#   * Partition 2 (Remaining ~7.03 GiB exFAT, label XP3D_DATA):
#       - \EFI\LINUX3D\xplinux3d.sqfs (Stage-2 3D KVM + Mesa Crocus + qemu-3dfx)
#       - \winxp.img (2.5 GiB Windows XP SP3, expandable up to ~6.0 GiB — no 4 GiB cap!)
#       - \xpswap.bin (384 MiB emergency overflow swapfile; RAM zram0 handles primary swap)
#       - \wifi.txt (mirror copy)
#
# Usage:
#   install-to-emmc                          # Interactive confirmation on auto-detected eMMC
#   install-to-emmc --yes                    # Non-interactive install to internal eMMC
#   install-to-emmc --update                 # Replace winxp.img / xplinux3d.sqfs / EFI files on an existing install
#                                            #   (no repartitioning; also used automatically when booted FROM the eMMC)
#   install-to-emmc --keep-image             # Update only the appliance (sqfs/EFI); keep the installed winxp.img
#   install-to-emmc --target-disk /dev/vdb   # Override target disk (e.g. QEMU test harness)
# ==============================================================================
set -eu

export PATH=/sbin:/usr/sbin:/bin:/usr/bin

AUTO_YES=0
UPDATE_MODE=0
KEEP_IMAGE=0
TARGET_DISK="${TARGET_DISK:-}"
SRC_DATA="${SRC_DATA:-/mnt/usb}"
SRC_ESP="${SRC_ESP:-/mnt/esp}"
SWAP_MB="${EMMC_SWAP_MB:-384}"

while [ $# -gt 0 ]; do
    case "$1" in
        --yes|-y)
            AUTO_YES=1
            shift
            ;;
        --update|-u)
            UPDATE_MODE=1
            shift
            ;;
        --keep-image)
            UPDATE_MODE=1
            KEEP_IMAGE=1
            shift
            ;;
        --target-disk)
            TARGET_DISK="$2"
            shift 2
            ;;
        --src)
            SRC_DATA="$2"
            shift 2
            ;;
        --swap-mb)
            SWAP_MB="$2"
            shift 2
            ;;
        -h|--help)
            sed -n '2,28p' "$0"
            exit 0
            ;;
        *)
            echo "[!] Unknown option: $1 (try --help)" >&2
            exit 1
            ;;
    esac
done

if [ "$(id -u)" -ne 0 ]; then
    echo "[!] ERROR: install-to-emmc must be run as root." >&2
    exit 1
fi

# 1. Auto-detect soldered eMMC (/sys/block/mmcblk*/device/type == MMC)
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
    # Fallback if sysfs type attribute is absent on older kernels
    if [ -b /dev/mmcblk0 ]; then
        mtype=$(cat /sys/block/mmcblk0/device/type 2>/dev/null || echo "MMC")
        if [ "$mtype" != "SD" ]; then
            echo "/dev/mmcblk0"
            return 0
        fi
    fi
    return 1
}

if [ -z "$TARGET_DISK" ]; then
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
    *boot0|*boot1|*rpmb)
        echo "[!] CRITICAL SAFETY ABORT: Refusing to write to hardware eMMC boot/RPMB partition $TARGET_DISK!" >&2
        exit 1
        ;;
esac

# 2. Verify we are NOT overwriting our active source USB boot volume!
SRC_DEV=$(awk -v mp="$SRC_DATA" '$2 == mp {print $1; exit}' /proc/mounts 2>/dev/null || true)
ESP_DEV=$(awk -v mp="$SRC_ESP"  '$2 == mp {print $1; exit}' /proc/mounts 2>/dev/null || true)
BOOTED_FROM_TARGET=0
for active_dev in "$SRC_DEV" "$ESP_DEV"; do
    case "$active_dev" in
        "${TARGET_DISK}"*) BOOTED_FROM_TARGET=1 ;;
    esac
done
if [ "$BOOTED_FROM_TARGET" -eq 1 ] && [ "$UPDATE_MODE" -eq 0 ]; then
    echo ""
    echo "  [i] You booted from the internal eMMC ($TARGET_DISK), so it cannot be re-partitioned while running."
    echo "      Switching to UPDATE mode: it replaces winxp.img / xplinux3d.sqfs / EFI files from a USB drive"
    echo "      that contains them (no repartitioning). For a full wipe + reinstall, boot from the USB drive."
    UPDATE_MODE=1
fi

# Copy SRC -> DST with a real progress display (busybox dd prints its byte count on SIGUSR1; reading the
# destination size is useless on exFAT while data is still in the page cache).
copy_progress() {
    cp_src="$1"; cp_dst="$2"; cp_total_mib="$3"
    : > /run/dd_prog.txt
    # Small dirty-page limits so writes are throttled to the real eMMC speed and the progress bar is honest
    echo $((48 * 1048576)) > /proc/sys/vm/dirty_bytes 2>/dev/null || true
    echo $((16 * 1048576)) > /proc/sys/vm/dirty_background_bytes 2>/dev/null || true
    dd if="$cp_src" of="$cp_dst" bs=4M 2>/run/dd_prog.txt &
    cp_pid=$!
    cp_t0=$(date +%s)
    while kill -0 "$cp_pid" 2>/dev/null; do
        sleep 1
        kill -USR1 "$cp_pid" 2>/dev/null || true
        sleep 0.2
        cp_bytes=$(awk '/ bytes/ {b=$1} END {print b+0}' /run/dd_prog.txt 2>/dev/null)
        cp_mib=$((cp_bytes / 1048576))
        cp_pct=0
        [ "$cp_total_mib" -gt 0 ] && cp_pct=$((cp_mib * 100 / cp_total_mib))
        [ "$cp_pct" -gt 100 ] && cp_pct=100
        cp_el=$(( $(date +%s) - cp_t0 ))
        cp_rate=0
        [ "$cp_el" -gt 0 ] && cp_rate=$((cp_mib / cp_el))
        cp_eta=0
        [ "$cp_rate" -gt 0 ] && cp_eta=$(( (cp_total_mib - cp_mib) / cp_rate ))
        printf "\r      Copying: %5d / %5d MiB (%3d%%)  %3d MiB/s  ETA %4ds   " "$cp_mib" "$cp_total_mib" "$cp_pct" "$cp_rate" "$cp_eta"
    done
    cp_rc=0
    wait "$cp_pid" || cp_rc=$?
    printf "\r      Copying: %5d / %5d MiB (100%%) - flushing to flash...                    \n" "$cp_total_mib" "$cp_total_mib"
    sync
    echo 0 > /proc/sys/vm/dirty_bytes 2>/dev/null || true
    echo 0 > /proc/sys/vm/dirty_background_bytes 2>/dev/null || true
    return "$cp_rc"
}

stop_xp_vm() {
    mkdir -p /run
    touch /run/emmc_install_active /run/emmc_install_hold
    if pidof qemu-system-i386 >/dev/null 2>&1; then
        echo "[*] Active Windows XP VM detected - shutting down cleanly so winxp.img NTFS is consistent..."
        if [ -x /usr/bin/xp3d_hotkeyd ] && [ -S /run/qmp.sock ]; then
            /usr/bin/xp3d_hotkeyd --qmp-powerdown /run/qmp.sock >/dev/null 2>&1 || true
        fi
        for _w in $(seq 1 30); do
            pidof qemu-system-i386 >/dev/null 2>&1 || break
            sleep 0.5
        done
        if pidof qemu-system-i386 >/dev/null 2>&1; then
            if [ -x /usr/bin/xp3d_hotkeyd ] && [ -S /run/qmp.sock ]; then
                /usr/bin/xp3d_hotkeyd --qmp-quit /run/qmp.sock >/dev/null 2>&1 || true
                sleep 1
            fi
            killall qemu-system-i386 2>/dev/null || true
            sleep 1
        fi
        sync
    fi
}

mount_any() {
    # mount_any DEV MOUNTPOINT [ro|rw]
    ma_mode="${3:-ro}"
    mkdir -p "$2"
    mount -o "$ma_mode",noatime -t exfat "$1" "$2" 2>/dev/null || \
    mount -o "$ma_mode",noatime -t vfat  "$1" "$2" 2>/dev/null || \
    mount -o "$ma_mode",noatime "$1" "$2" 2>/dev/null
}

# ============================================================================
# UPDATE MODE: replace winxp.img / xplinux3d.sqfs / EFI files on an installed eMMC without repartitioning
# ============================================================================
if [ "$UPDATE_MODE" -eq 1 ]; then
    case "$TARGET_DISK" in
        *mmcblk*|*nvme*|*loop*) T1="${TARGET_DISK}p1"; T2="${TARGET_DISK}p2" ;;
        *)                      T1="${TARGET_DISK}1";  T2="${TARGET_DISK}2"  ;;
    esac
    if [ ! -b "$T1" ] || [ ! -b "$T2" ]; then
        echo "[!] $TARGET_DISK has no XP3D_EFI / XP3D_DATA partitions yet - do a full install first (boot from the USB drive)." >&2
        exit 1
    fi

    UPD_MOUNTS=""
    upd_cleanup() {
        sync
        for m in $UPD_MOUNTS; do umount "$m" 2>/dev/null || true; done
        rm -f /run/emmc_install_active 2>/dev/null || true
    }
    trap upd_cleanup EXIT INT TERM

    # Target partitions: reuse the live mounts when booted from the eMMC, otherwise mount them
    if [ "$BOOTED_FROM_TARGET" -eq 1 ]; then
        U_ESP=/mnt/esp; U_DATA=/mnt/usb
        mount -o remount,rw "$U_DATA" 2>/dev/null || true
        mountpoint -q "$U_ESP" 2>/dev/null && mount -o remount,rw "$U_ESP" 2>/dev/null || true
    else
        U_ESP=/run/upd_t_esp; U_DATA=/run/upd_t_data
        if mount_any "$T1" "$U_ESP" rw; then UPD_MOUNTS="$UPD_MOUNTS $U_ESP"; fi
        if mount_any "$T2" "$U_DATA" rw; then UPD_MOUNTS="$UPD_MOUNTS $U_DATA"; fi
    fi

    # Source volumes: the current boot volume (USB boot), or any external disk that carries XpLinux-3D
    S_DATA=""; S_ESP=""; S_DISK=""
    if [ "$BOOTED_FROM_TARGET" -eq 0 ]; then
        S_DATA="$SRC_DATA"
        if mountpoint -q "$SRC_ESP" 2>/dev/null; then
            S_ESP="$SRC_ESP"
        else
            S_ESP="$SRC_DATA"
        fi
    else
        n=0
        for dev in /dev/sd[a-z][1-9]* /dev/sd[a-z] /dev/vd[a-z][1-9]* /dev/vd[a-z]; do
            [ -b "$dev" ] || continue
            case "$dev" in "${TARGET_DISK}"*) continue ;; esac
            grep -q "^$dev " /proc/mounts 2>/dev/null && continue
            dev_parent=$(parent_disk "$dev")
            [ -n "$S_DISK" ] && [ "$dev_parent" != "$S_DISK" ] && continue
            n=$((n + 1))
            mp="/run/upd_src$n"
            if mount_any "$dev" "$mp" ro; then
                UPD_MOUNTS="$UPD_MOUNTS $mp"
                HAS_XP_ESP=0
                HAS_XP_DATA=0
                [ -f "$mp/EFI/LINUX3D/XPLINUX3D.EFI" ] && HAS_XP_ESP=1
                if [ -n "$(find "$mp" -maxdepth 1 -iname winxp.img 2>/dev/null | head -n 1)" ] || \
                   [ -f "$mp/EFI/LINUX3D/xplinux3d.sqfs" ]; then
                    HAS_XP_DATA=1
                fi
                if [ "$HAS_XP_ESP" -eq 1 ] || [ "$HAS_XP_DATA" -eq 1 ]; then
                    [ -n "$S_DISK" ] || S_DISK="$dev_parent"
                    [ -z "$S_ESP" ]  && [ "$HAS_XP_ESP" -eq 1 ]  && S_ESP="$mp"
                    [ -z "$S_DATA" ] && [ "$HAS_XP_DATA" -eq 1 ] && S_DATA="$mp"
                fi
            else
                rmdir "$mp" 2>/dev/null || true
            fi
        done
        [ -n "$S_ESP" ]  || S_ESP="$S_DATA"
        [ -n "$S_DATA" ] || S_DATA="$S_ESP"
    fi

    U_IMG=""; U_SQFS=""; U_ISO=""
    [ -n "$S_DATA" ] && U_IMG=$(find "$S_DATA" -maxdepth 1 -iname winxp.img 2>/dev/null | head -n 1)
    for base in "$S_DATA" "$S_ESP"; do
        [ -n "$base" ] || continue
        if [ -z "$U_SQFS" ] && [ -f "$base/EFI/LINUX3D/xplinux3d.sqfs" ]; then U_SQFS="$base/EFI/LINUX3D/xplinux3d.sqfs"; fi
        if [ -z "$U_ISO" ]  && [ -f "$base/xp_3dfx_drivers.iso" ];        then U_ISO="$base/xp_3dfx_drivers.iso"; fi
    done
    [ "$KEEP_IMAGE" -eq 1 ] && U_IMG=""
    U_EFIS=""
    if [ -n "$S_ESP" ]; then
        for f in EFI/BOOT/BOOTX64.EFI EFI/BOOT/BOOTIA32.EFI EFI/LINUX3D/XPLINUX3D.EFI EFI/LINUX3D/vmlinuz EFI/LINUX3D/initrd.img EFI/XPVTX/XpVtx.efi; do
            [ -f "$S_ESP/$f" ] && U_EFIS="$U_EFIS $f"
        done
    fi

    if [ -z "$U_IMG" ] && [ -z "$U_SQFS" ] && [ -z "$U_EFIS" ]; then
        echo "" >&2
        echo "[!] No update source found." >&2
        echo "    Plug in a USB drive that contains winxp.img (and/or EFI/LINUX3D/xplinux3d.sqfs) and run install-to-emmc again." >&2
        exit 1
    fi

    echo ""
    echo "============================================================================"
    echo "  XpLinux-3D - Update installed eMMC ($TARGET_DISK), no repartitioning"
    echo "============================================================================"
    echo "  Source : ${S_DATA:-n/a}${S_ESP:+  (boot files: $S_ESP)}"
    [ -n "$U_IMG" ]  && echo "  Replace: winxp.img         ($(( $(wc -c < "$U_IMG") / 1048576 )) MiB)  <- your installed Windows XP disk will be OVERWRITTEN"
    [ -n "$U_SQFS" ] && echo "  Replace: xplinux3d.sqfs    ($(( $(wc -c < "$U_SQFS") / 1048576 )) MiB)"
    [ -n "$U_EFIS" ] && echo "  Replace: boot files       :$U_EFIS"
    echo "  Kept   : wifi.txt, SSH host key, swap file"
    echo "============================================================================"
    if [ "$AUTO_YES" -ne 1 ]; then
        printf "  Type YES (in all caps) to continue: "
        read -r CONFIRM
        [ "$CONFIRM" = "YES" ] || { echo "  [Aborted] Nothing was changed."; exit 1; }
    fi

    if [ -n "$U_IMG" ]; then
        IMG_MIB=$(( $(wc -c < "$U_IMG") / 1048576 + 1 ))
        OLD_MIB=0
        [ -f "$U_DATA/winxp.img" ] && OLD_MIB=$(( $(wc -c < "$U_DATA/winxp.img") / 1048576 ))
        FREE_MIB=$(df -m "$U_DATA" | awk 'NR==2 {print $4}')
        if [ "$((FREE_MIB + OLD_MIB))" -lt "$((IMG_MIB + 8))" ]; then
            echo "[!] Not enough space on $T2: need ${IMG_MIB} MiB, only $((FREE_MIB + OLD_MIB)) MiB available even after removing the old image." >&2
            exit 1
        fi
        stop_xp_vm
        echo "[1/3] Removing the old winxp.img (${OLD_MIB} MiB) to make room..."
        rm -f "$U_DATA/winxp.img" "$U_DATA/winxp.img.part"
        sync
        echo "[2/3] Writing new winxp.img (${IMG_MIB} MiB)..."
        if ! copy_progress "$U_IMG" "$U_DATA/winxp.img.part" "$IMG_MIB"; then
            echo "[!] Copy failed; the old image was already removed - re-run the update." >&2
            exit 1
        fi
        mv -f "$U_DATA/winxp.img.part" "$U_DATA/winxp.img"
    else
        stop_xp_vm
    fi

    echo "[3/3] Updating boot files..."
    if [ -n "$U_SQFS" ]; then
        mkdir -p "$U_DATA/EFI/LINUX3D"
        cp -f "$U_SQFS" "$U_DATA/EFI/LINUX3D/xplinux3d.sqfs.new" && mv -f "$U_DATA/EFI/LINUX3D/xplinux3d.sqfs.new" "$U_DATA/EFI/LINUX3D/xplinux3d.sqfs"
    fi
    if [ -n "$U_ISO" ]; then
        cp -f "$U_ISO" "$U_DATA/xp_3dfx_drivers.iso.new" && mv -f "$U_DATA/xp_3dfx_drivers.iso.new" "$U_DATA/xp_3dfx_drivers.iso"
    fi
    if [ -n "$U_EFIS" ] && mountpoint -q "$U_ESP" 2>/dev/null; then
        for f in $U_EFIS; do
            mkdir -p "$U_ESP/$(dirname "$f")"
            cp -f "$S_ESP/$f" "$U_ESP/$f"
        done
        mkdir -p "$U_ESP/EFI/ubuntu" "$U_ESP/EFI/Microsoft/Boot"
        if [ -f "$U_ESP/EFI/BOOT/BOOTX64.EFI" ]; then
            cp -f "$U_ESP/EFI/BOOT/BOOTX64.EFI" "$U_ESP/EFI/ubuntu/shimx64.efi" || true
            cp -f "$U_ESP/EFI/BOOT/BOOTX64.EFI" "$U_ESP/EFI/ubuntu/grubx64.efi" || true
        fi
        if [ -f "$U_ESP/EFI/BOOT/BOOTIA32.EFI" ]; then
            cp -f "$U_ESP/EFI/BOOT/BOOTIA32.EFI" "$U_ESP/EFI/Microsoft/Boot/bootmgfw.efi" || true
            cat > "$U_ESP/EFI/BOOT/grub.cfg" << 'UGRUBEOF'
set default=0
set timeout=2
insmod part_gpt
insmod part_msdos
insmod fat
insmod exfat
insmod probe
insmod efi_gop
insmod all_video

set xp_esp_uuid=""
set xp_esp_partuuid=""
probe --set=xp_esp_uuid --fs-uuid $root
probe --set=xp_esp_partuuid --part-uuid $root

menuentry "XpLinux-3D Appliance (32-bit UEFI Mixed-Mode -> 64-bit KVM + Mesa Crocus + qemu-3dfx)" {
    linux /EFI/LINUX3D/vmlinuz console=tty0 quiet loglevel=3 vt.global_cursor_default=0 intel_idle.max_cstate=1 transparent_hugepage=madvise i915.fastboot=1 xplinux_esp_uuid=$xp_esp_uuid xplinux_esp_partuuid=$xp_esp_partuuid
    initrd /EFI/LINUX3D/initrd.img
}
UGRUBEOF
            cp -f "$U_ESP/EFI/BOOT/grub.cfg" "$U_ESP/EFI/Microsoft/Boot/grub.cfg" || true
        fi
    fi
    sync
    trap - EXIT INT TERM
    upd_cleanup
    echo ""
    echo "============================================================================"
    echo "  [SUCCESS] Update complete. Unplug the USB drive and reboot the Compute Stick"
    echo "  (HUD: Ctrl+Alt+F12, or run: reboot -f)."
    echo "============================================================================"
    exit 0
fi

# 3. Locate required source artifacts across $SRC_ESP (if 2-part USB) and $SRC_DATA
find_src_file() {
    for base in "$SRC_ESP" "$SRC_DATA"; do
        [ -d "$base" ] || continue
        for rel in "$@"; do
            if [ -f "$base/$rel" ]; then
                echo "$base/$rel"
                return 0
            fi
        done
    done
    return 1
}

BOOTX64_SRC=$(find_src_file "EFI/BOOT/BOOTX64.EFI" "EFI/ubuntu/shimx64.efi" || true)
BOOTIA32_SRC=$(find_src_file "EFI/BOOT/BOOTIA32.EFI" || true)
UKI_SRC=$(find_src_file "EFI/LINUX3D/XPLINUX3D.EFI" "EFI/LINUX/XPLINUX3D.EFI" || true)
VMLINUZ_SRC=$(find_src_file "EFI/LINUX3D/vmlinuz" || true)
INITRD_SRC=$(find_src_file "EFI/LINUX3D/initrd.img" || true)
SQFS_SRC=$(find_src_file "EFI/LINUX3D/xplinux3d.sqfs" "EFI/LINUX/xplinux3d.sqfs" || true)
XPVTX_SRC=$(find_src_file "EFI/XPVTX/XpVtx.efi" || true)
WIFI_SRC=$(find_src_file "wifi.txt" "WIFI.TXT" || true)
WINXP_SRC=$(find "$SRC_DATA" -maxdepth 1 -iname "winxp.img" 2>/dev/null | head -n 1 || true)

for req_var in BOOTX64_SRC UKI_SRC SQFS_SRC WINXP_SRC; do
    eval "val=\$$req_var"
    if [ -z "$val" ] || [ ! -f "$val" ]; then
        echo "[!] ERROR: Missing required source file ($req_var) under $SRC_DATA!" >&2
        ls -la "$SRC_DATA" "$SRC_DATA/EFI" 2>/dev/null >&2 || true
        exit 1
    fi
done

# 4. Check target eMMC capacity vs payload size
DISK_BASENAME=$(basename "$TARGET_DISK")
DISK_SECTORS=$(cat "/sys/block/$DISK_BASENAME/size" 2>/dev/null || blockdev --getsz "$TARGET_DISK" 2>/dev/null || echo 0)
DISK_MIB=$((DISK_SECTORS / 2048))
MMC_MODEL=$(cat "/sys/block/$DISK_BASENAME/device/name" 2>/dev/null || cat "/sys/block/$DISK_BASENAME/device/model" 2>/dev/null || echo "Internal Flash")
MMC_TYPE=$(cat "/sys/block/$DISK_BASENAME/device/type" 2>/dev/null || echo "Disk")

file_mib() {
    sz_bytes=$(wc -c < "$1" 2>/dev/null || stat -c '%s' "$1" 2>/dev/null || echo 0)
    echo $(((sz_bytes + 1048575) / 1048576))
}

WINXP_MIB=$(file_mib "$WINXP_SRC")
SQFS_MIB=$(file_mib "$SQFS_SRC")
UKI_MIB=$(file_mib "$UKI_SRC")
NEEDED_DATA_MIB=$((WINXP_MIB + SQFS_MIB + SWAP_MB + 128))
AVAIL_DATA_MIB=$((DISK_MIB - 260))

if [ "$AVAIL_DATA_MIB" -lt "$NEEDED_DATA_MIB" ]; then
    # Try shrinking emergency swapfile automatically if winxp.img is large (e.g. 6+ GiB)
    if [ "$((AVAIL_DATA_MIB + SWAP_MB))" -ge "$NEEDED_DATA_MIB" ]; then
        SWAP_MB=$((AVAIL_DATA_MIB - WINXP_MIB - SQFS_MIB - 128))
        [ "$SWAP_MB" -lt 0 ] && SWAP_MB=0
    else
        echo "[!] ERROR: Target $TARGET_DISK (${DISK_MIB} MiB) is too small for payload (${NEEDED_DATA_MIB} MiB needed)!" >&2
        echo "    winxp.img=${WINXP_MIB} MiB, xplinux3d.sqfs=${SQFS_MIB} MiB" >&2
        exit 1
    fi
fi

echo ""
echo "============================================================================"
echo "  Intel Compute Stick (STCK1A8LFC) — XpLinux-3D Internal 8 GB eMMC Installer"
echo "============================================================================"
echo "  Target Device  : $TARGET_DISK ($MMC_TYPE: $MMC_MODEL, ${DISK_MIB} MiB)"
echo "  Source Volume  : $SRC_DATA (${SRC_DEV:-mounted})"
echo "  Windows XP Img : $WINXP_SRC (${WINXP_MIB} MiB)"
echo "  3D Runtime     : $SQFS_SRC (${SQFS_MIB} MiB)"
echo "  Partition Plan :"
echo "    - Partition 1: 256 MiB FAT32 Dual-Arch UEFI ESP (64-bit Ubuntu + 32-bit Win)"
echo "    - Partition 2: $((DISK_MIB - 260)) MiB exFAT Data Volume (no 4 GiB file limit!)"
echo "    - Flash Care : 768 MiB RAM zstd zram0 primary swap (+ ${SWAP_MB} MiB overflow file)"
echo "============================================================================"
echo ""
echo "  WARNING: ALL EXISTING DATA ON $TARGET_DISK WILL BE PERMANENTLY ERASED!"
echo ""

if [ "$AUTO_YES" -ne 1 ]; then
    printf "  Type YES (in all caps) to erase %s and install XpLinux-3D: " "$TARGET_DISK"
    read -r CONFIRM
    if [ "$CONFIRM" != "YES" ]; then
        echo "  [Aborted] Internal eMMC was NOT modified."
        exit 1
    fi
fi

# 5. Prevent init_stage2.sh from calling poweroff -f when we stop the live Windows XP VM!
mkdir -p /run
touch /run/emmc_install_active /run/emmc_install_hold

# If QEMU is currently running with winxp.img open, shut it down cleanly first!
if pidof qemu-system-i386 >/dev/null 2>&1; then
    echo "[*] Active Windows XP VM detected — shutting down cleanly so winxp.img NTFS is consistent..."
    if [ -x /usr/bin/xp3d_hotkeyd ] && [ -S /run/qmp.sock ]; then
        /usr/bin/xp3d_hotkeyd --qmp-powerdown /run/qmp.sock >/dev/null 2>&1 || true
    fi
    for _w in $(seq 1 30); do
        pidof qemu-system-i386 >/dev/null 2>&1 || break
        sleep 0.5
    done
    if pidof qemu-system-i386 >/dev/null 2>&1; then
        if [ -x /usr/bin/xp3d_hotkeyd ] && [ -S /run/qmp.sock ]; then
            /usr/bin/xp3d_hotkeyd --qmp-quit /run/qmp.sock >/dev/null 2>&1 || true
            sleep 1
        fi
        killall qemu-system-i386 2>/dev/null || true
        sleep 1
    fi
    sync
fi

# 6. Unmount any existing partitions on $TARGET_DISK
echo "[1/6] Unmounting any active partitions on $TARGET_DISK..."
for p in "${TARGET_DISK}"p[0-9]* "${TARGET_DISK}"[0-9]*; do
    [ -b "$p" ] || continue
    case "$p" in
        *boot*|*rpmb*) continue ;;
    esac
    swapoff "$p" 2>/dev/null || true
    umount -f "$p" 2>/dev/null || umount -l "$p" 2>/dev/null || true
done

# 7. Partition $TARGET_DISK with GPT (LBA 2048 256 MiB ESP + remaining Data partition)
echo "[2/6] Writing GPT partition table to $TARGET_DISK..."
if command -v wipefs >/dev/null 2>&1; then
    wipefs -a "$TARGET_DISK" >/dev/null 2>&1 || true
fi

if command -v sgdisk >/dev/null 2>&1; then
    sgdisk --zap-all "$TARGET_DISK" >/dev/null
    sgdisk -n 1:2048:+256M -t 1:EF00 -c 1:"XP3D_EFI"  "$TARGET_DISK" >/dev/null
    sgdisk -n 2:0:0        -t 2:0700 -c 2:"XP3D_DATA" "$TARGET_DISK" >/dev/null
elif command -v sfdisk >/dev/null 2>&1; then
    sfdisk "$TARGET_DISK" >/dev/null << 'SFEOF'
label: gpt
start=2048, size=524288, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name="XP3D_EFI"
type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="XP3D_DATA"
SFEOF
else
    echo "[!] ERROR: Neither sgdisk nor sfdisk is available!" >&2
    exit 1
fi

blockdev --rereadpt "$TARGET_DISK" 2>/dev/null || partprobe "$TARGET_DISK" 2>/dev/null || partx -u "$TARGET_DISK" 2>/dev/null || true
mdev -s 2>/dev/null || true

case "$TARGET_DISK" in
    *mmcblk*|*nvme*|*loop*)
        P1="${TARGET_DISK}p1"
        P2="${TARGET_DISK}p2"
        ;;
    *)
        P1="${TARGET_DISK}1"
        P2="${TARGET_DISK}2"
        ;;
esac

for _w in $(seq 1 20); do
    [ -b "$P1" ] && [ -b "$P2" ] && break
    mdev -s 2>/dev/null || true
    sleep 0.25
done

if [ ! -b "$P1" ] || [ ! -b "$P2" ]; then
    echo "[!] ERROR: Partition device nodes $P1 / $P2 did not appear!" >&2
    ls -la /dev/mmc* /dev/sd* /dev/vd* 2>/dev/null >&2 || true
    exit 1
fi

# 8. Format Partition 1 (FAT32 ESP) and Partition 2 (exFAT Data, fallback FAT32/ext4)
echo "[3/6] Formatting $P1 (FAT32 ESP) and $P2 (Data Volume)..."
mkfs.vfat -F 32 -n XP3D_EFI "$P1" >/dev/null

DATA_FS="exfat"
if command -v mkfs.exfat >/dev/null 2>&1 && grep -qw exfat /proc/filesystems 2>/dev/null; then
    mkfs.exfat -L XP3D_DATA "$P2" >/dev/null
elif [ "$WINXP_MIB" -lt 4000 ]; then
    DATA_FS="vfat"
    mkfs.vfat -F 32 -n XP3D_DATA "$P2" >/dev/null
else
    DATA_FS="ext4"
    mkfs.ext4 -F -L XP3D_DATA "$P2" >/dev/null
fi
echo "      Formatted $P1 as FAT32 (XP3D_EFI) and $P2 as $DATA_FS (XP3D_DATA)."

MNT_ESP="/run/emmc_esp"
MNT_DATA="/run/emmc_data"
mkdir -p "$MNT_ESP" "$MNT_DATA"

cleanup_install_mounts() {
    rm -f /run/emmc_install_active 2>/dev/null || true
    sync
    umount "$MNT_ESP"  2>/dev/null || true
    umount "$MNT_DATA" 2>/dev/null || true
    rmdir "$MNT_ESP" "$MNT_DATA" 2>/dev/null || true
}
trap cleanup_install_mounts EXIT INT TERM

mount -t vfat -o rw,noatime "$P1" "$MNT_ESP"
mount -t "$DATA_FS" -o rw,noatime "$P2" "$MNT_DATA"

# 9. Populate UEFI System Partition ($P1) for BOTH Ubuntu 64-bit & Windows 32-bit BIOS modes!
echo "[4/6] Installing Dual-Mode UEFI Bootloaders & XpLinux-3D Kernel onto $P1..."
mkdir -p "$MNT_ESP/EFI/BOOT" \
         "$MNT_ESP/EFI/ubuntu" \
         "$MNT_ESP/EFI/Microsoft/Boot" \
         "$MNT_ESP/EFI/LINUX3D"

# 64-bit UEFI: \EFI\BOOT\BOOTX64.EFI + Compute Stick factory Ubuntu NVRAM path \EFI\ubuntu\shimx64.efi
cp -f "$BOOTX64_SRC" "$MNT_ESP/EFI/BOOT/BOOTX64.EFI"
cp -f "$BOOTX64_SRC" "$MNT_ESP/EFI/ubuntu/shimx64.efi"
cp -f "$BOOTX64_SRC" "$MNT_ESP/EFI/ubuntu/grubx64.efi"
cp -f "$UKI_SRC"     "$MNT_ESP/EFI/LINUX3D/XPLINUX3D.EFI"

# 32-bit IA32 UEFI: \EFI\BOOT\BOOTIA32.EFI + \EFI\Microsoft\Boot\bootmgfw.efi (via CONFIG_EFI_MIXED=y)
if [ -n "$BOOTIA32_SRC" ] && [ -f "$BOOTIA32_SRC" ] && \
   [ -n "$VMLINUZ_SRC" ]  && [ -f "$VMLINUZ_SRC" ]  && \
   [ -n "$INITRD_SRC" ]   && [ -f "$INITRD_SRC" ]; then
    cp -f "$BOOTIA32_SRC" "$MNT_ESP/EFI/BOOT/BOOTIA32.EFI"
    cp -f "$BOOTIA32_SRC" "$MNT_ESP/EFI/Microsoft/Boot/bootmgfw.efi"
    cp -f "$VMLINUZ_SRC"  "$MNT_ESP/EFI/LINUX3D/vmlinuz"
    cp -f "$INITRD_SRC"   "$MNT_ESP/EFI/LINUX3D/initrd.img"
    cat > "$MNT_ESP/EFI/BOOT/grub.cfg" << 'GRUBEOF'
set default=0
set timeout=2
insmod part_gpt
insmod part_msdos
insmod fat
insmod exfat
insmod probe
insmod efi_gop
insmod all_video

set xp_esp_uuid=""
set xp_esp_partuuid=""
probe --set=xp_esp_uuid --fs-uuid $root
probe --set=xp_esp_partuuid --part-uuid $root

menuentry "XpLinux-3D Appliance (32-bit UEFI Mixed-Mode -> 64-bit KVM + Mesa Crocus + qemu-3dfx)" {
    linux /EFI/LINUX3D/vmlinuz console=tty0 quiet loglevel=3 vt.global_cursor_default=0 intel_idle.max_cstate=1 transparent_hugepage=madvise i915.fastboot=1 xplinux_esp_uuid=$xp_esp_uuid xplinux_esp_partuuid=$xp_esp_partuuid
    initrd /EFI/LINUX3D/initrd.img
}
GRUBEOF
    cp -f "$MNT_ESP/EFI/BOOT/grub.cfg" "$MNT_ESP/EFI/Microsoft/Boot/grub.cfg"
fi

if [ -n "$XPVTX_SRC" ] && [ -f "$XPVTX_SRC" ]; then
    mkdir -p "$MNT_ESP/EFI/XPVTX"
    cp -f "$XPVTX_SRC" "$MNT_ESP/EFI/XPVTX/XpVtx.efi"
fi

if [ -n "$WIFI_SRC" ] && [ -f "$WIFI_SRC" ]; then
    cp -f "$WIFI_SRC" "$MNT_ESP/wifi.txt"
else
    cat > "$MNT_ESP/wifi.txt" << 'WEOF'
SSID=
PSK=
RAM_MB=512
MOUSE=tablet
SAFE_VIDEO=0
SSH_PASS=xp
WEOF
fi

# 10. Copy Stage-2 3D SquashFS, winxp.img (with live progress), and emergency swapfile onto $P2
echo "[5/6] Copying xplinux3d.sqfs (${SQFS_MIB} MiB) & winxp.img (${WINXP_MIB} MiB) onto $P2..."
mkdir -p "$MNT_DATA/EFI/LINUX3D"
cp -f "$SQFS_SRC" "$MNT_DATA/EFI/LINUX3D/xplinux3d.sqfs"
cp -f "$MNT_ESP/wifi.txt" "$MNT_DATA/wifi.txt"

# Stream-copy winxp.img with a real live progress display (MiB/s + ETA, throttled to the eMMC's true write speed)
rm -f "$MNT_DATA/winxp.img"
copy_progress "$WINXP_SRC" "$MNT_DATA/winxp.img" "$WINXP_MIB" || { echo "[!] winxp.img copy failed" >&2; exit 1; }

if [ "$SWAP_MB" -ge 128 ]; then
    echo "      Pre-allocating ${SWAP_MB} MiB emergency overflow swapfile (xpswap.bin)..."
    if command -v fallocate >/dev/null 2>&1 && fallocate -l "${SWAP_MB}M" "$MNT_DATA/xpswap.bin" 2>/dev/null; then
        :
    else
        dd if=/dev/zero of="$MNT_DATA/xpswap.bin" bs=1M count="$SWAP_MB" >/dev/null 2>&1 || rm -f "$MNT_DATA/xpswap.bin"
    fi
    if [ -f "$MNT_DATA/xpswap.bin" ]; then
        mkswap "$MNT_DATA/xpswap.bin" >/dev/null 2>&1 || true
    fi
fi

# 11. Register UEFI NVRAM entry (best-effort; \EFI\BOOT\BOOTX64.EFI + \EFI\ubuntu\shimx64.efi already guarantee boot!)
echo "[6/6] Syncing eMMC flash & verifying installed files..."
if command -v efibootmgr >/dev/null 2>&1 && [ -d /sys/firmware/efi/efivars ]; then
    efibootmgr -c -d "$TARGET_DISK" -p 1 -L "XpLinux-3D" -l '\EFI\BOOT\BOOTX64.EFI' >/dev/null 2>&1 || true
fi

for chk in "$MNT_ESP/EFI/BOOT/BOOTX64.EFI" \
           "$MNT_ESP/EFI/ubuntu/shimx64.efi" \
           "$MNT_ESP/EFI/LINUX3D/XPLINUX3D.EFI" \
           "$MNT_ESP/wifi.txt" \
           "$MNT_DATA/EFI/LINUX3D/xplinux3d.sqfs" \
           "$MNT_DATA/winxp.img"; do
    if [ ! -s "$chk" ]; then
        echo "[!] VERIFICATION FAILED: $chk is missing or empty!" >&2
        exit 1
    fi
done

echo ""
echo "  Installed Partition Usage:"
df -h "$MNT_ESP" "$MNT_DATA" || true

trap - EXIT INT TERM
cleanup_install_mounts

echo ""
echo "============================================================================"
echo "  [SUCCESS] XpLinux-3D + Windows XP SP3 is installed on $TARGET_DISK!"
echo "============================================================================"
echo "  * Works automatically in 'Ubuntu 14.04 64-bit' BIOS mode (and 'Windows 32-bit'!)."
echo "  * Unplug the external USB drive and power on / reboot the Compute Stick."
echo "  * To edit Wi-Fi anytime later: mount ${P1} (XP3D_EFI) and edit wifi.txt."
echo "============================================================================"
exit 0
