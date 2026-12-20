#!/bin/sh
# Runs inside the Alpine builder VM to assemble a clean, bootable dual-arch UEFI
# (BOOTIA32.EFI + BOOTX64.EFI) Alpine Linux 3.25 + FLWM disk image for Intel Compute Stick STCK1A8LFC.
set -eux

DISK="/dev/vda"
SEED="/mnt/seed"

cat > /etc/apk/repositories <<'EOF'
https://dl-cdn.alpinelinux.org/alpine/latest-stable/main
https://dl-cdn.alpinelinux.org/alpine/latest-stable/community
EOF
apk update

echo "=== [1/8] Partitioning $DISK (GPT: 128 MiB ESP + ext4 Root) ==="
apk add --no-cache sgdisk dosfstools e2fsprogs e2fsprogs-extra util-linux blkid

sgdisk --zap-all "$DISK"
sgdisk -n 1:2048:+128M -t 1:EF00 -c 1:"ALPINE_ESP" "$DISK"
sgdisk -n 2:0:0        -t 2:8300 -c 2:"ALPINE_ROOT" "$DISK"
mdev -s
sleep 1

mkfs.vfat -F 32 -n ALPINE_EFI "${DISK}1"
mkfs.ext4 -F -L ALPINE_ROOT -O ^metadata_csum_seed "${DISK}2"

EFI_UUID="$(blkid -s UUID -o value "${DISK}1")"
ROOT_UUID="$(blkid -s UUID -o value "${DISK}2")"
echo "EFI_UUID=$EFI_UUID  ROOT_UUID=$ROOT_UUID"

mkdir -p /mnt/target
mount -t ext4 -o noatime "${DISK}2" /mnt/target
mkdir -p /mnt/target/boot/efi
mount -t vfat "${DISK}1" /mnt/target/boot/efi

echo "=== [2/8] Bootstrapping Alpine 3.25 x86_64 base + FLWM + Bay Trail firmware ==="
mkdir -p /mnt/target/etc/apk
cat > /mnt/target/etc/apk/repositories <<'EOF'
https://dl-cdn.alpinelinux.org/alpine/latest-stable/main
https://dl-cdn.alpinelinux.org/alpine/latest-stable/community
EOF

apk --root /mnt/target --initdb --keys-dir /etc/apk/keys add --no-cache \
    alpine-base \
    openrc \
    busybox-openrc \
    busybox-mdev-openrc \
    linux-lts \
    linux-firmware-rtlwifi \
    linux-firmware-rtl_bt \
    linux-firmware-rtl_nic \
    linux-firmware-intel \
    mkinitfs \
    grub \
    grub-efi \
    efibootmgr \
    e2fsprogs \
    e2fsprogs-extra \
    dosfstools \
    parted \
    sgdisk \
    gptfdisk \
    cloud-utils-growpart \
    util-linux \
    lsblk \
    blkid \
    rsync \
    doas \
    zram-init \
    eudev \
    eudev-openrc \
    seatd \
    seatd-openrc \
    dbus \
    dbus-openrc \
    acpid \
    acpid-openrc \
    networkmanager \
    networkmanager-openrc \
    networkmanager-wifi \
    networkmanager-tui \
    wpa_supplicant \
    bluez \
    bluez-openrc \
    alsa-utils \
    alsa-utils-openrc \
    xorg-server \
    xinit \
    xf86-input-libinput \
    xf86-video-fbdev \
    xf86-video-vesa \
    mesa-dri-gallium \
    mesa-va-gallium \
    libva-intel-driver \
    flwm \
    xterm \
    dillo \
    pcmanfm \
    htop \
    font-dejavu \
    xsetroot \
    xrandr \
    xrdb \
    setxkbmap \
    qemu-system-x86_64 \
    qemu-img \
    qemu-ui-sdl \
    qemu-ui-curses \
    qemu-audio-alsa \
    qemu-hw-display-virtio-vga \
    qemu-hw-display-virtio-gpu-pci \
    qemu-hw-usb-host \
    ovmf

echo "=== [3/8] Installing 32-bit IA32 GRUB EFI modules alongside 64-bit X64 GRUB EFI ==="
mkdir -p /tmp/ia32_grub
tar -xzf "$SEED/grub-efi-ia32.apk" -C /tmp/ia32_grub usr/lib/grub/i386-efi 2>/dev/null || \
    tar -xzf "$SEED/grub-efi-ia32.apk" -C /tmp/ia32_grub 2>/dev/null || true
cp -a /tmp/ia32_grub/usr/lib/grub/i386-efi /mnt/target/usr/lib/grub/

echo "=== [4/8] Installing Compute Stick utilities & FLWM desktop configuration ==="
mkdir -p /mnt/target/usr/local/sbin /mnt/target/usr/local/bin
install -m 0755 "$SEED/install-to-emmc" /mnt/target/usr/local/sbin/install-to-emmc
install -m 0755 "$SEED/expand-rootfs"   /mnt/target/usr/local/sbin/expand-rootfs
install -m 0755 "$SEED/write-grub-cfg"  /mnt/target/usr/local/sbin/write-grub-cfg
install -m 0755 "$SEED/stick-welcome"   /mnt/target/usr/local/bin/stick-welcome
install -m 0755 "$SEED/start-vm"        /mnt/target/usr/local/bin/start-vm

cat > /mnt/target/etc/fstab <<EOF
UUID=$ROOT_UUID  /          ext4  rw,noatime,commit=30,errors=remount-ro  0 1
UUID=$EFI_UUID   /boot/efi  vfat  rw,noatime,fmask=0022,dmask=0022        0 2
tmpfs            /tmp       tmpfs nosuid,nodev,size=256m                  0 0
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

mkdir -p /mnt/target/etc/NetworkManager/conf.d
cat > /mnt/target/etc/NetworkManager/conf.d/wifi-powersave.conf <<'EOF'
[connection]
# Keep RTL8723BS SDIO Wi-Fi responsive on Bay Trail
wifi.powersave = 2
EOF

mkdir -p /mnt/target/etc/modules-load.d
cat > /mnt/target/etc/modules-load.d/computestick.conf <<'EOF'
kvm_intel
r8723bs
hci_uart
snd_hdmi_lpe_audio
axp20x_i2c
axp288_adc
intel_soc_dts_iosf
zram
EOF

mkdir -p /mnt/target/etc/local.d
cat > /mnt/target/etc/local.d/kvm-tuning.start <<'EOF'
#!/bin/sh
if [ -f /sys/kernel/mm/transparent_hugepage/enabled ]; then
    echo madvise > /sys/kernel/mm/transparent_hugepage/enabled 2>/dev/null || true
fi
if [ -f /sys/kernel/mm/transparent_hugepage/defrag ]; then
    echo madvise > /sys/kernel/mm/transparent_hugepage/defrag 2>/dev/null || true
fi
if [ -e /dev/kvm ]; then
    chgrp kvm /dev/kvm 2>/dev/null || true
    chmod 0660 /dev/kvm 2>/dev/null || true
fi
EOF
chmod 0755 /mnt/target/etc/local.d/kvm-tuning.start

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

cat > /mnt/target/etc/mkinitfs/mkinitfs.conf <<'EOF'
features="ata base ide kms mmc nvme scsi usb virtio ext4"
EOF

cp /etc/resolv.conf /mnt/target/etc/resolv.conf
mount --bind /dev /mnt/target/dev
mount --bind /proc /mnt/target/proc
mount --bind /sys /mnt/target/sys

echo "=== [5/8] Configuring users, OpenRC services, initramfs, and FLWM inside chroot ==="
chroot /mnt/target /bin/sh -eux <<CHROOT_EOF
echo "root:alpine" | chpasswd

if ! id stick >/dev/null 2>&1; then
    adduser -D -s /bin/sh stick
fi
echo "stick:alpine" | chpasswd

for grp in wheel video audio input kvm seat netdev plugdev disk; do
    addgroup "\$grp" 2>/dev/null || true
    addgroup stick "\$grp" 2>/dev/null || true
done

mkdir -p /etc/doas.d
echo "permit nopass :wheel" > /etc/doas.d/doas.conf
chmod 0600 /etc/doas.d/doas.conf

# Enable OpenRC runlevels safely
add_svc() {
    if [ -x "/etc/init.d/\$1" ]; then
        rc-update add "\$1" "\$2"
    fi
}

add_svc devfs sysinit
add_svc dmesg sysinit
add_svc udev sysinit
add_svc udev-trigger sysinit
add_svc udev-settle sysinit
add_svc hwdrivers sysinit

add_svc modules boot
add_svc sysctl boot
add_svc hostname boot
add_svc bootmisc boot
add_svc syslog boot
add_svc urandom boot
add_svc zram-init boot

add_svc udev-postmount default
add_svc seatd default
add_svc dbus default
add_svc networkmanager default
add_svc NetworkManager default
add_svc alsa default
add_svc acpid default
add_svc local default

add_svc mount-ro shutdown
add_svc killprocs shutdown
add_svc savecache shutdown

# Ensure Xorg can acquire VT / DRM master cleanly when launched via startx by user 'stick'
mkdir -p /etc/X11
cat > /etc/X11/Xwrapper.config <<'XWEOF'
allowed_users=anybody
needs_root_rights=auto
XWEOF
if [ -f /usr/libexec/Xorg.wrap ]; then
    chmod 4755 /usr/libexec/Xorg.wrap
elif [ -f /usr/libexec/Xorg ]; then
    chmod 4755 /usr/libexec/Xorg
fi

# Configure tty1 autologin into stick -> Xorg + FLWM
cat > /usr/local/sbin/autologin-stick <<'AUTOEOF'
#!/bin/sh
exec /bin/login -f stick
AUTOEOF
chmod 0755 /usr/local/sbin/autologin-stick
sed -i 's|^tty1::respawn:.*|tty1::respawn:/sbin/getty -n -l /usr/local/sbin/autologin-stick 38400 tty1 linux|' /etc/inittab

# Rebuild initramfs with USB + eMMC (sdhci_acpi / mmc_block) + i915 KMS + VirtIO
KVER="\$(ls /lib/modules | head -n1)"
mkinitfs "\$KVER"

# Build dual-architecture standalone GRUB2 EFI loaders (64-bit X64 + 32-bit IA32)
mkdir -p /boot/efi/EFI/BOOT /boot/efi/EFI/ubuntu /boot/grub
GRUB_MODS="part_gpt part_msdos fat ext2 normal configfile search search_fs_uuid search_label linux boot efi_gop all_video gfxterm font echo test ls reboot halt"

grub-mkimage -O x86_64-efi -d /usr/lib/grub/x86_64-efi \
    -o /boot/efi/EFI/BOOT/BOOTX64.EFI -p /EFI/BOOT \$GRUB_MODS

grub-mkimage -O i386-efi -d /usr/lib/grub/i386-efi \
    -o /boot/efi/EFI/BOOT/BOOTIA32.EFI -p /EFI/BOOT \$GRUB_MODS

# Also populate \EFI\ubuntu\shimx64.efi & grubx64.efi for STCK1A8LFC Ubuntu 64-bit BIOS mode NVRAM entry
cp /boot/efi/EFI/BOOT/BOOTX64.EFI /boot/efi/EFI/ubuntu/grubx64.efi
cp /boot/efi/EFI/BOOT/BOOTX64.EFI /boot/efi/EFI/ubuntu/shimx64.efi

/usr/local/sbin/write-grub-cfg "$ROOT_UUID" \
    /boot/grub/grub.cfg \
    /boot/efi/EFI/BOOT/grub.cfg \
    /boot/efi/EFI/ubuntu/grub.cfg
CHROOT_EOF

echo "=== [6/8] Configuring FLWM desktop & right-click menu (~/.wmx) for user stick ==="
install -m 0644 "$SEED/Xresources" /mnt/target/home/stick/.Xresources
install -m 0755 "$SEED/xinitrc"    /mnt/target/home/stick/.xinitrc

cat > /mnt/target/home/stick/.profile <<'EOF'
export PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"
if [ -z "${DISPLAY:-}" ] && [ "$(tty 2>/dev/null)" = "/dev/tty1" ]; then
    echo "[*] Starting FLWM X11 Desktop (logs: /tmp/startx.log)..."
    startx > /tmp/startx.log 2>&1 || echo "[!] Xorg exited; run 'cat /tmp/startx.log' or 'startx' to retry."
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

write_wmx "Terminal"                    'exec xterm'
write_wmx "QEMU VM Launcher (start-vm)" 'exec xterm -title "QEMU/KVM VM Launcher" -e sh -c "/usr/local/bin/start-vm; exec /bin/sh -l"'
write_wmx "Web Browser (Dillo)"         'exec dillo'
write_wmx "File Manager (PCManFM)"      'exec pcmanfm'
write_wmx "Wi-Fi Setup (nmtui)"         'exec xterm -title "Wi-Fi Setup (RTL8723BS)" -e doas nmtui'
write_wmx "Audio Mixer (alsamixer)"     'exec xterm -title "ALSA Audio Mixer" -e alsamixer'
write_wmx "System Monitor (htop)"       'exec xterm -title "System Monitor" -e htop'
write_wmx "Expand USB Disk to 100%"     'exec xterm -title "Expand Root Partition" -e sh -c "doas /usr/local/sbin/expand-rootfs; printf \"\nPress Enter to close...\"; read _"'
write_wmx "Install to Internal 8GB eMMC" 'exec xterm -title "Install Alpine FLWM to 8GB eMMC" -e sh -c "doas /usr/local/sbin/install-to-emmc; printf \"\nPress Enter to close...\"; read _"'
write_wmx "Reboot Compute Stick"        'exec doas reboot'
write_wmx "Power Off Compute Stick"     'exec doas poweroff'

chroot /mnt/target chown -R stick:stick /home/stick

echo "=== [7/8] Cleaning caches and zeroing free blocks for compact image compression ==="
rm -rf /mnt/target/var/cache/apk/* /mnt/target/tmp/*
dd if=/dev/zero of=/mnt/target/zero.fill bs=1M 2>/dev/null || true
rm -f /mnt/target/zero.fill

echo "=== [8/8] Unmounting cleanly ==="
umount /mnt/target/sys
umount /mnt/target/proc
umount /mnt/target/dev
df -h /mnt/target /mnt/target/boot/efi
ls -lh /mnt/target/boot/efi/EFI/BOOT/ /mnt/target/boot/
sync
umount /mnt/target/boot/efi
umount /mnt/target
sync
echo "=== ALPINE_FLWM_BUILD_SUCCESS ==="
poweroff -f
