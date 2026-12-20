#!/bin/sh
# ==============================================================================
# build_appliance_remote.sh — Self-Bootstrapping Alpine x86_64 Builder for XpLinux
#
# Builds all Linux-side binaries from source + upstream Alpine packages:
#   1. xp_fb_viewer  (static musl C direct-to-/dev/fb0 + QMP/RFB + evdev console)
#   2. xplinux.sqfs  (Stage 2 XZ+BCJ SquashFS: KVM, RTL8723BS Wi-Fi, LPE Audio, QEMU)
#   3. XPLINUX.EFI   (Stage 1 Unified EFI-Stub Kernel + zstd-19 initramfs via ukify)
#
# Supports THREE execution environments on x86_64 Linux:
#   A) Existing or auto-bootstrapped Alpine chroot on any Linux distro (Ubuntu/Debian/etc.)
#   B) Inside a native or Docker/Podman 'alpine:latest' (--platform linux/amd64) container
#      when USE_HOST_ALPINE=1 is set (no nested chroot needed!)
# ==============================================================================
set -eu

SCRIPT_SELF_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_GUESS=$(CDPATH= cd -- "$SCRIPT_SELF_DIR/.." && pwd)

WORK="${WORK_DIR:-/root/xp_efi_appliance}"
if [ -f "$WORK/src/xp_fb_viewer.c" ]; then
    SRC_ROOT="${SRC_ROOT:-$WORK}"
else
    SRC_ROOT="${SRC_ROOT:-$REPO_GUESS}"
fi
OUT="${OUT_DIR:-$WORK/out}"
STAGE1="$WORK/stage1_initrd"
STAGE2="$WORK/stage2_sqfs"
ALPINE_MIRROR="${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine/latest-stable}"
USE_HOST_ALPINE="${USE_HOST_ALPINE:-0}"

ALPINE_PKGS="alpine-base alsa-utils build-base cpio dhcpcd dropbear eudev iw kmod \
linux-firmware-rtlwifi linux-headers linux-lts pax-utils qemu-audio-alsa \
qemu-system-i386 qemu-ui-sdl squashfs-tools systemd-efistub ukify \
util-linux-misc wireless-tools wpa_supplicant xz zstd"

run_in_alpine() {
    if [ "$USE_HOST_ALPINE" = "1" ]; then
        "$@"
    else
        chroot "$C" "$@"
    fi
}

fetch_url() {
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL "$1" -o "$2"
    elif command -v wget >/dev/null 2>&1; then
        wget -qO "$2" "$1"
    else
        echo "ERROR: Neither curl nor wget is installed on the host." >&2
        exit 1
    fi
}

CHROOT_MOUNTS_ACTIVE=0
cleanup_chroot_mounts() {
    if [ "$CHROOT_MOUNTS_ACTIVE" = "1" ] && [ -n "${C:-}" ]; then
        umount -l "$C/dev" 2>/dev/null || umount "$C/dev" 2>/dev/null || true
        umount -l "$C/proc" 2>/dev/null || umount "$C/proc" 2>/dev/null || true
        CHROOT_MOUNTS_ACTIVE=0
    fi
}
trap cleanup_chroot_mounts EXIT INT TERM

if [ "$USE_HOST_ALPINE" = "1" ]; then
    C=""
    echo "[*] Installing Alpine build & appliance packages directly inside Alpine container..."
    # shellcheck disable=SC2086
    apk update && apk add --no-cache $ALPINE_PKGS
else
    C="$WORK/chroot"
    mkdir -p "$WORK"
    # Auto-bootstrap Alpine x86_64 chroot via apk-tools-static if not already present!
    if [ ! -d "$C/lib/modules" ] || [ -z "$(ls -A "$C/lib/modules" 2>/dev/null || true)" ]; then
        echo "[*] Bootstrapping fresh Alpine x86_64 chroot in $C from $ALPINE_MIRROR..."
        mkdir -p "$C/etc" "$C/proc" "$C/dev" "$C/tmp"
        cp -L /etc/resolv.conf "$C/etc/resolv.conf" 2>/dev/null || echo "nameserver 8.8.8.8" > "$C/etc/resolv.conf"
        if [ ! -x "$WORK/apk.static" ]; then
            IDX_URL="$ALPINE_MIRROR/main/x86_64/APKINDEX.tar.gz"
            echo "[*] Fetching $IDX_URL to locate apk-tools-static..."
            fetch_url "$IDX_URL" "$WORK/APKINDEX.tar.gz"
            APK_VER=$(gzip -dc "$WORK/APKINDEX.tar.gz" | tar -xOf - APKINDEX 2>/dev/null | awk '
                /^P:apk-tools-static$/ {found=1; next}
                found && /^V:/ {sub(/^V:/, ""); print; exit}
            ')
            if [ -z "$APK_VER" ]; then
                echo "ERROR: Could not resolve apk-tools-static version from $IDX_URL" >&2
                exit 1
            fi
            APK_FILE="apk-tools-static-${APK_VER}.apk"
            fetch_url "$ALPINE_MIRROR/main/x86_64/$APK_FILE" "$WORK/$APK_FILE"
            # Alpine .apk v2 files are concatenated gzip streams; pipe gzip -dc into tar for universal GNU/BSD/BusyBox compatibility
            gzip -dc "$WORK/$APK_FILE" | tar -xf - -C "$WORK" sbin/apk.static 2>/dev/null || true
            if [ ! -f "$WORK/sbin/apk.static" ]; then
                echo "ERROR: Failed to extract sbin/apk.static from $APK_FILE" >&2
                exit 1
            fi
            mv -f "$WORK/sbin/apk.static" "$WORK/apk.static"
            rmdir "$WORK/sbin" 2>/dev/null || true
            chmod +x "$WORK/apk.static"
        fi
        # shellcheck disable=SC2086
        "$WORK/apk.static" \
            -X "$ALPINE_MIRROR/main" \
            -X "$ALPINE_MIRROR/community" \
            -U --allow-untrusted --root "$C" --initdb add $ALPINE_PKGS
    fi
    cp -L /etc/resolv.conf "$C/etc/resolv.conf" 2>/dev/null || true
    mkdir -p "$C/proc" "$C/dev" "$C/tmp"
    if ! mountpoint -q "$C/proc" 2>/dev/null; then
        mount -t proc proc "$C/proc" 2>/dev/null || mount --bind /proc "$C/proc" 2>/dev/null || true
    fi
    if ! mountpoint -q "$C/dev" 2>/dev/null; then
        mount --bind /dev "$C/dev" 2>/dev/null || true
    fi
    CHROOT_MOUNTS_ACTIVE=1
fi

# Stage inside $C/tmp/xp_appliance_build so all tools (cpio, zstd, strip, depmod, mksquashfs, ukify)
# run inside Alpine at identical /tmp/xp_appliance_build/... paths in BOTH container and chroot modes!
BUILD_REL="/tmp/xp_appliance_build"
STAGE1_REL="$BUILD_REL/stage1_initrd"
STAGE2_REL="$BUILD_REL/stage2_sqfs"
OUT_REL="$BUILD_REL/out"

STAGE1="$C$STAGE1_REL"
STAGE2="$C$STAGE2_REL"
IN_OUT="$C$OUT_REL"

rm -rf "$OUT" "$C$BUILD_REL"
mkdir -p "$OUT" "$STAGE1" "$STAGE2" "$IN_OUT"

KVER=$(ls "$C/lib/modules" | head -n 1)
echo "[*] Target Alpine LTS Kernel: $KVER"

# 1. Compile xp_fb_viewer statically with musl
mkdir -p "$C/tmp/viewer_build/include" "$C/tmp/viewer_build/src"
cp "$SRC_ROOT/include/vga_font8x16.h" "$C/tmp/viewer_build/include/"
cp "$SRC_ROOT/src/xp_fb_viewer.c" "$C/tmp/viewer_build/src/"
run_in_alpine gcc -O2 -static -Wall -Wextra -I/tmp/viewer_build/include \
    /tmp/viewer_build/src/xp_fb_viewer.c -o /tmp/viewer_build/xp_fb_viewer
run_in_alpine strip --strip-all /tmp/viewer_build/xp_fb_viewer
ls -lh "$C/tmp/viewer_build/xp_fb_viewer"

# Helper: copy a kernel module and ALL its transitive dependencies into a target root (gunzipping .ko.gz -> .ko)
copy_mod_tree() {
    DEST_ROOT="$1"
    shift
    for mod in "$@"; do
        PATHS=$(run_in_alpine modprobe -S "$KVER" --show-depends "$mod" 2>/dev/null | awk '/^insmod / {print $2}' || true)
        for p in $PATHS; do
            rel="${p#/}"
            src="$C/$rel"
            if [ -f "$src" ]; then
                dst_dir="$DEST_ROOT/$(dirname "$rel")"
                mkdir -p "$dst_dir"
                case "$src" in
                    *.ko.gz)
                        base_ko=$(basename "${rel%.gz}")
                        run_in_alpine gzip -dc "/$rel" > "$dst_dir/$base_ko"
                        ;;
                    *.ko.zst)
                        base_ko=$(basename "${rel%.zst}")
                        run_in_alpine zstd -dc "/$rel" > "$dst_dir/$base_ko"
                        ;;
                    *)
                        cp -f "$src" "$dst_dir/"
                        ;;
                esac
            fi
        done
    done
}

# ============================================================================
# 2. Build Stage 1 Tiny Initramfs (embedded directly inside XPLINUX.EFI UKI)
#    Only needs busybox + kmod + storage/USB/SD/VirtIO/FAT/SquashFS/Loop
# ============================================================================
echo "[*] Assembling Stage 1 embedded initramfs..."
mkdir -p "$STAGE1/bin" "$STAGE1/sbin" "$STAGE1/lib" "$STAGE1/usr/bin" "$STAGE1/usr/sbin" \
         "$STAGE1/proc" "$STAGE1/sys" "$STAGE1/dev" "$STAGE1/run" "$STAGE1/mnt/usb" "$STAGE1/sqfs"

for bin in /bin/busybox /bin/kmod; do
    for dep in $(run_in_alpine lddtree -l "$bin" 2>/dev/null | sort -u); do
        mkdir -p "$STAGE1$(dirname "$dep")"
        cp -Lf "$C$dep" "$STAGE1$dep"
    done
done
run_in_alpine /bin/busybox --list | while read -r app; do
    if [ ! -e "$STAGE1/bin/$app" ]; then
        ln -sf busybox "$STAGE1/bin/$app"
    fi
done
ln -sf /bin/kmod "$STAGE1/sbin/modprobe"
ln -sf /bin/kmod "$STAGE1/sbin/depmod"

copy_mod_tree "$STAGE1" \
    ehci-pci ehci-hcd xhci-pci xhci-hcd uhci-hcd ohci-pci \
    usb-storage uas sd_mod sr_mod scsi_mod \
    usbhid hid-generic hid evdev mousedev \
    hid-logitech hid-logitech-dj hid-logitech-hidpp hid-multitouch hid-microsoft hid-apple \
    hid-cherry hid-lenovo hid-kensington hid-razer hid-sony uhid \
    mmc_core mmc_block sdhci sdhci-acpi sdhci-pci sdhci-pltfm \
    virtio_pci virtio_blk virtio_scsi virtio_input \
    vfat fat exfat nls_cp437 nls_iso8859_1 nls_utf8 nls_ascii \
    loop squashfs

cp -f "$C/lib/modules/$KVER/modules.order" "$STAGE1/lib/modules/$KVER/" 2>/dev/null || true
cp -f "$C/lib/modules/$KVER/modules.builtin"* "$STAGE1/lib/modules/$KVER/" 2>/dev/null || true
run_in_alpine depmod -b "$STAGE1_REL" "$KVER"

# Write Stage 1 /init
cat > "$STAGE1/init" << 'EOF'
#!/bin/sh
export PATH=/sbin:/usr/sbin:/bin:/usr/bin

mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev 2>/dev/null || mount -t tmpfs dev /dev
mkdir -p /dev/pts /dev/shm /run /mnt/usb /sqfs /etc /var/run
mount -t devpts devpts /dev/pts
mount -t tmpfs -o size=32M tmpfs /run
echo 3 > /proc/sys/kernel/printk 2>/dev/null || true

echo "[XpLinux] Loading USB, Storage, Input, and FAT32/SquashFS drivers..."
for m in ehci-pci xhci-pci uhci-hcd usb-storage uas sd_mod mmc_block sdhci-acpi sdhci-pci \
         virtio_pci virtio_blk virtio_input usbhid hid-generic evdev \
         nls_cp437 nls_iso8859_1 nls_utf8 vfat exfat loop squashfs; do
    modprobe "$m" 2>/dev/null || true
done

# Trigger coldplug modalias loads in a single batch modprobe call (~0.15s instead of 8s!)
find /sys/devices -name modalias -exec cat {} + 2>/dev/null | sort -u | xargs modprobe -a -q 2>/dev/null || true

echo "[XpLinux] Searching for USB boot volume containing winxp.img & xplinux.sqfs..."
FOUND_DEV=""
SQFS_PATH=""
for attempt in $(seq 1 30); do
    for dev in /dev/sd[a-z][1-9] /dev/sd[a-z] /dev/vd[a-z][1-9] /dev/vd[a-z] \
               /dev/mmcblk[0-9]p[1-9] /dev/nvme[0-9]n[1-9]p[1-9]; do
        [ -b "$dev" ] || continue
        if mount -t vfat -o rw,noatime,shortname=mixed "$dev" /mnt/usb 2>/dev/null || \
           mount -o rw,noatime "$dev" /mnt/usb 2>/dev/null; then
            SQFS_PATH=$(find /mnt/usb -maxdepth 3 -iname "xplinux.sqfs" 2>/dev/null | head -n 1)
            if [ -n "$SQFS_PATH" ] && [ -f "$SQFS_PATH" ]; then
                FOUND_DEV="$dev"
                break 2
            fi
            umount /mnt/usb 2>/dev/null || true
        fi
    done
    sleep 0.25
done

if [ -z "$FOUND_DEV" ]; then
    echo "[!] FATAL: Could not find USB volume with EFI/LINUX/xplinux.sqfs!"
    ls -la /dev/sd* /dev/vd* /dev/mmc* 2>/dev/null || true
    exec /bin/sh
fi
echo "[XpLinux] Mounted USB volume $FOUND_DEV at /mnt/usb (runtime: $SQFS_PATH)"

mount -t squashfs -o loop,ro "$SQFS_PATH" /sqfs

# Overlay /sqfs/usr, /sqfs/lib/modules, /sqfs/lib/firmware, and shared libraries into rootfs (0 MB copy!)
rm -rf /usr
ln -sf /sqfs/usr /usr
for f in /sqfs/lib/*; do
    bn=$(basename "$f")
    if [ "$bn" = "modules" ]; then
        rm -rf /lib/modules
        ln -sf /sqfs/lib/modules /lib/modules
    elif [ "$bn" = "firmware" ]; then
        rm -rf /lib/firmware
        ln -sf /sqfs/lib/firmware /lib/firmware
    elif [ ! -e "/lib/$bn" ]; then
        ln -sf "$f" "/lib/$bn"
    fi
done
for f in /sqfs/sbin/*; do
    bn=$(basename "$f")
    [ -e "/sbin/$bn" ] || ln -sf "$f" "/sbin/$bn"
done
cp -af /sqfs/etc/* /etc/ 2>/dev/null || true
echo "nameserver 8.8.8.8" > /etc/resolv.conf

exec /sqfs/init_stage2.sh
EOF
chmod +x "$STAGE1/init"

run_in_alpine sh -c "cd '$STAGE1_REL' && find . -print0 | cpio --null -o -H newc | zstd -19 -T0 > '$BUILD_REL/initrd_stage1.img'"
ls -lh "$C$BUILD_REL/initrd_stage1.img"

# ============================================================================
# 3. Build Stage 2 SquashFS (xplinux.sqfs on FAT32 USB -> 0 MB tmpfs RAM!)
#    Contains KVM, RTL8723BS Wi-Fi, HDMI Audio, wpa_supplicant, QEMU, xp_fb_viewer
# ============================================================================
echo "[*] Assembling Stage 2 SquashFS (xplinux.sqfs)..."
mkdir -p "$STAGE2/bin" "$STAGE2/sbin" "$STAGE2/lib/firmware" "$STAGE2/usr/bin" \
         "$STAGE2/usr/sbin" "$STAGE2/usr/lib/qemu" "$STAGE2/usr/share/qemu" \
         "$STAGE2/usr/share/alsa" "$STAGE2/etc"

cp -f "$C/tmp/viewer_build/xp_fb_viewer" "$STAGE2/usr/bin/xp_fb_viewer"
cp -f "$C/tmp/viewer_build/xp_fb_viewer" "$OUT/xp_fb_viewer"

BINS="/usr/bin/qemu-system-i386 /usr/lib/qemu/audio-alsa.so /sbin/wpa_supplicant /usr/sbin/iw /usr/bin/amixer /usr/bin/aplay /sbin/dhcpcd /bin/kmod /usr/sbin/dropbear /usr/bin/dropbearkey"
if [ -f "$C/usr/lib/qemu/hw-usb-host.so" ]; then
    BINS="$BINS /usr/lib/qemu/hw-usb-host.so"
fi

for b in $BINS; do
    [ -e "$C$b" ] || continue
    for dep in $(run_in_alpine lddtree -l "$b" 2>/dev/null | sort -u); do
        mkdir -p "$STAGE2$(dirname "$dep")"
        cp -Lf "$C$dep" "$STAGE2$dep"
    done
done

run_in_alpine sh -c "find '$STAGE2_REL' -type f \\( -name '*.so*' -o -perm -111 \\) -exec strip --strip-unneeded {} + 2>/dev/null || true"

cp -Lf "$C"/usr/share/qemu/*.bin "$STAGE2/usr/share/qemu/" 2>/dev/null || true
cp -Lf "$C"/usr/share/qemu/*rtl8139*.rom "$C"/usr/share/qemu/*ne2k*.rom "$C"/usr/share/qemu/*e1000*.rom "$STAGE2/usr/share/qemu/" 2>/dev/null || true
cp -rf "$C/usr/share/qemu/keymaps" "$STAGE2/usr/share/qemu/" 2>/dev/null || true
cp -rf "$C/usr/share/alsa/"* "$STAGE2/usr/share/alsa/" 2>/dev/null || true
mkdir -p "$STAGE2/usr/share/udhcpc"

cat > "$STAGE2/usr/share/udhcpc/default.script" << 'EOF'
#!/bin/sh
case "$1" in
    deconfig)
        ip addr flush dev "$interface" 2>/dev/null || ifconfig "$interface" 0.0.0.0
        ;;
    bound|renew)
        ifconfig "$interface" "$ip" ${subnet:+netmask "$subnet"}
        if [ -n "$router" ]; then
            while route del default gw 0.0.0.0 dev "$interface" 2>/dev/null; do :; done
            for r in $router; do route add default gw "$r" dev "$interface"; done
        fi
        if [ -n "$dns" ]; then
            : > /etc/resolv.conf
            for d in $dns; do echo "nameserver $d" >> /etc/resolv.conf; done
        fi
        ;;
esac
exit 0
EOF
chmod +x "$STAGE2/usr/share/udhcpc/default.script"

copy_mod_tree "$STAGE2" \
    ehci-pci ehci-hcd xhci-pci xhci-hcd uhci-hcd ohci-pci \
    usb-storage uas sd_mod sr_mod scsi_mod \
    usbhid hid-generic hid evdev mousedev \
    hid-logitech hid-logitech-dj hid-logitech-hidpp hid-multitouch hid-microsoft hid-apple \
    hid-cherry hid-lenovo hid-kensington hid-razer hid-sony uhid \
    mmc_core mmc_block sdhci sdhci-acpi sdhci-pci sdhci-pltfm \
    virtio_pci virtio_blk virtio_net virtio_input \
    vfat fat exfat nls_cp437 nls_iso8859_1 nls_utf8 nls_ascii \
    loop squashfs zram lzo lzo-rle lz4 \
    kvm kvm-intel \
    af_packet mac80211 r8723bs cfg80211 libarc4 ccm gcm ctr cmac rfkill \
    aesni-intel ghash-clmulni-intel \
    i2c-designware-core i2c-designware-platform axp20x axp20x-i2c regmap-i2c \
    pwm-lpss pwm-lpss-platform dw_dmac dw_dmac_core lpc_ich \
    r8152 ax88179_178a asix cdc_ether cdc_ncm rndis_host usbnet mii \
    e1000 e1000e \
    i915 snd-hdmi-lpe-audio snd-usb-audio \
    snd-intel8x0 snd-ac97-codec snd-ens1370 \
    snd-hda-intel snd-hda-codec snd-hda-codec-generic snd-hda-codec-hdmi \
    snd-hrtimer snd-timer snd-pcm snd soundcore

cp -f "$C/lib/modules/$KVER/modules.order" "$STAGE2/lib/modules/$KVER/" 2>/dev/null || true
cp -f "$C/lib/modules/$KVER/modules.builtin"* "$STAGE2/lib/modules/$KVER/" 2>/dev/null || true
run_in_alpine depmod -b "$STAGE2_REL" "$KVER"

# Copy & decompress Realtek RTL8723BS Wi-Fi firmware (dereferencing symlinks!)
mkdir -p "$STAGE2/lib/firmware/rtlwifi"
for fw in "$C"/lib/firmware/rtlwifi/rtl8723*; do
    [ -e "$fw" ] || continue
    bn=$(basename "$fw")
    cp -Lf "$fw" "$STAGE2/lib/firmware/rtlwifi/$bn"
    case "$bn" in
        *.zst)
            raw="${bn%.zst}"
            run_in_alpine zstd -d -f "$STAGE2_REL/lib/firmware/rtlwifi/$bn" -o "$STAGE2_REL/lib/firmware/rtlwifi/$raw"
            ;;
    esac
done

# Write Background Wi-Fi + Wired Network Manager
cat > "$STAGE2/usr/bin/net_manager.sh" << 'EOF'
#!/bin/sh
CFG=$(find /mnt/usb -maxdepth 1 -iname "wifi.txt" 2>/dev/null | head -n 1)
[ -n "$CFG" ] || CFG="/mnt/usb/wifi.txt"
SSID=""
PSK=""
if [ -f "$CFG" ]; then
    SSID=$(sed -n 's/^[[:space:]]*SSID=\(.*\)/\1/p' "$CFG" | tr -d '\r' | head -n 1)
    PSK=$(sed -n 's/^[[:space:]]*PSK=\(.*\)/\1/p' "$CFG" | tr -d '\r' | head -n 1)
fi

ifconfig lo 127.0.0.1 up 2>/dev/null || true

WPA_STARTED=0
DHCP_ETH_DONE=0
DHCP_WLAN_DONE=0

get_if_ip() {
    ip -4 addr show dev "$1" 2>/dev/null | sed -n 's/.*inet \([0-9.]*\).*/\1/p' | head -n 1
}

while true; do
    # 1. Bring up any wired / USB Ethernet / VirtIO NIC automatically
    for iface in $(ls /sys/class/net 2>/dev/null); do
        [ "$iface" = "lo" ] && continue
        if [ ! -d "/sys/class/net/$iface/wireless" ]; then
            ifconfig "$iface" up 2>/dev/null || true
            IP=$(get_if_ip "$iface")
            if [ -z "$IP" ] && [ "$DHCP_ETH_DONE" -eq 0 ]; then
                udhcpc -n -q -t 3 -i "$iface" -s /usr/share/udhcpc/default.script >/dev/null 2>&1 && DHCP_ETH_DONE=1 || true
            fi
        fi
    done

    # 2. Bring up onboard RTL8723BS Wi-Fi (wlan0) if SSID configured in \wifi.txt
    WIFACE=""
    for iface in $(ls /sys/class/net 2>/dev/null); do
        if [ -d "/sys/class/net/$iface/wireless" ]; then
            WIFACE="$iface"
            break
        fi
    done

    if [ -n "$WIFACE" ] && [ -n "$SSID" ] && [ "$WPA_STARTED" -eq 0 ]; then
        rfkill unblock all 2>/dev/null || true
        ifconfig "$WIFACE" up 2>/dev/null || true
        if [ -n "$PSK" ]; then
            cat > /run/wpa.conf << WPAEOF
ctrl_interface=/run/wpa_supplicant
ap_scan=1
network={
    ssid="$SSID"
    psk="$PSK"
    scan_ssid=1
}
WPAEOF
        else
            cat > /run/wpa.conf << WPAEOF
ctrl_interface=/run/wpa_supplicant
ap_scan=1
network={
    ssid="$SSID"
    key_mgmt=NONE
    scan_ssid=1
}
WPAEOF
        fi
        wpa_supplicant -B -i "$WIFACE" -c /run/wpa.conf >/run/wpa.log 2>&1 && WPA_STARTED=1 || true
    fi

    if [ -n "$WIFACE" ] && [ "$WPA_STARTED" -eq 1 ]; then
        WIP=$(get_if_ip "$WIFACE")
        if [ -z "$WIP" ]; then
            udhcpc -n -q -t 2 -i "$WIFACE" -s /usr/share/udhcpc/default.script >/dev/null 2>&1 || true
        fi
    fi

    # 3. Format live status bar for xp_fb_viewer HUD
    ACTIVE_NET="No Net (set SSID in \\wifi.txt)"
    if [ -n "$WIFACE" ] && [ -z "$SSID" ]; then
        ACTIVE_NET="Wi-Fi Ready ($WIFACE: edit \\wifi.txt)"
    elif [ -n "$WIFACE" ]; then
        WIP=$(get_if_ip "$WIFACE")
        if [ -n "$WIP" ]; then
            ACTIVE_NET="Wi-Fi: $SSID ($WIP)"
        else
            ACTIVE_NET="Wi-Fi: Connecting to $SSID..."
        fi
    fi
    for iface in $(ls /sys/class/net 2>/dev/null); do
        [ "$iface" = "lo" ] && continue
        [ "$iface" = "$WIFACE" ] && continue
        EIP=$(get_if_ip "$iface")
        if [ -n "$EIP" ]; then
            ACTIVE_NET="LAN $iface ($EIP)"
            break
        fi
    done

    KVM_ST="TCG"
    [ -c /dev/kvm ] && KVM_ST="KVM+EPT"
    RSHOW=$(cat /run/xp_ram_mb 2>/dev/null || echo "768")
    ASHOW=$(cat /run/xp_audio_tag 2>/dev/null || echo "")
    MRAW=$(cat /run/xp_mouse_mode 2>/dev/null || echo "tablet")
    MSHOW="M:Tab"
    [ "$MRAW" = "ps2" ] && MSHOW="M:PS2"
    echo "XpLinux $KVM_ST (${RSHOW}M) | ${ACTIVE_NET}${ASHOW} | $MSHOW | SSH:22 | [F10:Shell F12:HUD F11:Off]" > /run/appliance_status.tmp
    mv -f /run/appliance_status.tmp /run/appliance_status.txt
    sleep 1
done
EOF
chmod +x "$STAGE2/usr/bin/net_manager.sh"

# Write /usr/bin/xp (switches back to Windows XP on tty1) and /usr/bin/hv_shell.sh (tty2/tty3 login-free root shell)
cat > "$STAGE2/usr/bin/xp" << 'EOF'
#!/bin/sh
exec chvt 1
EOF
chmod +x "$STAGE2/usr/bin/xp"

cat > "$STAGE2/usr/bin/hv_shell.sh" << 'EOF'
#!/bin/sh
export PATH=/sbin:/usr/sbin:/bin:/usr/bin
export HOME=/root
export TERM=linux
export PS1='\[\033[1;36m\]xplinux-hv\[\033[0m\]:\[\033[1;34m\]\w\[\033[0m\]# '
cd /root 2>/dev/null || cd /
printf '\033[?25h\033[?0c'
echo ""
echo "========================================================================"
echo "  XpLinux Micro-Hypervisor Root Shell ($(uname -sr))"
echo "========================================================================"
echo "  Return to Windows XP : Press F10, Alt+F1, or run: xp"
echo "  USB Boot Volume      : /mnt/usb"
echo "  Network / IP         : $(ip -4 -o addr show scope global 2>/dev/null | awk '{print $2 "=" $4}' | tr '\n' ' ')"
echo "  Memory & Swap        : $(free -m | awk '/^Mem:/ {printf "RAM %d/%d MiB", $3, $2} /^Swap:/ {printf " | Swap %d/%d MiB", $3, $2}')"
echo "========================================================================"
echo ""
exec /bin/sh -l
EOF
chmod +x "$STAGE2/usr/bin/hv_shell.sh"

# Write Stage 2 Main Appliance Orchestrator (/sqfs/init_stage2.sh)
cat > "$STAGE2/init_stage2.sh" << 'EOF'
#!/bin/sh
export PATH=/sbin:/usr/sbin:/bin:/usr/bin

CFG=$(find /mnt/usb -maxdepth 1 -iname "wifi.txt" 2>/dev/null | head -n 1)
[ -n "$CFG" ] || CFG="/mnt/usb/wifi.txt"
RAM_MB=""
SAFE_VIDEO="0"
SSH_PASS="xp"
MOUSE_MODE="tablet"
if [ -f "$CFG" ]; then
    RAM_MB=$(sed -n 's/^[[:space:]]*RAM_MB=\([0-9]*\).*/\1/p' "$CFG" | head -n 1)
    SV=$(sed -n 's/^[[:space:]]*SAFE_VIDEO=\([0-9]*\).*/\1/p' "$CFG" | head -n 1)
    SP=$(sed -n 's/^[[:space:]]*SSH_PASS=\(.*\)/\1/p' "$CFG" | tr -d '\r' | head -n 1)
    MM=$(sed -n 's/^[[:space:]]*MOUSE=\([A-Za-z0-9_-]*\).*/\1/p' "$CFG" | tr 'A-Z' 'a-z' | head -n 1)
    [ -n "$SV" ] && SAFE_VIDEO="$SV"
    [ -n "$SP" ] && SSH_PASS="$SP"
    case "$MM" in
        ps2|rel|relative) MOUSE_MODE="ps2" ;;
        tablet|usb|usb-tablet|abs|absolute) MOUSE_MODE="tablet" ;;
    esac
fi
mkdir -p /run
echo "$MOUSE_MODE" > /run/xp_mouse_mode

mkdir -p /root /etc /var/log /run
hostname xplinux 2>/dev/null || true
cat > /etc/passwd << 'PWEOF'
root:x:0:0:root:/root:/bin/sh
nobody:x:65534:65534:nobody:/:/sbin/nologin
PWEOF
cat > /etc/group << 'GREOF'
root:x:0:root
tty:x:5:root
audio:x:18:root
video:x:27:root
kvm:x:34:root
input:x:104:root
nobody:x:65534:
GREOF
cat > /etc/shadow << 'SHEOF'
root::19000:0:99999:7:::
nobody:*:19000:0:99999:7:::
SHEOF
echo "/bin/sh" > /etc/shells
echo "root:${SSH_PASS}" | chpasswd 2>/dev/null || true

for vt in 2 3; do
    (
        while true; do
            setsid getty -n -l /usr/bin/hv_shell.sh 38400 "tty${vt}" linux 2>/dev/null || sleep 2
        done
    ) &
done

# 1. Enable overcommit, KSM, and fast 768 MB zram0 swap immediately (<0.05s);
#    activate USB SSD backing loop-swap asynchronously in the background so boot is instant!
echo 1  > /proc/sys/vm/overcommit_memory 2>/dev/null || true
echo 80 > /proc/sys/vm/swappiness 2>/dev/null || true
if [ -d /sys/kernel/mm/ksm ]; then
    echo 200 > /sys/kernel/mm/ksm/pages_to_scan 2>/dev/null || true
    echo 50  > /sys/kernel/mm/ksm/sleep_millisecs 2>/dev/null || true
    echo 1   > /sys/kernel/mm/ksm/run 2>/dev/null || true
fi

if modprobe zram 2>/dev/null && [ -b /dev/zram0 ]; then
    echo zstd > /sys/block/zram0/comp_algorithm 2>/dev/null || true
    echo $((768 * 1024 * 1024)) > /sys/block/zram0/disksize 2>/dev/null || true
    mkswap /dev/zram0 >/dev/null 2>&1 && swapon -p 100 /dev/zram0 2>/dev/null || \
        swapon /dev/zram0 2>/dev/null || true
fi

(
    SWAP_FILE="/mnt/usb/xpswap.bin"
    if [ ! -f "$SWAP_FILE" ]; then
        FREE_MB=$(df -m /mnt/usb 2>/dev/null | awk 'NR==2 {print $4}')
        if [ "${FREE_MB:-0}" -ge 650 ]; then
            dd if=/dev/zero of="$SWAP_FILE" bs=1M count=512 >/dev/null 2>&1 || rm -f "$SWAP_FILE"
        elif [ "${FREE_MB:-0}" -ge 300 ]; then
            dd if=/dev/zero of="$SWAP_FILE" bs=1M count=256 >/dev/null 2>&1 || rm -f "$SWAP_FILE"
        fi
    fi
    if [ -f "$SWAP_FILE" ]; then
        SL=$(losetup -f 2>/dev/null || true)
        if [ -n "$SL" ] && losetup "$SL" "$SWAP_FILE" 2>/dev/null; then
            echo "$SL" > /run/xpswap_loop
            swapon -p 10 "$SL" 2>/dev/null || (mkswap "$SL" >/dev/null 2>&1 && swapon -p 10 "$SL" 2>/dev/null) || true
        fi
    fi
) >/dev/null 2>&1 &

# 2. Load KVM, Logitech/Unifying & Universal Mouse HID, Bay Trail i915 + HDMI LPE Audio, and Wi-Fi
modprobe -a -q kvm kvm-intel \
    mousedev evdev usbhid hid-generic hid-logitech hid-logitech-dj hid-logitech-hidpp \
    hid-multitouch hid-microsoft hid-apple hid-cherry hid-lenovo \
    af_packet i2c-designware-platform axp20x-i2c pwm-lpss-platform dw_dmac \
    sdhci-acpi cfg80211 mac80211 libarc4 ccm gcm ctr cmac rfkill r8723bs \
    r8152 ax88179_178a asix cdc_ether virtio_net e1000 e1000e \
    snd soundcore snd-timer snd-hrtimer snd-pcm \
    snd-usb-audio snd-intel8x0 snd-ens1370 snd-hda-intel 2>/dev/null || true
[ -c /dev/input/mice ] || (mkdir -p /dev/input && mknod /dev/input/mice c 13 63 2>/dev/null || true)

if [ "$SAFE_VIDEO" != "1" ]; then
    find /sys/devices -name modalias -exec cat {} + 2>/dev/null | sort -u | xargs modprobe -a -q 2>/dev/null || true
else
    find /sys/devices -name modalias -exec cat {} + 2>/dev/null | grep -vi "8086.*0F31" | sort -u | xargs modprobe -a -q 2>/dev/null || true
fi

modprobe -a -q snd-timer snd-hrtimer snd-hdmi-lpe-audio \
    snd-hda-intel snd-hda-codec-hdmi snd-hda-codec-generic snd-intel8x0 2>/dev/null || true

for _w in 1 2 3 4 5 6; do
    ls /dev/snd/pcmC*D*p >/dev/null 2>&1 && break
    sleep 0.25
done
if grep -qi "HdmiLpeAudio" /proc/asound/cards 2>/dev/null; then
    for _w in 1 2 3 4; do
        amixer -c 0 contents 2>/dev/null | grep -A2 "HDMI/DP,pcm=" | grep -q "values=on" && break
        sleep 0.25
    done
fi

CAND_LIST=""
add_cand() {
    case " $CAND_LIST " in
        *" $1 "*) ;;
        *) CAND_LIST="$CAND_LIST $1" ;;
    esac
}

if [ -r /proc/asound/cards ]; then
    for uc in $(awk '/USB-Audio/ {print $1}' /proc/asound/cards); do
        for p in /dev/snd/pcmC${uc}D*p; do
            [ -c "$p" ] || continue
            d="${p#/dev/snd/pcmC${uc}D}"; d="${d%p}"
            add_cand "${uc}:${d}"
        done
    done
    for hc in $(awk '/HdmiLpeAudio|HDMI/ {print $1}' /proc/asound/cards); do
        for on_d in $(amixer -c "$hc" contents 2>/dev/null | awk '
            /HDMI\/DP,pcm=[0-9]+ Jack/ { sub(/.*pcm=/, ""); sub(/ .*/, ""); cur=$0 }
            /values=on/ && cur != "" { print cur; cur="" }
        '); do
            [ -c "/dev/snd/pcmC${hc}D${on_d}p" ] && add_cand "${hc}:${on_d}"
        done
        for d in 0 1 2; do
            [ -c "/dev/snd/pcmC${hc}D${d}p" ] && add_cand "${hc}:${d}"
        done
    done
fi
for p in /dev/snd/pcmC*D*p; do
    [ -c "$p" ] || continue
    rest="${p#/dev/snd/pcmC}"
    c="${rest%%D*}"
    d="${rest#*D}"; d="${d%p}"
    add_cand "${c}:${d}"
done

AUDIO_ARGS="-audiodev none,id=snd0 -device AC97,audiodev=snd0"
CHOSEN_SLAVE="none"
echo " | Aud:Mute" > /run/xp_audio_tag
{
    echo "=== XpLinux Audio Probe ($(date 2>/dev/null || true)) ==="
    cat /proc/asound/cards 2>/dev/null || echo "(no /proc/asound/cards)"
    ls -la /dev/snd/ 2>/dev/null || echo "(no /dev/snd)"
    echo "Candidates:$CAND_LIST"
} > /mnt/usb/xplinux_audio.log 2>&1 || true

for cand in $CAND_LIST; do
    c="${cand%%:*}"
    d="${cand#*:}"
    [ -c "/dev/snd/pcmC${c}D${d}p" ] || continue

    amixer -c "$c" -q sset Master 95% unmute 2>/dev/null || true
    amixer -c "$c" -q sset PCM 95% unmute 2>/dev/null || true
    amixer -c "$c" -q sset Headphone 95% unmute 2>/dev/null || true
    amixer -c "$c" -q sset Speaker 95% unmute 2>/dev/null || true
    amixer -c "$c" -q sset IEC958 unmute 2>/dev/null || true

    SLAVES="hw:${c},${d}"
    IS_HDMI=0
    if grep -E "^[[:space:]]*${c}[[:space:]]*\[.*(Hdmi|HDMI)" /proc/asound/cards >/dev/null 2>&1; then
        SLAVES="hdmi:${c},${d} dmix_hdmi:${c},${d} hw:${c},${d}"
        IS_HDMI=1
    fi

    for slv in $SLAVES; do
        if [ "${slv#dmix_hdmi:}" != "$slv" ]; then
            amixer -c "$c" -q cset "iface=PCM,name='IEC958 Playback Default',device=${d}" 4,130,0,2 2>/dev/null || true
            cat > /etc/asound.conf << ASEOF
pcm.xpdmix {
    type dmix
    ipc_key 48001
    ipc_perm 0666
    slave {
        pcm "hw:${c},${d}"
        format S32_LE
        rate 48000
        channels 2
        period_size 1024
        buffer_size 4096
        periods 4
    }
}
pcm.xpout {
    type plug
    slave.pcm "xpdmix"
}
pcm.!default "xpout"
ctl.!default {
    type hw
    card ${c}
}
ASEOF
        elif [ "$IS_HDMI" -eq 1 ]; then
            cat > /etc/asound.conf << ASEOF
pcm.xpout {
    type plug
    slave {
        pcm "${slv}"
        format S32_LE
        rate 48000
        channels 2
    }
}
pcm.!default "xpout"
ctl.!default {
    type hw
    card ${c}
}
ASEOF
        else
            cat > /etc/asound.conf << ASEOF
pcm.xpout {
    type plug
    slave.pcm "${slv}"
}
pcm.!default "xpout"
ctl.!default {
    type hw
    card ${c}
}
ASEOF
        fi

        if dd if=/dev/zero bs=15360 count=1 2>/dev/null | \
           aplay -q -D xpout --buffer-time=80000 --period-time=20000 -t raw -f S16_LE -c 2 -r 48000 >/dev/null 2>>/mnt/usb/xplinux_audio.log; then
            CHOSEN_SLAVE="$slv"
            AUDIO_ARGS="-audiodev alsa,id=snd0,in.voices=0,out.dev=xpout,out.frequency=48000,out.channels=2,out.format=s16,out.buffer-length=80000,out.period-length=20000 -device AC97,audiodev=snd0"
            echo " | Aud:${c},${d}" > /run/xp_audio_tag
            echo "[OK] Verified 48kHz stereo (buf=80000us, per=20000us) on xpout -> ${slv}" >> /mnt/usb/xplinux_audio.log 2>&1 || true
            break 2
        else
            echo "[skip] 80000us/20000us probe failed on ${slv}" >> /mnt/usb/xplinux_audio.log 2>&1 || true
        fi
    done
done

if [ "$CHOSEN_SLAVE" = "none" ]; then
    rm -f /etc/asound.conf
    echo "[FALLBACK] Using -audiodev none timer backend so AC97 DMA never stalls." >> /mnt/usb/xplinux_audio.log 2>&1 || true
fi

/usr/bin/net_manager.sh >/run/net_manager.log 2>&1 &
(
    HOSTKEY="/mnt/usb/EFI/LINUX/dropbear_ed25519_host_key"
    if [ ! -f "$HOSTKEY" ]; then
        HOSTKEY="/run/dropbear_ed25519_host_key"
        dropbearkey -t ed25519 -f "$HOSTKEY" >/dev/null 2>&1 || true
        cp -f "$HOSTKEY" /mnt/usb/EFI/LINUX/dropbear_ed25519_host_key 2>/dev/null || true
    fi
    dropbear -R -p 22 -r "$HOSTKEY" >/run/dropbear.log 2>&1 || true
) &

MEM_KB=$(awk '/^MemTotal:/ {print $2}' /proc/meminfo)
if [ -z "$RAM_MB" ]; then
    if [ "${MEM_KB:-1000000}" -ge 850000 ]; then
        RAM_MB=768
    else
        RAM_MB=512
    fi
fi
echo "$RAM_MB" > /run/xp_ram_mb

HDD_IMG=$(find /mnt/usb -maxdepth 1 -iname "winxp.img" 2>/dev/null | head -n 1)
if [ -z "$HDD_IMG" ] || [ ! -f "$HDD_IMG" ]; then
    echo "[!] FATAL: /mnt/usb/winxp.img not found!"
    exec /bin/sh
fi

ACCEL_ARGS="-accel tcg -cpu n270"
if [ -c /dev/kvm ]; then
    ACCEL_ARGS="-enable-kvm -cpu n270"
fi

CD_ARGS=""
if [ -f /mnt/usb/cdrom.iso ]; then
    CD_ARGS="-drive file=/mnt/usb/cdrom.iso,format=raw,if=ide,index=1,media=cdrom,readonly=on"
fi

MOUSE_ARGS="-usb -device usb-tablet"
if [ "$MOUSE_MODE" = "ps2" ]; then
    MOUSE_ARGS=""
fi

rm -f /run/qemu_vnc.sock /run/qmp.sock

echo "[XpLinux] Starting Windows XP SP3 (${RAM_MB}M RAM, $ACCEL_ARGS, mouse=$MOUSE_MODE)..."
/usr/bin/qemu-system-i386 \
    $ACCEL_ARGS \
    -M pc \
    -smp 1 \
    -m "${RAM_MB}M" \
    -rtc base=localtime,clock=host \
    -drive "file=$HDD_IMG,format=raw,if=ide,index=0,media=disk,cache=writeback" \
    $CD_ARGS \
    -netdev user,id=net0 \
    -device rtl8139,netdev=net0,romfile= \
    $AUDIO_ARGS \
    $MOUSE_ARGS \
    -vga std \
    -vnc unix:/run/qemu_vnc.sock \
    -qmp unix:/run/qmp.sock,server=on,wait=off \
    >/mnt/usb/xplinux_qemu.log 2>&1 &
QEMU_PID=$!
echo -500 > "/proc/$QEMU_PID/oom_score_adj" 2>/dev/null || true

/usr/bin/xp_fb_viewer /run/qemu_vnc.sock /run/qmp.sock "$MOUSE_MODE" >/run/viewer.log 2>&1 || true

for i in $(seq 1 30); do
    kill -0 "$QEMU_PID" 2>/dev/null || break
    sleep 0.5
done
kill "$QEMU_PID" 2>/dev/null || true
wait "$QEMU_PID" 2>/dev/null || true

SWAP_LOOP=$(cat /run/xpswap_loop 2>/dev/null || true)
if [ -n "$SWAP_LOOP" ]; then
    swapoff "$SWAP_LOOP" 2>/dev/null || true
    losetup -d "$SWAP_LOOP" 2>/dev/null || true
fi
sync
umount /sqfs 2>/dev/null || true
sync
mount -o remount,ro /mnt/usb 2>/dev/null || umount /mnt/usb 2>/dev/null || true
poweroff -f
EOF
chmod +x "$STAGE2/init_stage2.sh"

run_in_alpine mksquashfs "$STAGE2_REL" "$OUT_REL/xplinux.sqfs" -comp xz -Xbcj x86 -b 1M -noappend -quiet
cp -f "$IN_OUT/xplinux.sqfs" "$OUT/xplinux.sqfs"

# ============================================================================
# 4. Build Single-File Unified EFI-Stub Kernel Image (XPLINUX.EFI) via ukify
# ============================================================================
echo "[*] Building Unified EFI-Stub Kernel Image (XPLINUX.EFI)..."
run_in_alpine ukify build \
    --linux=/boot/vmlinuz-lts \
    --initrd="$BUILD_REL/initrd_stage1.img" \
    --cmdline="console=tty0 quiet loglevel=3 vt.global_cursor_default=0" \
    --efi-arch=x64 \
    --stub=/usr/lib/systemd/boot/efi/linuxx64.efi.stub \
    --output="$OUT_REL/XPLINUX.EFI"
cp -f "$IN_OUT/XPLINUX.EFI" "$OUT/XPLINUX.EFI"
rm -rf "$C$BUILD_REL" "$C/tmp/viewer_build"

echo "=== BUILD COMPLETE ==="
ls -lh "$OUT/XPLINUX.EFI" "$OUT/xplinux.sqfs" "$OUT/xp_fb_viewer"
file "$OUT/XPLINUX.EFI" 2>/dev/null || true
