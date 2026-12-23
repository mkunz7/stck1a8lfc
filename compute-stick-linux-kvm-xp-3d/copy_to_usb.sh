#!/usr/bin/env bash
# ==============================================================================
# copy_to_usb.sh — Stage XpLinux-3D (+ eMMC Installer + Optional XpVtx) onto USB
#
# Usage: ./copy_to_usb.sh [ESP_VOLUME] [DATA_VOLUME] [--refresh-xp] [--refresh-vtx] [--eject]
#   Single FAT32 stick : ./copy_to_usb.sh /Volumes/XPVTX              (winxp.img must stay < 4 GiB)
#   ESP + exFAT data   : ./copy_to_usb.sh /Volumes/XPVTX_EFI /Volumes/XPVTX   (5 GiB+ winxp.img)
#   Auto-eject on Mac  : ./copy_to_usb.sh /Volumes/XPVTX_EFI /Volumes/XPVTX --eject
#
# Portable across macOS (e.g. /Volumes/XPVTX) and Linux (e.g. /mnt/xp3d).
# Installs:
#   - \EFI\BOOT\BOOTX64.EFI        (3-Option Selector: XpLinux-3D / eMMC Install / XpVtx)
#   - \EFI\ubuntu\shimx64.efi      (Auto-boot compatibility path)
#   - \EFI\BOOT\BOOTIA32.EFI       (32-bit IA32 UEFI mixed-mode loader for Win32 BIOS)
#   - \EFI\LINUX3D\XPLINUX3D.EFI   (Unified EFI-Stub Kernel + Stage-1 initramfs)
#   - \EFI\LINUX3D\xplinux3d.sqfs  (Stage-2 3D KVM + Mesa Crocus + qemu-3dfx + eMMC tool)
#   - \EFI\LINUX3D\vmlinuz & initrd.img (for 32-bit IA32 UEFI mixed-mode boot)
#   - \EFI\XPVTX\XpVtx.efi         (optional bare-metal VT-x hypervisor if built/backed up)
#   - \wifi.txt                    (preserved if already edited on USB!)
#   - \winxp.img                   (preserved if already on USB, or pass --refresh-xp)
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VTX_DIR="$(cd "$SCRIPT_DIR/../compute-stick-vtx-xp" 2>/dev/null && pwd || echo "")"
VTX_BACKUP_DIR="$(cd "$SCRIPT_DIR/../xpvtx_backup/usb_rest" 2>/dev/null && pwd || echo "")"

REFRESH_XP=0
REFRESH_VTX=0
DO_EJECT=0
POS_ARGS=()
for arg in "$@"; do
    case "$arg" in
        --refresh-xp)  REFRESH_XP=1 ;;
        --refresh-vtx) REFRESH_VTX=1 ;;
        --eject)       DO_EJECT=1 ;;
        *)             POS_ARGS+=("$arg") ;;
    esac
done

USB_VOL="${POS_ARGS[0]:-/Volumes/XPVTX}"   # EFI System Partition (FAT32): EFI\*, wifi.txt
DATA_VOL="${POS_ARGS[1]:-$USB_VOL}"        # Data partition (exFAT for a >4 GiB winxp.img): sqfs, winxp.img, 3D driver ISO
XP_IMG_SRC="${WINXP_IMG:-${VTX_DIR:+$VTX_DIR/usb_stage/winxp.img}}"

if [[ ! -d "$DATA_VOL" ]]; then
    echo "[!] Data volume '$DATA_VOL' is not mounted." >&2
    exit 1
fi
if [[ ! -d "$USB_VOL" ]]; then
    echo "[!] USB volume '$USB_VOL' is not mounted." >&2
    echo "    Plug in and mount your FAT32 or exFAT USB drive (pass its mount path as argument #1) and re-run." >&2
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

sha256_hex() {
    sha256_file "$1" | awk '{print $1}'
}

verify_pair() {
    local src="$1"
    local dst="$2"
    if [[ ! -f "$dst" ]]; then
        echo "[!] Verification failed: missing destination file $dst" >&2
        exit 1
    fi
    local h_src h_dst
    h_src="$(sha256_hex "$src")"
    h_dst="$(sha256_hex "$dst")"
    if [[ "$h_src" != "$h_dst" ]]; then
        echo "[!] SHA-256 mismatch for $dst!" >&2
        echo "    expected: $h_src ($src)" >&2
        echo "    actual  : $h_dst ($dst)" >&2
        exit 1
    fi
}

pick_vtx_efi_src() {
    if [[ -n "${XPVTX_EFI_SRC:-}" && -f "${XPVTX_EFI_SRC}" ]]; then
        echo "${XPVTX_EFI_SRC}"
        return 0
    fi
    local best=""
    local cand
    for cand in \
        "${VTX_BACKUP_DIR:+$VTX_BACKUP_DIR/EFI/XPVTX/XpVtx.efi}" \
        "${VTX_DIR:+$VTX_DIR/build/XpVtx.efi}" \
        "${VTX_DIR:+$VTX_DIR/build/BOOTX64.EFI}"; do
        [[ -n "$cand" && -f "$cand" ]] || continue
        if [[ -z "$best" || "$cand" -nt "$best" ]]; then
            best="$cand"
        fi
    done
    [[ -n "$best" ]] && echo "$best"
    return 0
}

flush_macos_fskit_volume() {
    local vol="$1"
    [[ "$IS_MAC" -eq 1 ]] || return 0
    local dev
    dev="$(df -P "$vol" 2>/dev/null | awk 'NR==2 {print $1}')"
    [[ -n "$dev" && "$dev" == /dev/disk* ]] || return 0
    mount | grep -F "$dev on " | grep -q "fskit" || return 0

    echo "  [*] Flushing macOS fskit cache to physical flash on $vol ($dev)..."
    local unmounted=0
    for _try in 1 2 3 4 5 6 7 8 9 10; do
        if (cd / && diskutil unmount "$dev" >/dev/null 2>&1); then
            unmounted=1
            break
        fi
        sleep 1
    done
    if [[ "$unmounted" -ne 1 ]]; then
        echo "[!] Failed to cleanly unmount $vol ($dev) to flush fskit cache." >&2
        exit 1
    fi
    (cd / && (diskutil mount -mountPoint "$vol" "$dev" >/dev/null 2>&1 || diskutil mount "$dev" >/dev/null))
    for _w in 1 2 3 4 5 6 7 8 9 10; do
        [[ -d "$vol" ]] && break
        sleep 0.5
    done
    if [[ ! -d "$vol" ]]; then
        echo "[!] Volume $vol ($dev) did not reappear after remount." >&2
        exit 1
    fi
}

for req in "$SCRIPT_DIR/build/BOOTX64.EFI" \
           "$SCRIPT_DIR/build/XPLINUX3D.EFI" \
           "$SCRIPT_DIR/build/xplinux3d.sqfs"; do
    if [[ ! -f "$req" ]]; then
        echo "[!] Missing build artifact: $req" >&2
        echo "    Run ./build_all.sh first." >&2
        exit 1
    fi
done

echo "=== Installing XpLinux-3D (qemu-3dfx + Mesa Crocus + eMMC Installer) onto $USB_VOL ==="
mkdir -p "$USB_VOL/EFI/BOOT" "$USB_VOL/EFI/ubuntu" "$USB_VOL/EFI/Microsoft/Boot" "$USB_VOL/EFI/LINUX3D"

cp_clean "$SCRIPT_DIR/build/BOOTX64.EFI"   "$USB_VOL/EFI/BOOT/BOOTX64.EFI"
cp_clean "$SCRIPT_DIR/build/BOOTX64.EFI"   "$USB_VOL/EFI/ubuntu/shimx64.efi"
cp_clean "$SCRIPT_DIR/build/BOOTX64.EFI"   "$USB_VOL/EFI/ubuntu/grubx64.efi"
cp_clean "$SCRIPT_DIR/build/XPLINUX3D.EFI" "$USB_VOL/EFI/LINUX3D/XPLINUX3D.EFI"
mkdir -p "$DATA_VOL/EFI/LINUX3D"
cp_clean "$SCRIPT_DIR/build/xplinux3d.sqfs" "$DATA_VOL/EFI/LINUX3D/xplinux3d.sqfs"
if [[ ! -f "$SCRIPT_DIR/build/xp_3dfx_drivers.iso" && -d "$SCRIPT_DIR/drivers_xp" && -f "$SCRIPT_DIR/scripts/pack_xp_drivers_iso.py" ]]; then
    echo "  [*] Packing build/xp_3dfx_drivers.iso from drivers_xp/..."
    python3 "$SCRIPT_DIR/scripts/pack_xp_drivers_iso.py"
fi
if [[ -f "$SCRIPT_DIR/build/xp_3dfx_drivers.iso" ]]; then
    cp_clean "$SCRIPT_DIR/build/xp_3dfx_drivers.iso" "$DATA_VOL/xp_3dfx_drivers.iso"
fi
if [[ "$DATA_VOL" != "$USB_VOL" ]]; then
    # Two-partition layout: the initramfs must find xplinux3d.sqfs ONLY on the data partition
    rm -f "$USB_VOL/EFI/LINUX3D/xplinux3d.sqfs"
fi

if [[ -f "$SCRIPT_DIR/build/BOOTIA32.EFI" && -f "$SCRIPT_DIR/build/vmlinuz" && -f "$SCRIPT_DIR/build/initrd.img" ]]; then
    cp_clean "$SCRIPT_DIR/build/BOOTIA32.EFI" "$USB_VOL/EFI/BOOT/BOOTIA32.EFI"
    cp_clean "$SCRIPT_DIR/build/BOOTIA32.EFI" "$USB_VOL/EFI/Microsoft/Boot/bootmgfw.efi"
    cp_clean "$SCRIPT_DIR/build/vmlinuz"      "$USB_VOL/EFI/LINUX3D/vmlinuz"
    cp_clean "$SCRIPT_DIR/build/initrd.img"   "$USB_VOL/EFI/LINUX3D/initrd.img"
    cat > "$USB_VOL/EFI/BOOT/grub.cfg" << 'EOF'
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

menuentry "Install XpLinux-3D + Windows XP onto Internal 8 GB eMMC (/dev/mmcblk0)" {
    linux /EFI/LINUX3D/vmlinuz console=tty0 loglevel=3 intel_idle.max_cstate=1 transparent_hugepage=madvise i915.fastboot=1 xplinux_install_emmc=1 xplinux_esp_uuid=$xp_esp_uuid xplinux_esp_partuuid=$xp_esp_partuuid
    initrd /EFI/LINUX3D/initrd.img
}
EOF
    cp_clean "$USB_VOL/EFI/BOOT/grub.cfg" "$USB_VOL/EFI/Microsoft/Boot/grub.cfg"
    echo "  [+] Installed 32-bit IA32 UEFI mixed-mode bootloader (\\EFI\\BOOT\\BOOTIA32.EFI)"
fi

VTX_EFI_INSTALLED_SRC=""
if [[ -f "$USB_VOL/EFI/XPVTX/XpVtx.efi" && "$REFRESH_VTX" -eq 0 ]]; then
    echo "  [=] Preserved existing $USB_VOL/EFI/XPVTX/XpVtx.efi"
else
    VTX_EFI_CAND="$(pick_vtx_efi_src)"
    if [[ -n "$VTX_EFI_CAND" && -f "$VTX_EFI_CAND" ]]; then
        mkdir -p "$USB_VOL/EFI/XPVTX"
        cp_clean "$VTX_EFI_CAND" "$USB_VOL/EFI/XPVTX/XpVtx.efi"
        VTX_EFI_INSTALLED_SRC="$VTX_EFI_CAND"
        echo "  [+] Installed optional XpVtx bare-metal VT-x hypervisor (\\EFI\\XPVTX\\XpVtx.efi from $VTX_EFI_CAND)"
    fi
fi

if [[ ! -f "$USB_VOL/wifi.txt" ]]; then
    cp_clean "$SCRIPT_DIR/wifi.txt" "$USB_VOL/wifi.txt"
    echo "  [+] Installed $USB_VOL/wifi.txt (edit SSID= and PSK= for onboard RTL8723BS Wi-Fi)"
else
    echo "  [=] Preserved existing $USB_VOL/wifi.txt"
fi

if [[ ! -f "$DATA_VOL/winxp.img" || "$REFRESH_XP" -eq 1 ]]; then
    if [[ -n "$XP_IMG_SRC" && -f "$XP_IMG_SRC" ]]; then
        echo "  [*] Copying winxp.img to $DATA_VOL/winxp.img..."
        if command -v rsync >/dev/null 2>&1; then
            rsync --progress "$XP_IMG_SRC" "$DATA_VOL/winxp.img"
        else
            cp_clean "$XP_IMG_SRC" "$DATA_VOL/winxp.img"
        fi
    else
        echo "  [!] Note: $DATA_VOL/winxp.img is not present yet."
        echo "      Create one with ../compute-stick-vtx-xp/tools/preinstall_winxp_qemu.sh /path/to/winxp_sp3.iso"
        echo "      and copy it to $DATA_VOL/winxp.img before booting."
    fi
else
    echo "  [=] Preserved existing $DATA_VOL/winxp.img (pass --refresh-xp to overwrite)."
fi

if [[ "$IS_MAC" -eq 1 ]]; then
    dot_clean -m "$USB_VOL" 2>/dev/null || true
    if [[ "$DATA_VOL" != "$USB_VOL" ]]; then
        dot_clean -m "$DATA_VOL" 2>/dev/null || true
    fi
fi
find "$USB_VOL/EFI" -name '._*' -delete 2>/dev/null || true
if [[ "$DATA_VOL" != "$USB_VOL" && -d "$DATA_VOL/EFI" ]]; then
    find "$DATA_VOL/EFI" -name '._*' -delete 2>/dev/null || true
fi
sync

# On macOS (Darwin), user-space fskit FAT32/exFAT mounts do NOT commit directory/FAT
# metadata on kernel sync alone — unmount + remount flushes everything to physical flash
# BEFORE we run SHA-256 verification directly from disk!
if [[ "$IS_MAC" -eq 1 ]]; then
    flush_macos_fskit_volume "$USB_VOL"
    if [[ "$DATA_VOL" != "$USB_VOL" ]]; then
        flush_macos_fskit_volume "$DATA_VOL"
    fi
fi

verify_pair "$SCRIPT_DIR/build/BOOTX64.EFI"    "$USB_VOL/EFI/BOOT/BOOTX64.EFI"
verify_pair "$SCRIPT_DIR/build/BOOTX64.EFI"    "$USB_VOL/EFI/ubuntu/shimx64.efi"
verify_pair "$SCRIPT_DIR/build/BOOTX64.EFI"    "$USB_VOL/EFI/ubuntu/grubx64.efi"
verify_pair "$SCRIPT_DIR/build/XPLINUX3D.EFI"  "$USB_VOL/EFI/LINUX3D/XPLINUX3D.EFI"
verify_pair "$SCRIPT_DIR/build/xplinux3d.sqfs" "$DATA_VOL/EFI/LINUX3D/xplinux3d.sqfs"
if [[ -f "$SCRIPT_DIR/build/xp_3dfx_drivers.iso" ]]; then
    verify_pair "$SCRIPT_DIR/build/xp_3dfx_drivers.iso" "$DATA_VOL/xp_3dfx_drivers.iso"
fi
if [[ -f "$SCRIPT_DIR/build/BOOTIA32.EFI" && -f "$SCRIPT_DIR/build/vmlinuz" && -f "$SCRIPT_DIR/build/initrd.img" ]]; then
    verify_pair "$SCRIPT_DIR/build/BOOTIA32.EFI" "$USB_VOL/EFI/BOOT/BOOTIA32.EFI"
    verify_pair "$SCRIPT_DIR/build/BOOTIA32.EFI" "$USB_VOL/EFI/Microsoft/Boot/bootmgfw.efi"
    verify_pair "$SCRIPT_DIR/build/vmlinuz"      "$USB_VOL/EFI/LINUX3D/vmlinuz"
    verify_pair "$SCRIPT_DIR/build/initrd.img"   "$USB_VOL/EFI/LINUX3D/initrd.img"
    verify_pair "$USB_VOL/EFI/BOOT/grub.cfg"     "$USB_VOL/EFI/Microsoft/Boot/grub.cfg"
fi
if [[ -n "$VTX_EFI_INSTALLED_SRC" ]]; then
    verify_pair "$VTX_EFI_INSTALLED_SRC" "$USB_VOL/EFI/XPVTX/XpVtx.efi"
fi
if [[ ! -s "$USB_VOL/wifi.txt" ]]; then
    echo "[!] Verification failed: $USB_VOL/wifi.txt is missing or empty!" >&2
    exit 1
fi

echo ""
echo "=== SHA-256 Verification ==="
sha256_file "$SCRIPT_DIR/build/BOOTX64.EFI"    "$USB_VOL/EFI/BOOT/BOOTX64.EFI"
sha256_file "$SCRIPT_DIR/build/XPLINUX3D.EFI"  "$USB_VOL/EFI/LINUX3D/XPLINUX3D.EFI"
sha256_file "$SCRIPT_DIR/build/xplinux3d.sqfs" "$DATA_VOL/EFI/LINUX3D/xplinux3d.sqfs"
if [[ -f "$USB_VOL/EFI/XPVTX/XpVtx.efi" ]]; then
    sha256_file "$USB_VOL/EFI/XPVTX/XpVtx.efi"
fi

if [[ "$DO_EJECT" -eq 1 && "$IS_MAC" -eq 1 ]]; then
    USB_DEV="$(df -P "$USB_VOL" 2>/dev/null | awk 'NR==2 {print $1}')"
    DATA_DEV="$(df -P "$DATA_VOL" 2>/dev/null | awk 'NR==2 {print $1}')"
    USB_WHOLE="$(diskutil info "$USB_DEV" 2>/dev/null | awk -F': *' '/Part of Whole:/ {print $2}')"
    DATA_WHOLE="$(diskutil info "$DATA_DEV" 2>/dev/null | awk -F': *' '/Part of Whole:/ {print $2}')"
    if [[ -n "$USB_WHOLE" ]]; then
        echo "  [*] Ejecting /dev/$USB_WHOLE..."
        (cd / && diskutil eject "/dev/$USB_WHOLE")
    fi
    if [[ -n "$DATA_WHOLE" && "$DATA_WHOLE" != "$USB_WHOLE" ]]; then
        echo "  [*] Ejecting /dev/$DATA_WHOLE..."
        (cd / && diskutil eject "/dev/$DATA_WHOLE")
    fi
fi

echo "=== Ready! Boot from USB (Option [1] to play, or Option [2] to install directly to internal 8 GB eMMC). ==="
