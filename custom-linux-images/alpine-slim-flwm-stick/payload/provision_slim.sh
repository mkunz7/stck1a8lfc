#!/bin/sh
# Assembles the ultra-low-RAM Alpine-Slim 3.25 + FLWM dual-UEFI disk image for STCK1A8LFC
# - No Mesa/LLVM at boot (toggleable anytime via 'doas enable-3d' / 'doas disable-3d')
# - No NetworkManager / dbus / seatd (on-demand 'doas connect-wifi' via wpa_supplicant + udhcpc)
# - mdevd + libudev-zero instead of eudev daemon
# - st (Suckless Terminal) + xfe + dillo (0 RAM until opened)
# - Slim ~5 MiB initramfs-lts + targeted STCK1A8LFC firmware + transparent_hugepage=madvise + /dev/kvm ready
set -eux

DISK="/dev/vda"
SEED="/mnt/seed"

cat > /etc/apk/repositories <<'EOF'
https://dl-cdn.alpinelinux.org/alpine/latest-stable/main
https://dl-cdn.alpinelinux.org/alpine/latest-stable/community
EOF
apk update
apk add --no-cache sgdisk dosfstools e2fsprogs e2fsprogs-extra util-linux blkid tar gzip python3 systemd-efistub ukify

echo "=== [1/8] Partitioning $DISK (GPT: 128 MiB Dual-UEFI ESP + ext4 Root) ==="
sgdisk --zap-all "$DISK"
sgdisk -n 1:2048:+128M -t 1:EF00 -c 1:"ALPINE_ESP" "$DISK"
sgdisk -n 2:0:0        -t 2:8300 -c 2:"ALPINE_ROOT" "$DISK"
mdev -s
sleep 1

mkfs.vfat -F 32 -n ALPINE_EFI "${DISK}1"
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

echo "=== [3/8] Extracting ONLY exact STCK1A8LFC firmware blobs (<250 KB vs 550 MB) ==="
mkdir -p /tmp/fw_pkgs /tmp/fw_unpack /mnt/target/lib/firmware/rtlwifi /mnt/target/lib/firmware/rtl_bt /mnt/target/lib/firmware/rtl_nic
(cd /tmp/fw_pkgs && apk fetch linux-firmware-rtlwifi linux-firmware-rtl_bt linux-firmware-rtl_nic)
for a in /tmp/fw_pkgs/*.apk; do
    tar -xzf "$a" -C /tmp/fw_unpack 2>/dev/null || true
done
cp -a /tmp/fw_unpack/lib/firmware/rtlwifi/rtl8723bs* /mnt/target/lib/firmware/rtlwifi/ 2>/dev/null || true
cp -a /tmp/fw_unpack/lib/firmware/rtl_bt/rtl8723bs*  /mnt/target/lib/firmware/rtl_bt/  2>/dev/null || true
cp -a /tmp/fw_unpack/lib/firmware/rtl_nic/rtl8153*   /mnt/target/lib/firmware/rtl_nic/ 2>/dev/null || true
rm -rf /tmp/fw_pkgs /tmp/fw_unpack
ls -lh /mnt/target/lib/firmware/rtlwifi/ /mnt/target/lib/firmware/rtl_bt/ /mnt/target/lib/firmware/rtl_nic/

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
EOF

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
if ! grep -q zram0 /proc/swaps 2>/dev/null; then
    modprobe zram num_devices=1 2>/dev/null || true
    if [ -b /dev/zram0 ]; then
        echo zstd > /sys/block/zram0/comp_algorithm 2>/dev/null || true
        echo 512M > /sys/block/zram0/disksize 2>/dev/null || true
        mkswap /dev/zram0 >/dev/null 2>&1 && swapon -p 100 /dev/zram0 2>/dev/null || true
    fi
fi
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

# Slim initramfs-lts with complete Bay Trail USB (incl. role switch & UAS) + eMMC + pinctrl + VirtIO + ext4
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

mkdir -p /etc/doas.d
echo "permit nopass :wheel" > /etc/doas.d/doas.conf
chmod 0600 /etc/doas.d/doas.conf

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
mkinitfs "\$KVER"

mkdir -p /boot/efi/EFI/BOOT /boot/efi/EFI/ubuntu /boot/efi/EFI/ALPINE /boot/efi/boot /boot/grub
GRUB_MODS="part_gpt part_msdos fat ext2 normal configfile search search_fs_file search_fs_uuid search_label linux chain boot efi_gop all_video gfxterm font echo test ls reboot halt"

grub-mkimage -O x86_64-efi -d /usr/lib/grub/x86_64-efi \
    -o /boot/efi/EFI/BOOT/BOOTX64.EFI -p /EFI/BOOT \$GRUB_MODS

grub-mkimage -O i386-efi -d /usr/lib/grub/i386-efi \
    -o /boot/efi/EFI/BOOT/BOOTIA32.EFI -p /EFI/BOOT \$GRUB_MODS

cp /boot/efi/EFI/BOOT/BOOTX64.EFI /boot/efi/EFI/ubuntu/grubx64.efi
cp /boot/efi/EFI/BOOT/BOOTX64.EFI /boot/efi/EFI/ubuntu/shimx64.efi
CHROOT_EOF

echo "=== [6b/8] Staging FAT32 ESP kernel/initramfs, vmlinuz-legacy, and 64-bit UKI (ALPINE64.EFI) ==="
set +x
KVER_HOST="$(ls /mnt/target/lib/modules | head -n1)"
INITFS_LIST="$(chroot /mnt/target /sbin/mkinitfs -l "$KVER_HOST")"
for mod in intel-xhci-usb-role-switch uas xhci-pci sdhci-acpi pinctrl-baytrail mmc_block; do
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
echo "[*] Verified all Bay Trail USB/role-switch/UAS/eMMC/pinctrl drivers in initramfs-lts + vmlinuz-lts"

cp /mnt/target/boot/vmlinuz-lts /mnt/target/boot/efi/boot/vmlinuz-lts
cp /mnt/target/boot/initramfs-lts /mnt/target/boot/efi/boot/initramfs-lts

# Create /boot/efi/boot/vmlinuz-legacy with PE OptionalHeader.MajorImageVersion zeroed
# so GRUB 2.16 sets initrd_use_loadfile2=0 and uses direct pre-ExitBootServices RAM preload
python3 - <<'PYEOF'
import struct

src = "/mnt/target/boot/vmlinuz-lts"
dst = "/mnt/target/boot/efi/boot/vmlinuz-legacy"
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
print(f"[*] Created vmlinuz-legacy (PE offset {hex(pe_off)}, MajorImageVersion {old_ver} -> 0)")
PYEOF

# Build 64-bit Unified Kernel Image without a hardcoded .cmdline section so GRUB chainloader
# LoadOptions supply each menuentry's exact kernel command line while systemd-stub serves .initrd from RAM
ukify build \
    --linux=/mnt/target/boot/vmlinuz-lts \
    --initrd=/mnt/target/boot/initramfs-lts \
    --efi-arch=x64 \
    --stub=/usr/lib/systemd/boot/efi/linuxx64.efi.stub \
    --output=/mnt/target/boot/efi/EFI/ALPINE/ALPINE64.EFI

objdump -h /mnt/target/boot/efi/EFI/ALPINE/ALPINE64.EFI
if objdump -h /mnt/target/boot/efi/EFI/ALPINE/ALPINE64.EFI | grep -q '\.cmdline'; then
    echo "ERROR: ALPINE64.EFI unexpectedly contains a .cmdline section!" >&2
    exit 1
fi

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
