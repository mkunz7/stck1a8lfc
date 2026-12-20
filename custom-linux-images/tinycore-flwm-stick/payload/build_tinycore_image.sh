#!/bin/sh
# ==============================================================================
# Runs inside the isolated Alpine builder VM (invoked by ../build.sh) to:
#  1) Compile drivers/staging/rtl8723bs/r8723bs.ko.gz against Linux 6.18.35
#     (config-6.18.35-tinycore64) and package computestick-wifi-6.18.35-tinycore64.tcz.
#  2) Trim unused enterprise/server modules from corepure64.gz (rootfs64 + modules64).
#  3) Consolidate Tiny Core QEMU 11.1.2's 99 ELF runtime libraries into a single
#     instant-mount SquashFS extension (computestick-qemu-11.1.2.tcz).
#  4) Assemble the Dual-Arch UEFI (32-bit IA32 + 64-bit X64) Tiny CorePure64 17.1
#     + FLWM + QEMU/KVM persistent GPT disk image.
# ==============================================================================
set -eux

DISK="/dev/vda"
SCRATCH_DISK="/dev/vdb"
SRC_DIR="/mnt/host_work"
KVER="6.18.35-tinycore64"

cat > /etc/apk/repositories <<'EOF'
https://dl-cdn.alpinelinux.org/alpine/latest-stable/main
https://dl-cdn.alpinelinux.org/alpine/latest-stable/community
EOF
apk update
apk add --no-cache \
    build-base linux-headers bc bison flex perl elfutils-dev openssl-dev xz tar gzip cpio kmod \
    squashfs-tools sgdisk dosfstools e2fsprogs e2fsprogs-extra util-linux blkid grub grub-efi

echo "=== [1/6] Compiling out-of-tree staging Realtek RTL8723BS Wi-Fi module ($KVER) ==="
mkfs.ext4 -F -O ^has_journal "$SCRATCH_DISK"
mkdir -p /mnt/kbuild
mount -t ext4 -o noatime "$SCRATCH_DISK" /mnt/kbuild
cd /mnt/kbuild
tar -xJf "$SRC_DIR/linux-6.18.35.tar.xz"

cd /mnt/kbuild/linux-6.18.35
cp "$SRC_DIR/config-6.18.35-tinycore64" .config
sed -i 's/^# CONFIG_STAGING is not set/CONFIG_STAGING=y\nCONFIG_RTL8723BS=m/' .config
yes "" | make olddefconfig
make -j4 modules_prepare
make -j4 M=drivers/staging/rtl8723bs KBUILD_MODPOST_WARN=1 modules

gzip -9 -c drivers/staging/rtl8723bs/r8723bs.ko > /tmp/r8723bs.ko.gz
cd /
umount /mnt/kbuild

echo "=== [2/6] Packaging computestick-wifi-${KVER}.tcz & slimming corepure64.gz ==="
PKG_ROOT="/tmp/cs_wifi_pkg"
mkdir -p "$PKG_ROOT/usr/local/lib/modules/$KVER/kernel/drivers/staging/rtl8723bs"
mkdir -p "$PKG_ROOT/usr/local/lib/firmware/rtlwifi"
mkdir -p "$PKG_ROOT/usr/local/tce.installed"

cp /tmp/r8723bs.ko.gz "$PKG_ROOT/usr/local/lib/modules/$KVER/kernel/drivers/staging/rtl8723bs/"
cp "$SRC_DIR/firmware_rtl/rtl8723bs_nic.bin"    "$PKG_ROOT/usr/local/lib/firmware/rtlwifi/"
cp "$SRC_DIR/firmware_rtl/rtl8723bs_wowlan.bin" "$PKG_ROOT/usr/local/lib/firmware/rtlwifi/"

cat > "$PKG_ROOT/usr/local/tce.installed/computestick-wifi-$KVER" <<'EOF'
#!/bin/sh
depmod -a 2>/dev/null || true
if [ -d /sys/bus/sdio/devices ]; then
    for d in /sys/bus/sdio/devices/*; do
        [ -e "$d" ] || continue
        modprobe r8723bs 2>/dev/null || true
        break
    done
fi
EOF
chmod 0755 "$PKG_ROOT/usr/local/tce.installed/computestick-wifi-$KVER"
mksquashfs "$PKG_ROOT" "/tmp/computestick-wifi-$KVER.tcz" -b 4096 -noappend
rm -rf "$PKG_ROOT"

# Unpack rootfs64.gz + modules64.gz, keep /etc/skel + /opt snapshot, trim enterprise drivers, repack corepure64.gz
RF="/tmp/rf_slim"
mkdir -p "$RF" /tmp/rootfs_inspect
cd "$RF"
gzip -dc "$SRC_DIR/rootfs64.gz"  | cpio -idm 2>/dev/null
cp -a etc/skel opt /tmp/rootfs_inspect/ 2>/dev/null || true
gzip -dc "$SRC_DIR/modules64.gz" | cpio -idmu 2>/dev/null

M="lib/modules/$KVER/kernel"
for d in \
    drivers/net/ethernet drivers/net/fddi drivers/net/hamradio drivers/net/wan drivers/net/arcnet \
    drivers/net/plip drivers/net/slip drivers/net/hyperv drivers/net/xen-netback drivers/net/vmxnet3 \
    drivers/net/thunderbolt drivers/net/ipa drivers/net/fjes \
    drivers/thunderbolt drivers/ufs drivers/hv drivers/xen drivers/ntb drivers/memstick drivers/accel \
    drivers/infiniband drivers/scsi/qla2xxx drivers/scsi/lpfc drivers/scsi/mpt3sas drivers/scsi/megaraid \
    fs/smb fs/f2fs fs/vboxsf; do
    rm -rf "$M/$d"
done
find lib/modules -type d -empty -delete
depmod -b "$RF" "$KVER"
find . | cpio -o -H newc --owner=0:0 2>/dev/null | gzip -9 > /tmp/corepure64.gz
cd /
rm -rf "$RF"

echo "=== [3/6] Partitioning $DISK (64 MiB FAT32 Dual-UEFI ESP + ext4 Persistent Tiny Core) ==="
sgdisk --zap-all "$DISK"
sgdisk -n 1:2048:+64M -t 1:EF00 -c 1:"TC_ESP" "$DISK"
sgdisk -n 2:0:0       -t 2:8300 -c 2:"TC_DATA" "$DISK"
mdev -s
sleep 1

mkfs.vfat -F 32 -n TC_EFI "${DISK}1"
mkfs.ext4 -F -L TC_DATA -O ^metadata_csum_seed "${DISK}2"
P2_UUID="$(blkid -s UUID -o value "${DISK}2" 2>/dev/null || blkid "${DISK}2" | sed -n 's/.*UUID="\([^"]*\)".*/\1/p')"

mkdir -p /mnt/esp /mnt/dat
mount -t vfat "${DISK}1" /mnt/esp
mount -t ext4 -o noatime "${DISK}2" /mnt/dat

echo "=== [4/6] Installing kernel, slimmed corepure64.gz, and Dual-Arch UEFI GRUB2 ==="
mkdir -p /mnt/dat/boot/grub /mnt/esp/EFI/BOOT /mnt/esp/EFI/ubuntu

cp "$SRC_DIR/vmlinuz64"  /mnt/dat/boot/vmlinuz64
cp /tmp/corepure64.gz    /mnt/dat/boot/corepure64.gz
rm -f /tmp/corepure64.gz

mkdir -p /tmp/ia32_grub
tar -xzf "$SRC_DIR/grub-efi-ia32.apk" -C /tmp/ia32_grub 2>/dev/null || true

GRUB_MODS="part_gpt part_msdos fat ext2 normal configfile search search_fs_uuid search_label linux boot efi_gop all_video gfxterm font echo test ls reboot halt"

grub-mkimage -O x86_64-efi -d /usr/lib/grub/x86_64-efi \
    -o /mnt/esp/EFI/BOOT/BOOTX64.EFI -p /EFI/BOOT $GRUB_MODS

grub-mkimage -O i386-efi -d /tmp/ia32_grub/usr/lib/grub/i386-efi \
    -o /mnt/esp/EFI/BOOT/BOOTIA32.EFI -p /EFI/BOOT $GRUB_MODS

cp /mnt/esp/EFI/BOOT/BOOTX64.EFI /mnt/esp/EFI/ubuntu/grubx64.efi
cp /mnt/esp/EFI/BOOT/BOOTX64.EFI /mnt/esp/EFI/ubuntu/shimx64.efi

sh "$SRC_DIR/payload/write-tc-grub-cfg" "$P2_UUID" \
    /mnt/dat/boot/grub/grub.cfg \
    /mnt/esp/EFI/BOOT/grub.cfg \
    /mnt/esp/EFI/ubuntu/grub.cfg

echo "=== [5/6] Consolidating single-mount computestick-qemu-11.1.2.tcz & populating /tce ==="
mkdir -p /mnt/dat/tce/optional /mnt/dat/tce/ondemand
cp -a "$SRC_DIR/tcz_cache"/* /mnt/dat/tce/optional/
cp "/tmp/computestick-wifi-$KVER.tcz" /mnt/dat/tce/optional/
echo "wireless-$KVER.tcz" > "/mnt/dat/tce/optional/computestick-wifi-$KVER.tcz.dep"

# Pack the 99 QEMU runtime libraries onto /dev/vdb scratch disk into 1 instant-mount SquashFS .tcz
mkfs.ext4 -F -O ^has_journal "$SCRATCH_DISK"
mkdir -p /mnt/qscratch
mount -t ext4 -o noatime "$SCRATCH_DISK" /mnt/qscratch
mkdir -p /mnt/qscratch/qroot
for t in "$SRC_DIR"/qemu_bundle_tcz/*.tcz; do
    unsquashfs -f -d /mnt/qscratch/qroot "$t" >/dev/null
done
rm -rf /mnt/qscratch/qroot/usr/local/tce.installed \
       /mnt/qscratch/qroot/usr/local/share/doc \
       /mnt/qscratch/qroot/usr/local/share/man \
       /mnt/qscratch/qroot/usr/local/include
mkdir -p /mnt/qscratch/qroot/usr/local/tce.installed
cat > /mnt/qscratch/qroot/usr/local/tce.installed/computestick-qemu-11.1.2 <<'EOF'
#!/bin/sh
ldconfig 2>/dev/null || true
EOF
chmod 0755 /mnt/qscratch/qroot/usr/local/tce.installed/computestick-qemu-11.1.2
mksquashfs /mnt/qscratch/qroot /mnt/dat/tce/optional/computestick-qemu-11.1.2.tcz -b 4096 -noappend >/dev/null
umount /mnt/qscratch

cp -f "$SRC_DIR/kvm-$KVER.tcz" /mnt/dat/tce/optional/
for df in /mnt/dat/tce/optional/*.dep; do
    [ -f "$df" ] && sed -i "s/KERNEL/$KVER/g" "$df"
done

cat > /mnt/dat/tce/onboot.lst <<EOF
Xfbdev.tcz
flwm.tcz
aterm.tcz
wbar.tcz
graphics-$KVER.tcz
computestick-wifi-$KVER.tcz
alsa-modules-$KVER.tcz
EOF

make_ondemand() {
    name="$1"; shift
    f="/mnt/dat/tce/ondemand/$name"
    printf '#!/bin/sh\n%s\n' "$*" > "$f"
    chmod 0755 "$f"
}

make_ondemand "QEMU_VM_Launcher"      'exec aterm -fg white -bg "#111827" -title "QEMU/KVM VM Launcher" -e sh -c "/usr/local/bin/start-vm; exec /bin/sh -l"'
make_ondemand "Web_Browser_Dillo"     'tce-load -i dillo >/dev/null 2>&1 || true; exec dillo "$@"'
make_ondemand "File_Manager_Fluff"    'tce-load -i fluff >/dev/null 2>&1 || true; exec fluff "$@"'
make_ondemand "WiFi_Setup_RTL8723BS"  'tce-load -i wifi  >/dev/null 2>&1 || true; exec aterm -fg white -bg "#111827" -title "Wi-Fi Setup (RTL8723BS)" -e sudo /usr/local/bin/wifi.sh'
make_ondemand "Audio_Mixer_ALSA"      'tce-load -i alsa  >/dev/null 2>&1 || true; exec aterm -fg white -bg "#111827" -title "ALSA Audio Mixer" -e alsamixer'
make_ondemand "Expand_USB_Disk_100pct" 'exec aterm -fg white -bg "#111827" -title "Expand USB Disk" -e sh -c "sudo /usr/local/sbin/expand-rootfs; printf \"\nPress Enter to close...\"; read _"'
make_ondemand "Install_to_8GB_eMMC"   'exec aterm -fg white -bg "#111827" -title "Install Tiny Core to 8GB eMMC" -e sh -c "sudo /usr/local/sbin/install-to-emmc; printf \"\nPress Enter to close...\"; read _"'

mkdir -p /mnt/dat/opt/stick-bin
cp -a /tmp/rootfs_inspect/opt/. /mnt/dat/opt/ 2>/dev/null || true
install -m 0755 "$SRC_DIR/payload/install-to-emmc"   /mnt/dat/opt/stick-bin/install-to-emmc
install -m 0755 "$SRC_DIR/payload/expand-rootfs"     /mnt/dat/opt/stick-bin/expand-rootfs
install -m 0755 "$SRC_DIR/payload/write-tc-grub-cfg" /mnt/dat/opt/stick-bin/write-tc-grub-cfg
install -m 0755 "$SRC_DIR/payload/tc-welcome"        /mnt/dat/opt/stick-bin/tc-welcome
install -m 0755 "$SRC_DIR/payload/start-vm"          /mnt/dat/opt/stick-bin/start-vm
install -m 0755 "$SRC_DIR/payload/qemu-lazy-wrap"    /mnt/dat/opt/stick-bin/qemu-lazy-wrap

cat > /mnt/dat/opt/stick-bin/connect-wifi <<'EOF'
#!/bin/sh
TCUSER="$(cat /etc/sysconfig/tcuser 2>/dev/null || echo tc)"
if [ ! -f /usr/local/tce.installed/wifi ]; then
    if [ "$(id -u)" -eq 0 ]; then
        su - "$TCUSER" -c "tce-load -i wifi </dev/null" </dev/null
    else
        tce-load -i wifi </dev/null
    fi
fi
exec sudo /usr/local/bin/wifi.sh "$@"
EOF
chmod 0755 /mnt/dat/opt/stick-bin/connect-wifi

cat > /mnt/dat/opt/bootsync.sh <<'EOF'
#!/bin/sh
/usr/bin/sethostname computestick
mkdir -p /usr/local/sbin /usr/local/bin
ln -sf /opt/stick-bin/install-to-emmc   /usr/local/sbin/install-to-emmc
ln -sf /opt/stick-bin/expand-rootfs     /usr/local/sbin/expand-rootfs
ln -sf /opt/stick-bin/write-tc-grub-cfg /usr/local/sbin/write-tc-grub-cfg
ln -sf /opt/stick-bin/tc-welcome        /usr/local/bin/tc-welcome
ln -sf /opt/stick-bin/connect-wifi      /usr/local/bin/connect-wifi
ln -sf /opt/stick-bin/start-vm          /usr/local/bin/start-vm
if [ ! -f /usr/local/tce.installed/qemu ] && [ ! -f /usr/local/tce.installed/computestick-qemu-11.1.2 ]; then
    for b in qemu-system-x86_64 qemu-system-i386 qemu-img; do
        [ -e "/usr/local/bin/$b" ] || ln -sf /opt/stick-bin/qemu-lazy-wrap "/usr/local/bin/$b"
    done
fi
/opt/bootlocal.sh &
EOF
chmod 0755 /mnt/dat/opt/bootsync.sh

cat > /mnt/dat/opt/bootlocal.sh <<'EOF'
#!/bin/sh
modprobe snd-hdmi-lpe-audio 2>/dev/null || true
EOF
chmod 0755 /mnt/dat/opt/bootlocal.sh

mkdir -p /mnt/dat/home/tc/.X.d /mnt/dat/home/tc/.local/bin
cp -a /tmp/rootfs_inspect/etc/skel/. /mnt/dat/home/tc/ 2>/dev/null || true

cat > /mnt/dat/home/tc/.Xdefaults <<'EOF'
Aterm*background: #141923
Aterm*foreground: #e5e7eb
Aterm*cursorColor: #60a5fa
Aterm*scrollBar: false
Aterm*saveLines: 3000
Aterm*geometry: 86x24
Aterm*font: fixed
*FLWM*titlebarColor: #3b5998
EOF

cat > /mnt/dat/home/tc/.xsession <<'EOF'
Xfbdev -mouse /dev/input/mice,5 -nolisten tcp -I >/dev/null 2>&1 &
export XPID=$!
waitforX || ! echo failed in waitforX || exit
"$DESKTOP" 2>/tmp/wm_errors &
export WM_PID=$!
[ -x "$HOME/.setbackground" ] && "$HOME/.setbackground"
[ -x "$HOME/.mouse_config" ] && "$HOME/.mouse_config" &
[ $(which "$ICONS".sh) ] && ${ICONS}.sh &
[ -d "/usr/local/etc/X.d" ] && find "/usr/local/etc/X.d" -type f -o -type l | sort | while read F; do . "$F"; done
[ -d "$HOME/.X.d" ] && find "$HOME/.X.d" -type f | sort | while read F; do . "$F"; done
wait $XPID
EOF
chmod 0755 /mnt/dat/home/tc/.xsession

cat > /mnt/dat/home/tc/.setbackground <<'EOF'
#!/bin/sh
xsetroot -solid "#1e293b" 2>/dev/null || hsetroot -solid "#1e293b" 2>/dev/null || true
EOF
chmod 0755 /mnt/dat/home/tc/.setbackground

cat > /mnt/dat/home/tc/.X.d/00-welcome <<'EOF'
aterm -title "Tiny CorePure64 17.1 + FLWM - Compute Stick" -geometry 86x23+42+42 -e /usr/local/bin/tc-welcome &
EOF

chown -R 1001:50 /mnt/dat/home/tc /mnt/dat/tce
chown -R 0:50 /mnt/dat/opt
chmod -R g+w /mnt/dat/opt /mnt/dat/tce

echo "=== [6/6] Zeroing free blocks and unmounting cleanly ==="
dd if=/dev/zero of=/mnt/dat/zero.fill bs=4M 2>/dev/null || true
rm -f /mnt/dat/zero.fill
df -h /mnt/dat /mnt/esp
sync
umount /mnt/esp
umount /mnt/dat
sync
echo "=== TINYCORE_FLWM_BUILD_SUCCESS ==="
poweroff -f
