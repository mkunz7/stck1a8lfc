#!/bin/sh
# Assembles a tiny Debian 13 (Trixie) + Fluxbox + Rofi + Tint2 + 3D Mesa + Chromium
# dual-UEFI disk image for Intel Compute Stick (STCK1A8LFC)
set -eux

DISK="/dev/vda"
SEED="/mnt/seed"
DEB_MIRROR="https://deb.debian.org/debian"

cat > /etc/apk/repositories <<'EOF'
https://dl-cdn.alpinelinux.org/alpine/latest-stable/main
https://dl-cdn.alpinelinux.org/alpine/latest-stable/community
EOF
apk update
apk add --no-cache \
    debootstrap debian-archive-keyring perl dpkg xz tar gzip \
    sgdisk dosfstools e2fsprogs e2fsprogs-extra util-linux blkid python3

echo "=== [1/8] Partitioning $DISK (GPT: 200 MiB Dual-UEFI ESP + ext4 Root) ==="
sgdisk --zap-all "$DISK"
sgdisk -n 1:2048:+200M -t 1:EF00 -c 1:"DEBIAN_ESP" "$DISK"
sgdisk -n 2:0:0        -t 2:8300 -c 2:"DEBIAN_ROOT" "$DISK"
mdev -s
sleep 1

mkfs.vfat -F 32 -s 4 -n DEBIAN_EFI "${DISK}1"
mkfs.ext4 -F -L DEBIAN_ROOT -O ^metadata_csum_seed "${DISK}2"

EFI_UUID="$(blkid -s UUID -o value "${DISK}1")"
ROOT_UUID="$(blkid -s UUID -o value "${DISK}2")"

mkdir -p /mnt/target
mount -t ext4 -o noatime "${DISK}2" /mnt/target
mkdir -p /mnt/target/boot/efi
mount -t vfat "${DISK}1" /mnt/target/boot/efi

echo "=== [2/8] Debootstrapping Debian 13 (Trixie) minbase x86_64 ==="
debootstrap --variant=minbase --arch=amd64 --components=main,non-free-firmware \
    --keyring=/usr/share/keyrings/debian-archive-keyring.gpg \
    trixie /mnt/target "$DEB_MIRROR"

mkdir -p /mnt/target/etc/apt/apt.conf.d
cat > /mnt/target/etc/apt/apt.conf.d/01norecommends <<'EOF'
APT::Install-Recommends "false";
APT::Install-Suggests "false";
EOF

cat > /mnt/target/etc/apt/sources.list <<EOF
deb $DEB_MIRROR trixie main contrib non-free non-free-firmware
deb $DEB_MIRROR trixie-updates main contrib non-free non-free-firmware
deb https://security.debian.org/debian-security trixie-security main contrib non-free non-free-firmware
EOF

cp /etc/resolv.conf /mnt/target/etc/resolv.conf
mount --bind /dev /mnt/target/dev
mount --bind /dev/pts /mnt/target/dev/pts 2>/dev/null || { mkdir -p /mnt/target/dev/pts; mount -t devpts devpts /mnt/target/dev/pts; }
mount -t proc proc /mnt/target/proc
mount -t sysfs sysfs /mnt/target/sys

cat > /mnt/target/etc/fstab <<EOF
UUID=$ROOT_UUID  /          ext4  rw,noatime,commit=30,errors=remount-ro  0 1
UUID=$EFI_UUID   /boot/efi  vfat  rw,noatime,fmask=0022,dmask=0022        0 2
EOF

echo "computestick" > /mnt/target/etc/hostname
cat > /mnt/target/etc/hosts <<'EOF'
127.0.0.1   localhost computestick
::1         localhost computestick
EOF

echo "=== [3/8] Installing Debian kernel, Dual-UEFI GRUB, 3D Mesa, Fluxbox, Rofi, Tint2, Fastfetch, & Chromium ==="
chroot /mnt/target /bin/sh -eux <<'CHROOT_EOF'
export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y --no-install-recommends \
    linux-image-amd64 initramfs-tools \
    grub-common grub-efi-amd64-bin grub-efi-ia32-bin \
    systemd-sysv systemd-timesyncd udev kmod sudo dropbear-bin zstd \
    zram-tools dosfstools e2fsprogs gdisk parted curl unzip \
    wpasupplicant iw udhcpc iproute2 iputils-ping ca-certificates \
    bluez alsa-utils \
    xserver-xorg-core xserver-xorg-input-libinput xserver-xorg-video-fbdev \
    xinit x11-xserver-utils \
    libgl1-mesa-dri libglx-mesa0 mesa-utils mesa-vulkan-drivers vulkan-tools i965-va-driver \
    fuse3 libfuse2t64 zenity \
    fluxbox rofi tint2 gsimplecal fastfetch falkon mangohud \
    stterm xfe fonts-dejavu-core fonts-dejavu-extra

# Enable 32-bit i386 multiarch + runtime libs for Halo OpenCE, 32-bit games, and MangoHud
dpkg --add-architecture i386
apt-get update
apt-get install -y --no-install-recommends \
    libc6:i386 libstdc++6:i386 libgl1:i386 libgl1-mesa-dri:i386 libasound2t64:i386 \
    libx11-6:i386 libxext6:i386 libxcursor1:i386 libxrandr2:i386 libxi6:i386 \
    libxfixes3:i386 libxss1:i386 libudev1:i386 libxrender1:i386 libxinerama1:i386 \
    mangohud:i386

# Prevent unnecessary docs/manpages bloat while keeping system functional
apt-get clean
rm -rf /var/lib/apt/lists/*
CHROOT_EOF

echo "=== [4/8] Installing exact STCK1A8LFC RTL8723BS/RTL8153 firmware blobs (<250 KB) ==="
mkdir -p /tmp/fw_pkgs /tmp/fw_unpack /mnt/target/lib/firmware/rtlwifi /mnt/target/lib/firmware/rtl_bt /mnt/target/lib/firmware/rtl_nic
(cd /tmp/fw_pkgs && apk fetch linux-firmware-rtlwifi linux-firmware-rtl_bt linux-firmware-rtl_nic)
for a in /tmp/fw_pkgs/*.apk; do
    tar -xzf "$a" -C /tmp/fw_unpack 2>/dev/null || true
done
cp -L /tmp/fw_unpack/lib/firmware/rtlwifi/rtl8723bs* /mnt/target/lib/firmware/rtlwifi/ 2>/dev/null || true
cp -L /tmp/fw_unpack/lib/firmware/rtl_bt/rtl8723bs*  /mnt/target/lib/firmware/rtl_bt/  2>/dev/null || true
cp -L /tmp/fw_unpack/lib/firmware/rtl_nic/rtl8153*   /mnt/target/lib/firmware/rtl_nic/ 2>/dev/null || true
# Decompress .zst firmware if kernel doesn't use zstd firmware or keep both; Debian 6.12 supports .zst,
# or decompress to plain .bin for universal compatibility:
for f in /mnt/target/lib/firmware/rtlwifi/*.zst /mnt/target/lib/firmware/rtl_bt/*.zst /mnt/target/lib/firmware/rtl_nic/*.zst; do
    [ -f "$f" ] || continue
    chroot /mnt/target unzstd -f --rm "${f#/mnt/target}" 2>/dev/null || true
done
rm -rf /tmp/fw_pkgs /tmp/fw_unpack

echo "=== [5/8] Configuring users, zram-tools, Dropbear SSH, wired DHCP, & Wi-Fi ==="
mkdir -p /mnt/target/usr/local/sbin /mnt/target/usr/local/bin
install -m 0755 "$SEED/expand-rootfs"   /mnt/target/usr/local/sbin/expand-rootfs
install -m 0755 "$SEED/install-to-emmc" /mnt/target/usr/local/sbin/install-to-emmc
install -m 0755 "$SEED/write-grub-cfg"  /mnt/target/usr/local/sbin/write-grub-cfg
install -m 0755 "$SEED/connect-wifi"    /mnt/target/usr/local/bin/connect-wifi
install -m 0755 "$SEED/connect-bt"      /mnt/target/usr/local/bin/connect-bt
install -m 0755 "$SEED/stick-welcome"   /mnt/target/usr/local/bin/stick-welcome
install -m 0755 "$SEED/tint2-sysmon"    /mnt/target/usr/local/bin/tint2-sysmon
python3 "$SEED/make-tint2-icons.py" /mnt/target/usr/local/share/tint2-icons

# Bluetooth configuration for Xbox / BLE HID controllers
mkdir -p /mnt/target/etc/bluetooth /mnt/target/etc/modprobe.d
cat > /mnt/target/etc/bluetooth/main.conf <<'EOF'
[General]
Privacy = device
JustWorksRepairing = always
FastConnectable = true

[LE]
MinConnectionInterval = 7
MaxConnectionInterval = 9
ConnectionLatency = 0
EOF

echo 'options bluetooth disable_ertm=1' > /mnt/target/etc/modprobe.d/xbox-bt.conf

# Cap systemd-journald RAM usage to 4 MiB and limit glibc malloc arenas
mkdir -p /mnt/target/etc/systemd/journald.conf.d /mnt/target/etc/systemd/logind.conf.d
cat > /mnt/target/etc/systemd/journald.conf.d/10-slim.conf <<'EOF'
[Journal]
Storage=volatile
RuntimeMaxUse=4M
EOF

cat > /mnt/target/etc/systemd/logind.conf.d/10-slim.conf <<'EOF'
[Login]
NAutoVTs=2
ReserveVT=2
EOF

echo "MALLOC_ARENA_MAX=2" >> /mnt/target/etc/environment
echo "FONTCONFIG_FILE=/etc/fonts/fonts.conf" >> /mnt/target/etc/environment
echo "FONTCONFIG_PATH=/etc/fonts" >> /mnt/target/etc/environment

cat > /mnt/target/etc/asound.conf <<'EOF'
pcm.dmixer {
    type dmix
    ipc_key 1024
    slave {
        pcm "hw:Audio,0"
        rate 48000
        channels 2
        format S16_LE
    }
}

pcm.softvol {
    type softvol
    slave.pcm "dmixer"
    control {
        name "Master"
        card Audio
    }
    min_dB -51.0
    max_dB 0.0
}

pcm.!default {
    type plug
    slave.pcm "softvol"
}

ctl.!default {
    type hw
    card Audio
}
EOF

# 512 MiB zstd zram swap
cat > /mnt/target/etc/default/zramswap <<'EOF'
ALGO=lz4
SIZE=256
PRIORITY=100
EOF

cat > /mnt/target/etc/sysctl.d/99-computestick-swap.conf <<'EOF'
vm.swappiness=60
vm.page-cluster=0
vm.vfs_cache_pressure=50
kernel.perf_event_paranoid=0
EOF

# Automatic wired Ethernet DHCP via systemd-networkd (0 extra daemons; built into systemd!)
mkdir -p /mnt/target/etc/systemd/network
cat > /mnt/target/etc/systemd/network/20-wired.network <<'EOF'
[Match]
Name=en* eth*

[Network]
DHCP=yes
DNS=1.1.1.1 8.8.8.8
EOF

# Dropbear SSH systemd service (uses dropbear-bin, ~300 KB RSS)
cat > /mnt/target/etc/systemd/system/dropbear.service <<'EOF'
[Unit]
Description=Dropbear SSH Server
After=network.target

[Service]
ExecStartPre=/bin/sh -c 'mkdir -p /etc/dropbear; [ -f /etc/dropbear/dropbear_ed25519_host_key ] || dropbearkey -t ed25519 -f /etc/dropbear/dropbear_ed25519_host_key'
ExecStart=/usr/sbin/dropbear -F -E -p 22
Restart=always

[Install]
WantedBy=multi-user.target
EOF

# Kernel modules for Bay Trail Compute Stick
cat > /mnt/target/etc/modules-load.d/computestick.conf <<'EOF'
i915
r8723bs
hci_uart
snd_hdmi_lpe_audio
axp20x_i2c
axp288_adc
intel_soc_dts_iosf
EOF

# Ensure Bay Trail USB + eMMC + ext4 drivers are inside initramfs-tools
cat >> /mnt/target/etc/initramfs-tools/modules <<'EOF'
ehci-pci
ehci-hcd
xhci-pci
xhci-hcd
intel-xhci-usb-role-switch
usb-storage
uas
sd_mod
mmc_block
sdhci-acpi
sdhci-pci
pinctrl-baytrail
ext4
EOF

chroot /mnt/target /bin/sh -eux <<'CHROOT_EOF'
echo "root:debian" | chpasswd

if ! id stick >/dev/null 2>&1; then
    useradd -m -s /bin/bash stick
fi
echo "stick:debian" | chpasswd
usermod -aG sudo,video,audio,input,netdev,plugdev,disk,tty stick

mkdir -p /etc/sudoers.d
echo "%sudo ALL=(ALL:ALL) NOPASSWD: ALL" > /etc/sudoers.d/stick-nopasswd
chmod 0440 /etc/sudoers.d/stick-nopasswd

# Auto-login stick on tty1 -> startx
mkdir -p /etc/systemd/system/getty@tty1.service.d
cat > /etc/systemd/system/getty@tty1.service.d/autologin.conf <<'EOF'
[Service]
ExecStart=
ExecStart=-/sbin/agetty --autologin stick --noclear %I $TERM
EOF

systemctl enable systemd-networkd dropbear bluetooth zramswap || true
systemctl mask getty@tty3.service getty@tty4.service getty@tty5.service getty@tty6.service || true
cat > /etc/resolv.conf <<'EOF'
nameserver 1.1.1.1
nameserver 8.8.8.8
EOF

update-initramfs -u -k all
CHROOT_EOF

echo "=== [6/8] Configuring Fluxbox + Rofi + Tint2 + Fastfetch + Chromium ==="
mkdir -p /mnt/target/home/stick/.fluxbox/styles /mnt/target/home/stick/.config/tint2 /mnt/target/home/stick/.config/rofi
install -m 0755 "$SEED/xinitrc"      /mnt/target/home/stick/.xinitrc
install -m 0644 "$SEED/tint2rc"      /mnt/target/home/stick/.config/tint2/tint2rc
install -m 0644 "$SEED/rofi.rasi"    /mnt/target/home/stick/.config/rofi/config.rasi
install -m 0644 "$SEED/fluxbox-init" /mnt/target/home/stick/.fluxbox/init
install -m 0644 "$SEED/fluxbox-keys" /mnt/target/home/stick/.fluxbox/keys
install -m 0644 "$SEED/fluxbox-menu" /mnt/target/home/stick/.fluxbox/menu
install -m 0644 "$SEED/fluxbox-style-mx-comfort" /mnt/target/home/stick/.fluxbox/styles/mx-comfort

mkdir -p /mnt/target/home/stick/.config/MangoHud
cat > /mnt/target/home/stick/.config/MangoHud/MangoHud.conf <<'EOF'
fps
frametime=0
frame_timing=1
cpu_stats
cpu_temp
ram
swap
gpu_core_clock
EOF

cat > /mnt/target/home/stick/.bash_profile <<'EOF'
export PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"
if [ -z "${DISPLAY:-}" ] && [ "$(tty 2>/dev/null)" = "/dev/tty1" ] && ! grep -qw nox /proc/cmdline; then
    startx > /tmp/startx.log 2>&1 || echo "[!] Xorg exited; check /tmp/startx.log or run 'startx'."
fi
EOF

# Chromium wrapper (drops seccomp-bpf crash on Bay Trail if needed while keeping 3D Mesa hardware acceleration!)
cat > /mnt/target/usr/local/bin/st <<'EOF'
#!/bin/sh
for arg in "$@"; do
    case "$arg" in
        -f) exec /usr/bin/stterm "$@" ;;
    esac
done
exec /usr/bin/stterm -f "DejaVu Sans Mono:size=12:antialias=true:autohint=true" "$@"
EOF
chmod 0755 /mnt/target/usr/local/bin/st

cat > /mnt/target/home/stick/.Xresources <<'EOF'
Xft.antialias: 1
Xft.hinting: 1
Xft.hintstyle: hintslight
Xft.rgba: rgb
EOF

chroot /mnt/target chown -R stick:stick /home/stick

echo "=== [7/8] Installing Dual-Arch UEFI GRUB2 (X64 + IA32) & vmlinuz-legacy ==="
chroot /mnt/target /bin/sh -eux <<'CHROOT_EOF'
mkdir -p /boot/efi/EFI/BOOT/fonts /boot/efi/EFI/ubuntu /boot/grub/fonts
if [ -f /usr/share/grub/unicode.pf2 ]; then
    cp /usr/share/grub/unicode.pf2 /boot/grub/fonts/unicode.pf2
    cp /usr/share/grub/unicode.pf2 /boot/efi/EFI/BOOT/fonts/unicode.pf2
fi

GRUB_MODS="part_gpt part_msdos fat ext2 normal configfile search search_fs_file search_fs_uuid search_label linux boot efi_gop all_video gfxterm font echo test ls reboot halt"

grub-mkimage -O x86_64-efi -d /usr/lib/grub/x86_64-efi \
    -o /boot/efi/EFI/BOOT/BOOTX64.EFI -p /EFI/BOOT $GRUB_MODS

grub-mkimage -O i386-efi -d /usr/lib/grub/i386-efi \
    -o /boot/efi/EFI/BOOT/BOOTIA32.EFI -p /EFI/BOOT $GRUB_MODS

cp /boot/efi/EFI/BOOT/BOOTX64.EFI /boot/efi/EFI/ubuntu/grubx64.efi
cp /boot/efi/EFI/BOOT/BOOTX64.EFI /boot/efi/EFI/ubuntu/shimx64.efi
CHROOT_EOF

# Create /boot/vmlinuz-legacy (MajorImageVersion=0 -> pre-ExitBootServices RAM preload on AMI Aptio X64)
python3 - <<'PYEOF'
import glob, struct

vmlinuz = sorted(glob.glob("/mnt/target/boot/vmlinuz-*"))[0]
initrd  = sorted(glob.glob("/mnt/target/boot/initrd.img-*"))[0]
print(f"[*] Kernel: {vmlinuz}, Initrd: {initrd}")

buf = bytearray(open(vmlinuz, "rb").read())
pe_off = struct.unpack_from("<I", buf, 0x3C)[0]
assert buf[pe_off:pe_off + 4] == b"PE\x00\x00"
opt_off = pe_off + 24
struct.pack_into("<H", buf, opt_off + 44, 0)
open("/mnt/target/boot/vmlinuz-legacy", "wb").write(buf)
open("/mnt/target/boot/vmlinuz-current", "wb").write(open(vmlinuz, "rb").read())
open("/mnt/target/boot/initrd-current", "wb").write(open(initrd, "rb").read())
PYEOF

/mnt/target/usr/local/sbin/write-grub-cfg "$ROOT_UUID" "$EFI_UUID" \
    /mnt/target/boot/grub/grub.cfg \
    /mnt/target/boot/efi/EFI/BOOT/grub.cfg \
    /mnt/target/boot/efi/EFI/ubuntu/grub.cfg

echo "=== [8/8] Cleaning caches, zeroing free blocks, and unmounting ==="
rm -rf /mnt/target/tmp/* /mnt/target/var/tmp/*
dd if=/dev/zero of=/mnt/target/zero.fill bs=4M 2>/dev/null || true
rm -f /mnt/target/zero.fill

umount /mnt/target/sys
umount /mnt/target/proc
umount /mnt/target/dev/pts || true
umount /mnt/target/dev
df -h /mnt/target /mnt/target/boot/efi
sync
umount /mnt/target/boot/efi
umount /mnt/target
sync
echo "=== DEBIAN_FLUXBOX_BUILD_SUCCESS ==="
poweroff -f
