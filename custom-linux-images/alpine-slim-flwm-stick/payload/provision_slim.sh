#!/bin/sh
# Assembles the ultra-low-RAM Alpine-Slim 3.25 + FLWM dual-UEFI disk image for STCK1A8LFC
# - No Mesa/LLVM at boot (toggleable anytime via 'doas enable-3d' / 'doas disable-3d')
# - No NetworkManager / dbus / seatd (on-demand 'doas connect-wifi' via wpa_supplicant + udhcpc)
# - mdevd + libudev-zero instead of eudev daemon (with /dev/dri/* root:video 0660 rules)
# - Patches upstream staging r8723bs.ko.gz NULL pForcedDataRate crash when wlan0 is idle
# - st (Suckless Terminal) + xfe + dillo (0 RAM until opened)
# - 200 MiB FAT32 Dual-UEFI ESP (vmlinuz-legacy RAM preload + BOOTIA32.EFI + standalone ALPINE64.EFI UKI)
set -eux

DISK="/dev/vda"
SEED="/mnt/seed"

cat > /etc/apk/repositories <<'EOF'
https://dl-cdn.alpinelinux.org/alpine/latest-stable/main
https://dl-cdn.alpinelinux.org/alpine/latest-stable/community
EOF
apk update
apk add --no-cache sgdisk dosfstools e2fsprogs e2fsprogs-extra util-linux blkid tar gzip python3 systemd-efistub ukify

echo "=== [1/8] Partitioning $DISK (GPT: 200 MiB Dual-UEFI ESP + ext4 Root) ==="
sgdisk --zap-all "$DISK"
sgdisk -n 1:2048:+200M -t 1:EF00 -c 1:"ALPINE_ESP" "$DISK"
sgdisk -n 2:0:0        -t 2:8300 -c 2:"ALPINE_ROOT" "$DISK"
mdev -s
sleep 1

mkfs.vfat -F 32 -s 4 -n ALPINE_EFI "${DISK}1"
mkfs.ext4 -F -L ALPINE_ROOT -O ^metadata_csum_seed "${DISK}2"

EFI_UUID="$(blkid -s UUID -o value "${DISK}1")"
ROOT_UUID="$(blkid -s UUID -o value "${DISK}2")"

mkdir -p /mnt/target
mount -t ext4 -o noatime "${DISK}2" /mnt/target
mkdir -p /mnt/target/boot/efi
mount -t vfat "${DISK}1" /mnt/target/boot/efi

echo "=== [2/8] Bootstrapping ultra-slim Alpine 3.25 x86_64 package set ==="
mkdir -p /mnt/target/etc/apk
cp /etc/apk/repositories /mnt/target/etc/apk/repositories

apk --root /mnt/target --initdb --keys-dir /etc/apk/keys add --no-cache \
    alpine-base \
    openrc \
    busybox-openrc \
    mdevd \
    mdevd-openrc \
    libudev-zero \
    linux-lts \
    linux-firmware-none \
    mkinitfs \
    grub \
    grub-efi \
    e2fsprogs \
    e2fsprogs-extra \
    dosfstools \
    parted \
    sgdisk \
    util-linux-misc \
    lsblk \
    blkid \
    doas \
    sudo \
    dropbear \
    dropbear-openrc \
    dropbear-ssh \
    dropbear-scp \
    zram-init \
    wpa_supplicant \
    iw \
    wireless-tools \
    alsa-utils \
    xorg-server \
    xinit \
    xf86-input-libinput \
    xf86-input-evdev \
    xf86-video-fbdev \
    xf86-video-vesa \
    xsetroot \
    xrandr \
    setxkbmap \
    flwm \
    st \
    xfe \
    dillo \
    font-dejavu \
    qemu-system-x86_64 \
    qemu-img \
    qemu-ui-sdl \
    qemu-ui-curses \
    qemu-audio-alsa \
    qemu-hw-display-virtio-vga \
    qemu-hw-display-virtio-gpu-pci \
    qemu-hw-usb-host \
    ovmf

echo "=== [3/8] Extracting ONLY exact STCK1A8LFC firmware blobs (<250 KB vs 550 MB) & patching r8723bs ==="
mkdir -p /tmp/fw_pkgs /tmp/fw_unpack /mnt/target/lib/firmware/rtlwifi /mnt/target/lib/firmware/rtl_bt /mnt/target/lib/firmware/rtl_nic
(cd /tmp/fw_pkgs && apk fetch linux-firmware-rtlwifi linux-firmware-rtl_bt linux-firmware-rtl_nic)
for a in /tmp/fw_pkgs/*.apk; do
    tar -xzf "$a" -C /tmp/fw_unpack 2>/dev/null || true
done
cp -L /tmp/fw_unpack/lib/firmware/rtlwifi/rtl8723bs* /mnt/target/lib/firmware/rtlwifi/ 2>/dev/null || true
cp -L /tmp/fw_unpack/lib/firmware/rtl_bt/rtl8723bs*  /mnt/target/lib/firmware/rtl_bt/  2>/dev/null || true
cp -L /tmp/fw_unpack/lib/firmware/rtl_nic/rtl8153*   /mnt/target/lib/firmware/rtl_nic/ 2>/dev/null || true
rm -rf /tmp/fw_pkgs /tmp/fw_unpack
ls -lh /mnt/target/lib/firmware/rtlwifi/ /mnt/target/lib/firmware/rtl_bt/ /mnt/target/lib/firmware/rtl_nic/

# Patch upstream staging r8723bs.ko(.gz) NULL-pointer dereference in GetDeltaSwingTable_8723B
# (On Alpine-Slim, wlan0 stays down until 'doas connect-wifi' runs, so pDM_Odm->pForcedDataRate
# remains NULL while RTW_CMD_THREAD thermal watchdog runs every 2s — causing a fatal kernel Oops!)
KVER_HOST="$(ls /mnt/target/lib/modules | head -n1)"
python3 - "/mnt/target/lib/modules/$KVER_HOST" <<'PYEOF'
import glob, gzip, os, struct, sys

mod_root = sys.argv[1]
matches = glob.glob(os.path.join(mod_root, "kernel/drivers/staging/rtl8723bs/r8723bs.ko*"))
assert len(matches) == 1, f"Expected r8723bs.ko(.gz) under {mod_root}, found {matches}"
ko_path = matches[0]
is_gz = ko_path.endswith(".gz")
raw = gzip.open(ko_path, "rb").read() if is_gz else open(ko_path, "rb").read()

prefix    = bytes.fromhex("488b80c84300000fb6401083e8013c0d775f")
old_deref = bytes.fromhex("488b87000100000fb700")
new_safe  = bytes.fromhex("31c00f1f840000000000")
needle    = prefix + old_deref

cnt = raw.count(needle)
assert cnt == 1, f"Expected 1 GetDeltaSwingTable_8723B pattern in {ko_path}, found {cnt}"
raw = raw.replace(needle, prefix + new_safe, 1)

# Strip stale PKCS#7 appended signature trailer (~Module signature appended~\n) so CONFIG_MODULE_SIG=y
# (with CONFIG_MODULE_SIG_FORCE unset) loads the patched module cleanly without -EKEYREJECTED.
sig_magic = b"~Module signature appended~\n"
if raw.endswith(sig_magic):
    msig = raw[-(len(sig_magic) + 12):-len(sig_magic)]
    _, _, _, signer_len, key_id_len, _, _, _, sig_len = struct.unpack(">BBBBBBBBI", msig)
    trailer_len = signer_len + key_id_len + sig_len + 12 + len(sig_magic)
    raw = raw[:-trailer_len]

if is_gz:
    with open(ko_path, "wb") as f_out:
        with gzip.GzipFile(filename="r8723bs.ko", mode="wb", fileobj=f_out, compresslevel=9, mtime=0) as gz_out:
            gz_out.write(raw)
else:
    open(ko_path, "wb").write(raw)
print(f"[*] Patched {ko_path} GetDeltaSwingTable_8723B NULL deref & stripped stale PKCS#7 signature")
PYEOF

echo "=== [4/8] Installing 32-bit IA32 GRUB EFI modules alongside 64-bit X64 GRUB EFI ==="
mkdir -p /tmp/ia32_grub
tar -xzf "$SEED/grub-efi-ia32.apk" -C /tmp/ia32_grub 2>/dev/null || true
cp -a /tmp/ia32_grub/usr/lib/grub/i386-efi /mnt/target/usr/lib/grub/
rm -rf /tmp/ia32_grub

# Fix GRUB 2.16 i386-efi/linux.mod bug where grub_arch_efi_linux_load_image_header sets
# grub_errno = GRUB_ERR_BAD_OS (24) on 64-bit PE32+ (0x20b) kernels before falling back
# to grub_cmd_linux_x86_legacy without clearing grub_errno when 0x1000000 is free.
python3 - <<'PYEOF'
p = "/mnt/target/usr/lib/grub/i386-efi/linux.mod"
data = open(p, "rb").read()
needle = bytes.fromhex("66817b580b01742383ec0c68")
repl   = bytes.fromhex("66817b580b017423eb629068")
cnt = data.count(needle)
assert cnt == 1, f"Expected 1 match in {p}, found {cnt}"
open(p, "wb").write(data.replace(needle, repl, 1))
print("[*] Patched i386-efi/linux.mod PE32+ fallback grub_errno bug cleanly")
PYEOF

echo "=== [5/8] Installing Compute Stick scripts, 2D-slim Xorg config, & KVM/THP tuning ==="
mkdir -p /mnt/target/usr/local/sbin /mnt/target/usr/local/bin
install -m 0755 "$SEED/enable-3d"       /mnt/target/usr/local/sbin/enable-3d
install -m 0755 "$SEED/install-to-emmc" /mnt/target/usr/local/sbin/install-to-emmc
install -m 0755 "$SEED/expand-rootfs"   /mnt/target/usr/local/sbin/expand-rootfs
install -m 0755 "$SEED/write-grub-cfg"  /mnt/target/usr/local/sbin/write-grub-cfg
install -m 0755 "$SEED/connect-wifi"    /mnt/target/usr/local/bin/connect-wifi
install -m 0755 "$SEED/stick-welcome"   /mnt/target/usr/local/bin/stick-welcome
install -m 0755 "$SEED/start-vm"        /mnt/target/usr/local/bin/start-vm

cat > /mnt/target/usr/local/bin/chromium <<'EOF'
#!/bin/sh
if [ ! -x /usr/bin/chromium ]; then
    echo "Chromium is not installed. Run: sudo apk add chromium" >&2
    exit 1
fi
EXTRA_FLAGS="--no-sandbox"
if [ -f /etc/X11/xorg.conf.d/10-2d-slim.conf ]; then
    EXTRA_FLAGS="$EXTRA_FLAGS --disable-gpu"
fi
exec /usr/bin/chromium $EXTRA_FLAGS "$@"
EOF
chmod 0755 /mnt/target/usr/local/bin/chromium

cat > /mnt/target/usr/local/sbin/disable-3d <<'EOF'
#!/bin/sh
exec /usr/local/sbin/enable-3d --off "$@"
EOF
chmod 0755 /mnt/target/usr/local/sbin/disable-3d

# Default to ultra-low-RAM 2D Xorg (no libgallium / libLLVM loaded)
mkdir -p /mnt/target/etc/X11/xorg.conf.d
cat > /mnt/target/etc/X11/xorg.conf.d/10-2d-slim.conf <<'EOF'
Section "Module"
    Disable "glx"
    Disable "glamoregl"
EndSection
EOF

cat > /mnt/target/etc/X11/Xwrapper.config <<'EOF'
allowed_users=anybody
needs_root_rights=yes
EOF

# Ensure mdevd sets root:video 0660 on /dev/dri/* and root:input 0660 on /dev/input/*
if ! grep -q "dri/card" /mnt/target/etc/mdev.conf 2>/dev/null; then
    cat >> /mnt/target/etc/mdev.conf <<'EOF'

# DRM/KMS, input, & wired Ethernet hotplug rules
card([0-9]+)	root:video 0660 =dri/
renderD([0-9]+)	root:video 0660 =dri/
controlD([0-9]+)	root:video 0660 =dri/
dri/.*		root:video 0660
fb([0-9]+)	root:video 0660
event([0-9]+)	root:input 0660 =input/
mice		root:input 0660 =input/
mouse([0-9]+)	root:input 0660 =input/
eth[0-9]+	root:root 0660 */usr/local/sbin/wired-hotplug
en[a-z0-9]+	root:root 0660 */usr/local/sbin/wired-hotplug
EOF
fi

# Note: no tmpfs on /tmp so Shmem stays near 0 MiB!
cat > /mnt/target/etc/fstab <<EOF
UUID=$ROOT_UUID  /          ext4  rw,noatime,commit=30,errors=remount-ro  0 1
UUID=$EFI_UUID   /boot/efi  vfat  rw,noatime,fmask=0022,dmask=0022        0 2
EOF

echo "computestick" > /mnt/target/etc/hostname
cat > /mnt/target/etc/hosts <<'EOF'
127.0.0.1   localhost computestick
::1         localhost computestick
EOF

cat > /mnt/target/etc/network/interfaces <<'EOF'
auto lo
iface lo inet loopback

auto eth0
iface eth0 inet dhcp
EOF

cat > /mnt/target/usr/local/sbin/wired-hotplug <<'EOF'
#!/bin/sh
IF="${1:-${MDEV:-}}"
[ -n "$IF" ] || exit 0
case "$IF" in
    lo|wlan*|wlp*|sit*|tun*|tap*|virbr*|docker*) exit 0 ;;
esac
PIDFILE="/run/udhcpc.${IF}.pid"
if [ "${ACTION:-add}" = "remove" ]; then
    if [ -f "$PIDFILE" ]; then
        kill "$(cat "$PIDFILE" 2>/dev/null)" 2>/dev/null || true
        rm -f "$PIDFILE"
    fi
    exit 0
fi
[ -d "/sys/class/net/$IF" ] || exit 0
[ ! -d "/sys/class/net/$IF/wireless" ] || exit 0
[ ! -d "/sys/class/net/$IF/phy80211" ] || exit 0
ip link set "$IF" up 2>/dev/null || true
if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE" 2>/dev/null)" 2>/dev/null; then
    exit 0
fi
udhcpc -b -i "$IF" -p "$PIDFILE" -x hostname:computestick >/dev/null 2>&1 &
EOF
chmod 0755 /mnt/target/usr/local/sbin/wired-hotplug

mkdir -p /mnt/target/etc/modules-load.d
cat > /mnt/target/etc/modules-load.d/computestick.conf <<'EOF'
i915
kvm_intel
r8723bs
hci_uart
snd_hdmi_lpe_audio
axp20x_i2c
axp288_adc
intel_soc_dts_iosf
zram
EOF

# Keep THP defrag set to madvise so QEMU gets 2 MiB EPT hugepages without background khugepaged churn
mkdir -p /mnt/target/etc/local.d
cat > /mnt/target/etc/local.d/computestick-tuning.start <<'EOF'
#!/bin/sh
if [ -f /sys/kernel/mm/transparent_hugepage/defrag ]; then
    echo madvise > /sys/kernel/mm/transparent_hugepage/defrag 2>/dev/null || true
fi
if [ -e /dev/kvm ]; then
    chgrp kvm /dev/kvm 2>/dev/null || true
    chmod 0660 /dev/kvm 2>/dev/null || true
fi
if [ -d /dev/dri ]; then
    chgrp -R video /dev/dri 2>/dev/null || true
    chmod 0660 /dev/dri/card* /dev/dri/renderD* 2>/dev/null || true
fi
if ! grep -q zram0 /proc/swaps 2>/dev/null; then
    modprobe zram num_devices=1 2>/dev/null || true
    if [ -b /dev/zram0 ]; then
        echo zstd > /sys/block/zram0/comp_algorithm 2>/dev/null || true
        echo 512M > /sys/block/zram0/disksize 2>/dev/null || true
        mkswap /dev/zram0 >/dev/null 2>&1 && swapon -p 100 /dev/zram0 2>/dev/null || true
    fi
fi
for d in /sys/class/net/eth* /sys/class/net/en*; do
    [ -e "$d" ] || continue
    /usr/local/sbin/wired-hotplug "${d##*/}"
done
EOF
chmod 0755 /mnt/target/etc/local.d/computestick-tuning.start

cat > /mnt/target/etc/conf.d/zram-init <<'EOF'
load_on_start=yes
unload_on_stop=yes
num_devices=1
type0=swap
flag0=max_comp_streams
size0=512
algo0=zstd
labl0=zram_swap
EOF

# Slim initramfs-lts with complete Bay Trail USB (EHCI + xHCI + role switch + UAS) + eMMC + pinctrl + VirtIO + ext4
mkdir -p /mnt/target/etc/mkinitfs/features.d
cat > /mnt/target/etc/mkinitfs/features.d/computestick.modules <<'EOF'
kernel/drivers/usb/host/*
kernel/drivers/usb/storage/*
kernel/drivers/usb/core/*
kernel/drivers/usb/common/*
kernel/drivers/usb/roles/*
kernel/drivers/usb/phy/*
kernel/drivers/usb/typec/*
kernel/drivers/hid/usbhid/*
kernel/drivers/hid/hid-generic*
kernel/drivers/hid/hid.ko*
kernel/drivers/mmc/*
kernel/drivers/pinctrl/intel/*
kernel/drivers/i2c/busses/i2c-designware*
kernel/drivers/mfd/intel_soc_pmic*
kernel/drivers/regulator/*
kernel/drivers/scsi/sd_mod*
kernel/drivers/scsi/scsi_mod*
kernel/drivers/block/virtio_blk*
kernel/drivers/virtio/*
EOF

cat > /mnt/target/etc/mkinitfs/mkinitfs.conf <<'EOF'
features="base usb mmc virtio computestick ext4"
EOF

cp /etc/resolv.conf /mnt/target/etc/resolv.conf
mount --bind /dev /mnt/target/dev
mount --bind /proc /mnt/target/proc
mount --bind /sys /mnt/target/sys

echo "=== [6/8] Configuring users, mdevd OpenRC services, slim initramfs, and dual GRUB ==="
chroot /mnt/target /bin/sh -eux <<CHROOT_EOF
echo "root:alpine" | chpasswd

if ! id stick >/dev/null 2>&1; then
    adduser -D -s /bin/sh stick
fi
echo "stick:alpine" | chpasswd

for grp in wheel video audio input kvm netdev plugdev disk tty; do
    addgroup "\$grp" 2>/dev/null || true
    addgroup stick "\$grp" 2>/dev/null || true
done

mkdir -p /etc/doas.d /etc/sudoers.d
echo "permit nopass :wheel" > /etc/doas.d/doas.conf
chmod 0600 /etc/doas.d/doas.conf
echo "%wheel ALL=(ALL:ALL) NOPASSWD: ALL" > /etc/sudoers.d/wheel
chmod 0440 /etc/sudoers.d/wheel

add_svc() {
    if [ -x "/etc/init.d/\$1" ]; then
        rc-update add "\$1" "\$2"
    fi
}

# Ultra-lean OpenRC tree: mdevd instead of eudev, NO dbus, NO NetworkManager, NO seatd!
add_svc devfs sysinit
add_svc dmesg sysinit
add_svc mdevd sysinit
add_svc mdevd-init sysinit
add_svc hwdrivers sysinit

add_svc modules boot
add_svc sysctl boot
add_svc hostname boot
add_svc bootmisc boot
add_svc urandom boot
add_svc zram-init boot

add_svc local default
add_svc dropbear default

add_svc mount-ro shutdown
add_svc killprocs shutdown
add_svc savecache shutdown

if [ -f /usr/libexec/Xorg.wrap ]; then
    chmod 4755 /usr/libexec/Xorg.wrap
elif [ -f /usr/libexec/Xorg ]; then
    chmod 4755 /usr/libexec/Xorg
fi

cat > /usr/local/sbin/autologin-stick <<'AUTOEOF'
#!/bin/sh
exec /bin/login -f stick
AUTOEOF
chmod 0755 /usr/local/sbin/autologin-stick
sed -i 's|^tty1::respawn:.*|tty1::respawn:/sbin/getty -n -l /usr/local/sbin/autologin-stick 38400 tty1 linux|' /etc/inittab
# Disable extra unused tty3..tty6 gettys to save even more idle processes/RAM!
sed -i 's|^tty[3-6]::respawn:|#&|' /etc/inittab

KVER="\$(ls /lib/modules | head -n1)"
depmod -a "\$KVER"
mkinitfs "\$KVER"

mkdir -p /boot/efi/EFI/BOOT/fonts /boot/efi/EFI/ubuntu /boot/efi/EFI/ALPINE /boot/efi/boot /boot/grub/fonts
if [ -f /usr/share/grub/unicode.pf2 ]; then
    cp /usr/share/grub/unicode.pf2 /boot/grub/fonts/unicode.pf2
    cp /usr/share/grub/unicode.pf2 /boot/efi/EFI/BOOT/fonts/unicode.pf2
fi
GRUB_MODS="part_gpt part_msdos fat ext2 normal configfile search search_fs_file search_fs_uuid search_label linux chain boot efi_gop all_video gfxterm font echo test ls reboot halt"

grub-mkimage -O x86_64-efi -d /usr/lib/grub/x86_64-efi \
    -o /boot/efi/EFI/BOOT/BOOTX64.EFI -p /EFI/BOOT \$GRUB_MODS

grub-mkimage -O i386-efi -d /usr/lib/grub/i386-efi \
    -o /boot/efi/EFI/BOOT/BOOTIA32.EFI -p /EFI/BOOT \$GRUB_MODS

cp /boot/efi/EFI/BOOT/BOOTX64.EFI /boot/efi/EFI/ubuntu/grubx64.efi
cp /boot/efi/EFI/BOOT/BOOTX64.EFI /boot/efi/EFI/ubuntu/shimx64.efi
CHROOT_EOF

echo "=== [6b/8] Staging FAT32 ESP kernel/initramfs, vmlinuz-legacy, and standalone ALPINE64.EFI UKI ==="
set +x
INITFS_LIST="$(chroot /mnt/target /sbin/mkinitfs -l "$KVER_HOST")"
for mod in ehci-pci intel-xhci-usb-role-switch uas xhci-pci sdhci-acpi pinctrl-baytrail mmc_block; do
    mod_alt="$(printf '%s' "$mod" | tr '-' '_')"
    mod_upper="$(printf '%s' "$mod_alt" | tr 'a-z' 'A-Z')"
    if ! printf '%s\n' "$INITFS_LIST" | grep -qE "($mod|$mod_alt)\.ko" && \
       ! grep -qE "($mod|$mod_alt)" "/mnt/target/lib/modules/$KVER_HOST/modules.builtin" "/mnt/target/lib/modules/$KVER_HOST/modules.builtin.modinfo" 2>/dev/null && \
       ! grep -qE "^CONFIG_.*${mod_upper}=y" /mnt/target/boot/config-* 2>/dev/null; then
        echo "ERROR: Required Bay Trail module '$mod' missing from initramfs-lts and kernel!" >&2
        exit 1
    fi
done
set -x
echo "[*] Verified all Bay Trail EHCI/xHCI/role-switch/UAS/eMMC/pinctrl drivers in initramfs-lts + vmlinuz-lts"

cp /mnt/target/boot/vmlinuz-lts /mnt/target/boot/efi/boot/vmlinuz-lts
cp /mnt/target/boot/initramfs-lts /mnt/target/boot/efi/boot/initramfs-lts

# Create /boot/vmlinuz-legacy (and copy to ESP) with PE OptionalHeader.MajorImageVersion zeroed
# so GRUB 2.16 sets initrd_use_loadfile2=0 and uses direct pre-ExitBootServices RAM preload
python3 - <<'PYEOF'
import struct

src = "/mnt/target/boot/vmlinuz-lts"
for dst in ("/mnt/target/boot/vmlinuz-legacy", "/mnt/target/boot/efi/boot/vmlinuz-legacy"):
    buf = bytearray(open(src, "rb").read())
    assert buf[:2] == b"MZ", "Missing MZ header"
    pe_off = struct.unpack_from("<I", buf, 0x3C)[0]
    assert buf[pe_off:pe_off + 4] == b"PE\x00\x00", "Missing PE signature"
    opt_off = pe_off + 24
    magic = struct.unpack_from("<H", buf, opt_off)[0]
    assert magic == 0x20B, f"Unexpected PE OptionalHeader magic: {hex(magic)}"
    maj_img_off = opt_off + 44  # pe_off + 0x44 == OptionalHeader.MajorImageVersion
    old_ver = struct.unpack_from("<H", buf, maj_img_off)[0]
    struct.pack_into("<H", buf, maj_img_off, 0)
    open(dst, "wb").write(buf)
print(f"[*] Created vmlinuz-legacy on ext4 + ESP (PE offset {hex(pe_off)}, MajorImageVersion {old_ver} -> 0)")
PYEOF

# Build standalone 64-bit Unified Kernel Image (/EFI/ALPINE/ALPINE64.EFI) WITH baked-in .cmdline
# (using LABEL=ALPINE_ROOT so it works both as GRUB entry #4 AND directly from UEFI Shell, even after install-to-emmc!)
UKI_CMDLINE="root=LABEL=ALPINE_ROOT rw rootfstype=ext4 usbdelay=10 rootwait modules=ehci-pci,ehci-hcd,xhci-pci,xhci-hcd,intel-xhci-usb-role-switch,usb-storage,uas,sd-mod,mmc_block,sdhci-acpi,sdhci-pci,ext4 intel_idle.max_cstate=1 transparent_hugepage=madvise i915.fastboot=1"
ukify build \
    --linux=/mnt/target/boot/vmlinuz-lts \
    --initrd=/mnt/target/boot/initramfs-lts \
    --cmdline="$UKI_CMDLINE" \
    --efi-arch=x64 \
    --stub=/usr/lib/systemd/boot/efi/linuxx64.efi.stub \
    --output=/mnt/target/boot/efi/EFI/ALPINE/ALPINE64.EFI

/mnt/target/usr/local/sbin/write-grub-cfg "$ROOT_UUID" "$EFI_UUID" \
    /mnt/target/boot/grub/grub.cfg \
    /mnt/target/boot/efi/EFI/BOOT/grub.cfg \
    /mnt/target/boot/efi/EFI/ubuntu/grub.cfg

echo "=== [7/8] Configuring FLWM desktop & right-click menu (~/.wmx) ==="
install -m 0755 "$SEED/xinitrc" /mnt/target/home/stick/.xinitrc

cat > /mnt/target/home/stick/.profile <<'EOF'
export PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"
if [ -z "${DISPLAY:-}" ] && [ "$(tty 2>/dev/null)" = "/dev/tty1" ] && ! grep -qw nox /proc/cmdline; then
    startx > /tmp/startx.log 2>&1 || echo "[!] Xorg exited; check /tmp/startx.log or run 'startx'."
fi
EOF

WMX="/mnt/target/home/stick/.wmx"
mkdir -p "$WMX"

write_wmx() {
    f="$WMX/$1"
    shift
    printf '#!/bin/sh\n%s\n' "$*" > "$f"
    chmod 0755 "$f"
}

write_wmx "Terminal (st)"                 'exec st'
write_wmx "QEMU VM Launcher (start-vm)"   'exec st -t "QEMU/KVM VM Launcher" -e sh -c "/usr/local/bin/start-vm; exec /bin/sh -l"'
write_wmx "Web Browser (Dillo)"           'exec dillo'
write_wmx "File Manager (Xfe)"            'exec xfe'
write_wmx "Wi-Fi Connect (RTL8723BS)"     'exec st -t "Wi-Fi Setup" -e sh -c "doas /usr/local/bin/connect-wifi; printf \"\nPress Enter to close...\"; read _"'
write_wmx "Audio Mixer (alsamixer)"       'exec st -t "ALSA Mixer" -e alsamixer'
write_wmx "Enable 3D Graphics (Mesa)"     'exec st -t "Enable 3D Mesa OpenGL" -e sh -c "doas /usr/local/sbin/enable-3d; printf \"\nPress Enter to close...\"; read _"'
write_wmx "Disable 3D (2D Ultra-Slim)"    'exec st -t "Disable 3D (Save RAM)" -e sh -c "doas /usr/local/sbin/disable-3d; printf \"\nPress Enter to close...\"; read _"'
write_wmx "Expand USB Disk to 100%"       'exec st -t "Expand Root Partition" -e sh -c "doas /usr/local/sbin/expand-rootfs; printf \"\nPress Enter to close...\"; read _"'
write_wmx "Install to Internal 8GB eMMC"  'exec st -t "Install Alpine-Slim to 8GB eMMC" -e sh -c "doas /usr/local/sbin/install-to-emmc; printf \"\nPress Enter to close...\"; read _"'
write_wmx "Reboot Compute Stick"          'exec doas reboot'
write_wmx "Power Off Compute Stick"       'exec doas poweroff'

chroot /mnt/target chown -R stick:stick /home/stick

echo "=== [8/8] Cleaning caches, zeroing free blocks, and unmounting ==="
rm -rf /mnt/target/var/cache/apk/* /mnt/target/tmp/*
dd if=/dev/zero of=/mnt/target/zero.fill bs=4M 2>/dev/null || true
rm -f /mnt/target/zero.fill

umount /mnt/target/sys
umount /mnt/target/proc
umount /mnt/target/dev
df -h /mnt/target /mnt/target/boot/efi
ls -lh /mnt/target/boot/ /mnt/target/boot/efi/boot/ /mnt/target/boot/efi/EFI/ALPINE/ /mnt/target/boot/efi/EFI/BOOT/
sync
umount /mnt/target/boot/efi
umount /mnt/target
sync
echo "=== ALPINE_SLIM_BUILD_SUCCESS ==="
poweroff -f
