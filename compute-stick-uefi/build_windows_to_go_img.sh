#!/usr/bin/env bash
# ==============================================================================
# build_windows_to_go_img.sh
#
# Builds a bootable 64-bit Windows 10 (Tiny10 x64) or Windows 11 Windows-To-Go
# raw USB disk image (.raw) for the 1 GB Intel Compute Stick (STCK1A8LFC) on
# macOS (Apple Silicon / Intel) or Linux (x86_64) — with ZERO Windows PC and
# ZERO host root privileges required!
#
# Pipeline:
#   1. Builds custom UEFI bootloaders (BayTrailWin64Shim, EfiThunk32to64, Quibble)
#   2. Stage 1 (Fast Alpine Linux QEMU VM):
#        - Creates an MBR (0x0C FAT32 Active ESP + 0x07 NTFS) disk image
#        - Applies install.wim / install.esd with LZX compression (--compact=lzx)
#        - Pre-stages offline 64-bit Bay Trail WHQL drivers into C:\drivers_x64
#   3. Stage 2 (Headless WinPE x86_64 + OVMF UEFI VM):
#        - Runs genuine Microsoft bcdboot.exe + bcdedit.exe onto the MBR ESP
#        - Configures offline SYSTEM registry hive:
#            * PortableOperatingSystem = 1 (Windows-To-Go mode)
#            * BootDriverFlags = 0x1c + Start=0 on USB 2.0/3.0 & SD storage drivers
#            * HibernateEnabled = 0 + 1024-2048 MB pagefile.sys (vital for 1 GB RAM!)
#        - Installs dual-mode UEFI bootloaders so F10 boots in BOTH:
#            * 'Ubuntu 14.04 64-bit' BIOS mode (\EFI\BOOT\BOOTX64.EFI)
#            * 'Windows 8.1/10 32-bit' BIOS mode (\EFI\BOOT\BOOTIA32.EFI)
#
# Usage:
#   ./build_windows_to_go_img.sh --iso "/path/to/tiny10_23h1_x64.iso" \
#       [--out build/wtg/tiny10_wtg.raw] [--size-gb 12] [--index 1] \
#       [--bootloader dual|quibble|shim]
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export PATH="/opt/homebrew/bin:/opt/homebrew/opt/llvm/bin:/usr/local/bin:$PATH"

ISO_PATH=""
OUT_RAW="$SCRIPT_DIR/build/wtg/tiny10_wtg.raw"
SIZE_GB=12
WIM_INDEX=1
BOOTLOADER_MODE="dual"   # dual = BayTrailWin64Shim + EfiThunk32to64 | quibble = Dual-Mode Standalone Quibble | shim = BayTrailWin64Shim only
ALPINE_MIRROR="${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine/v3.21}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --iso)        ISO_PATH="${2:?--iso requires path}"; shift 2 ;;
        --out)        OUT_RAW="${2:?--out requires path}"; shift 2 ;;
        --size-gb)    SIZE_GB="${2:?--size-gb requires integer GiB}"; shift 2 ;;
        --index)      WIM_INDEX="${2:?--index requires WIM image index}"; shift 2 ;;
        --bootloader) BOOTLOADER_MODE="${2:?--bootloader requires dual|quibble|shim}"; shift 2 ;;
        -h|--help)
            sed -n '2,32p' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        *)
            if [[ -z "$ISO_PATH" && -f "$1" ]]; then
                ISO_PATH="$1"; shift
            else
                echo "Unknown argument: $1 (try --help)" >&2
                exit 1
            fi
            ;;
    esac
done

if [[ -z "$ISO_PATH" || ! -f "$ISO_PATH" ]]; then
    echo "Usage: $0 --iso /path/to/Windows10_or_Tiny10_x64.iso [--out build/wtg/tiny10_wtg.raw] [--size-gb 12] [--index 1] [--bootloader dual|quibble|shim]" >&2
    exit 1
fi

case "$BOOTLOADER_MODE" in
    dual|quibble|shim) ;;
    *) echo "ERROR: --bootloader must be 'dual', 'quibble', or 'shim'." >&2; exit 1 ;;
esac

need_cmd() {
    if ! command -v "$1" >/dev/null 2>&1; then
        echo "ERROR: Missing required tool '$1'." >&2
        echo "  macOS (Homebrew): brew install qemu wimlib sevenzip cdrtools mtools dosfstools python3 llvm mingw-w64" >&2
        echo "  Debian/Ubuntu   : sudo apt install qemu-system-x86 ovmf wimtools p7zip-full genisoimage mtools dosfstools python3 clang lld mingw-w64-common" >&2
        exit 1
    fi
}

need_cmd qemu-system-x86_64
need_cmd wimlib-imagex
need_cmd python3
need_cmd curl

EXTRACTOR=""
for c in 7z 7zz bsdtar; do
    if command -v "$c" >/dev/null 2>&1; then EXTRACTOR="$c"; break; fi
done
if [[ -z "$EXTRACTOR" ]]; then
    echo "ERROR: Need 7z, 7zz, or bsdtar to extract files from ISO." >&2
    exit 1
fi

# Locate OVMF x86_64 UEFI firmware for headless WinPE Stage 2
OVMF_CODE=""
OVMF_VARS=""
for code_cand in \
    /opt/homebrew/share/qemu/edk2-x86_64-code.fd \
    /usr/local/share/qemu/edk2-x86_64-code.fd \
    /usr/share/OVMF/OVMF_CODE_4M.fd \
    /usr/share/OVMF/OVMF_CODE.fd \
    /usr/share/edk2/ovmf/OVMF_CODE.fd; do
    if [[ -f "$code_cand" ]]; then OVMF_CODE="$code_cand"; break; fi
done
for vars_cand in \
    /opt/homebrew/share/qemu/edk2-i386-vars.fd \
    /usr/local/share/qemu/edk2-i386-vars.fd \
    /usr/share/OVMF/OVMF_VARS_4M.fd \
    /usr/share/OVMF/OVMF_VARS.fd \
    /usr/share/edk2/ovmf/OVMF_VARS.fd; do
    if [[ -f "$vars_cand" ]]; then OVMF_VARS="$vars_cand"; break; fi
done
if [[ -z "$OVMF_CODE" || -z "$OVMF_VARS" ]]; then
    echo "ERROR: Could not find OVMF x86_64 UEFI firmware (edk2-x86_64-code.fd / OVMF_CODE.fd)." >&2
    exit 1
fi

ISO_ABS="$(cd "$(dirname "$ISO_PATH")" && pwd)/$(basename "$ISO_PATH")"
mkdir -p "$(dirname "$OUT_RAW")"
OUT_RAW_ABS="$(cd "$(dirname "$OUT_RAW")" && pwd)/$(basename "$OUT_RAW")"
WORK_DIR="$(dirname "$OUT_RAW_ABS")/.wtg_work"
mkdir -p "$WORK_DIR"

echo "=== [1/4] Building Custom UEFI Bootloaders ($BOOTLOADER_MODE) ==="
if [[ "$BOOTLOADER_MODE" == "quibble" ]]; then
    bash "$SCRIPT_DIR/build_all.sh"
else
    make -C "$SCRIPT_DIR" all
    if [[ "$BOOTLOADER_MODE" == "dual" ]]; then
        make -C "$SCRIPT_DIR/thunk32to64" all
    fi
fi

# Pick fastest native QEMU architecture for Stage 1 Linux WIM extraction VM
HOST_OS="$(uname -s)"
HOST_ARCH="$(uname -m)"
if [[ "$HOST_OS" == "Darwin" && "$HOST_ARCH" == "arm64" ]] && command -v qemu-system-aarch64 >/dev/null 2>&1; then
    S1_ARCH="aarch64"
    S1_QEMU=(qemu-system-aarch64 -M virt -accel hvf -cpu host)
    S1_CONSOLE="ttyAMA0"
elif [[ "$HOST_OS" == "Linux" && "$HOST_ARCH" == "x86_64" && -w /dev/kvm ]]; then
    S1_ARCH="x86_64"
    S1_QEMU=(qemu-system-x86_64 -M q35 -enable-kvm -cpu host)
    S1_CONSOLE="ttyS0"
elif [[ "$HOST_OS" == "Darwin" && "$HOST_ARCH" == "x86_64" ]]; then
    S1_ARCH="x86_64"
    S1_QEMU=(qemu-system-x86_64 -M q35 -accel hvf -cpu host)
    S1_CONSOLE="ttyS0"
else
    S1_ARCH="x86_64"
    S1_QEMU=(qemu-system-x86_64 -M q35 -accel tcg,thread=multi -cpu max)
    S1_CONSOLE="ttyS0"
fi

echo ""
echo "=== [2/4] Stage 1: Partitioning ${SIZE_GB} GiB MBR Image & Extracting Windows WIM/ESD (--compact=lzx) ==="
ALPINE_ISO="$WORK_DIR/alpine-virt-${S1_ARCH}.iso"
if [[ ! -f "$ALPINE_ISO" ]]; then
    python3 - "$ALPINE_MIRROR" "$S1_ARCH" "$ALPINE_ISO" << 'PY'
import re, sys, urllib.request
mirror, arch, dst = sys.argv[1], sys.argv[2], sys.argv[3]
yaml_url = f"{mirror}/releases/{arch}/latest-releases.yaml"
txt = urllib.request.urlopen(yaml_url, timeout=30).read().decode()
m = re.search(rf"file:\s*(alpine-virt-[0-9.]+-{arch}\.iso)", txt)
assert m, f"Could not find alpine-virt ISO in {yaml_url}"
iso_url = f"{mirror}/releases/{arch}/{m.group(1)}"
print(f"[*] Downloading {iso_url} ...")
urllib.request.urlretrieve(iso_url, dst)
PY
fi

if [[ "$EXTRACTOR" == "bsdtar" ]]; then
    bsdtar -xf "$ALPINE_ISO" -C "$WORK_DIR" --strip-components=1 boot/vmlinuz-virt boot/initramfs-virt
else
    "$EXTRACTOR" e -y "-o$WORK_DIR" "$ALPINE_ISO" boot/vmlinuz-virt boot/initramfs-virt >/dev/null
fi

rm -f "$OUT_RAW_ABS"
python3 -c 'import sys; f=open(sys.argv[1],"wb"); f.truncate(int(sys.argv[2])*1024*1024*1024)' "$OUT_RAW_ABS" "$SIZE_GB"

# Pack offline drivers_x64 into a tar archive if present so Stage 1 copies C:\drivers_x64 cleanly
DRV_TAR="$WORK_DIR/drivers_x64.tar"
rm -f "$DRV_TAR"
if [[ -d "$SCRIPT_DIR/drivers_x64/01_Platform_SoC_Bus_PMIC" ]]; then
    echo "[*] Packing offline 64-bit WHQL drivers_x64 bundle for C:\\drivers_x64 pre-staging..."
    COPYFILE_DISABLE=1 tar -cf "$DRV_TAR" -C "$SCRIPT_DIR" drivers_x64
else
    tar -cf "$DRV_TAR" -T /dev/null
fi

python3 - "$WORK_DIR" "$ISO_ABS" "$OUT_RAW_ABS" "$DRV_TAR" "$WIM_INDEX" "$ALPINE_MIRROR" "$S1_CONSOLE" "${S1_QEMU[@]}" << 'PY'
import os, subprocess, sys, time

work, iso_path, raw_img, drv_tar, wim_idx, mirror, console = sys.argv[1:8]
qemu_cmd = sys.argv[8:]

guest_cmds = f"""set -ex
ip link set eth0 up
udhcpc -i eth0
cat > /etc/apk/repositories << 'REPOS'
{mirror}/main
{mirror}/community
REPOS
apk update
apk add --no-cache sfdisk dosfstools ntfs-3g ntfs-3g-progs wimlib util-linux tar

mkdir -p /mnt/winiso
mount -o ro /dev/vdb /mnt/winiso

WIM_FILE=""
for cand in /mnt/winiso/sources/install.wim /mnt/winiso/sources/install.esd /mnt/winiso/SOURCES/INSTALL.WIM /mnt/winiso/SOURCES/INSTALL.ESD; do
    if [ -f "$cand" ]; then WIM_FILE="$cand"; break; fi
done
if [ -z "$WIM_FILE" ]; then
    echo "ERROR: No sources/install.wim or install.esd found in ISO!"
    poweroff -f
fi
wimlib-imagex info "$WIM_FILE"

# Use MBR (dos) partition table so STCK1A8LFC F10 UEFI boot menu recognizes USB flash drives & SSDs!
#   Partition 1: 260 MiB Active FAT32 LBA (0x0C) -> UEFI System Partition
#   Partition 2: Remainder NTFS (0x07)           -> Windows 10/11 C: volume
sfdisk /dev/vdc << 'PART'
label: dos
start=2048, size=532480, type=c, bootable
type=7
PART
mdev -s || partprobe /dev/vdc || true
sleep 1

mkfs.vfat -F 32 -n TINY10EFI /dev/vdc1
mkntfs -Q -L WindowsWTG /dev/vdc2

wimlib-imagex apply "$WIM_FILE" {wim_idx} /dev/vdc2 --compact=lzx

mkdir -p /mnt/ntfs
ntfs-3g /dev/vdc2 /mnt/ntfs
tar -xf /dev/vdd -C /mnt/ntfs 2>/dev/null || true
df -h /mnt/ntfs
umount /mnt/ntfs
umount /mnt/winiso
sync
echo "=== STAGE1_WTG_SUCCESS ==="
poweroff -f
"""

full_cmd = qemu_cmd + [
    "-smp", "4", "-m", "2048M", "-nographic", "-no-reboot",
    "-kernel", os.path.join(work, "vmlinuz-virt"),
    "-initrd", os.path.join(work, "initramfs-virt"),
    "-append", f"console={console} quiet",
    "-netdev", "user,id=n0", "-device", "virtio-net-pci,netdev=n0",
    "-drive", f"file={ALPINE_ISO if 'ALPINE_ISO' in globals() else os.path.join(work, os.listdir(work)[0])},if=none,id=unused0"
]
# Clean drive bindings: vda=alpine iso, vdb=windows iso, vdc=target raw, vdd=drivers tar
alpine_isos = [f for f in os.listdir(work) if f.startswith("alpine-virt-") and f.endswith(".iso")]
full_cmd = qemu_cmd + [
    "-smp", "4", "-m", "2048M", "-nographic", "-no-reboot",
    "-kernel", os.path.join(work, "vmlinuz-virt"),
    "-initrd", os.path.join(work, "initramfs-virt"),
    "-append", f"console={console}",
    "-netdev", "user,id=n0", "-device", "virtio-net-pci,netdev=n0",
    "-drive", f"file={os.path.join(work, alpine_isos[0])},format=raw,readonly=on,if=virtio",
    "-drive", f"file={iso_path},format=raw,readonly=on,if=virtio",
    "-drive", f"file={raw_img},format=raw,if=virtio,discard=unmap",
    "-drive", f"file={drv_tar},format=raw,readonly=on,if=virtio",
]

proc = subprocess.Popen(full_cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
sent_login = False
sent_script = False
ok = False
assert proc.stdout is not None and proc.stdin is not None
for line in proc.stdout:
    sys.stdout.write(line)
    if not sent_login and "login:" in line:
        proc.stdin.write("root\n")
        proc.stdin.flush()
        sent_login = True
        time.sleep(0.5)
        proc.stdin.write(guest_cmds + "\n")
        proc.stdin.flush()
        sent_script = True
    if "=== STAGE1_WTG_SUCCESS ===" in line:
        ok = True
proc.wait()
if not ok:
    raise SystemExit("ERROR: Stage 1 Linux WIM extraction VM did not complete cleanly.")
PY
rm -f "$DRV_TAR"

echo ""
echo "=== [3/4] Stage 2: Configuring UEFI BCD, USB Boot Flags, & Pagefile via Headless WinPE ==="
WINPE_DIR="$WORK_DIR/winpe_staging"
rm -rf "$WINPE_DIR" "$WORK_DIR/winpe_boot.raw" "$WORK_DIR/winpe_boot.dmg"
mkdir -p "$WINPE_DIR"

if [[ "$EXTRACTOR" == "bsdtar" ]]; then
    bsdtar -xf "$ISO_ABS" -C "$WINPE_DIR" boot efi sources/boot.wim 2>/dev/null || \
    bsdtar -xf "$ISO_ABS" -C "$WINPE_DIR" BOOT EFI SOURCES/BOOT.WIM
else
    "$EXTRACTOR" x -y "-o$WINPE_DIR" "$ISO_ABS" boot efi/boot efi/microsoft/boot sources/boot.wim >/dev/null
fi

BOOT_WIM="$(find "$WINPE_DIR" -iname 'boot.wim' | head -n 1)"
BOOT_IDX="$(wimlib-imagex info "$BOOT_WIM" | awk '/^Boot Index:/{print $3}')"
[[ -n "$BOOT_IDX" ]] || BOOT_IDX=2

cat > "$WORK_DIR/winpeshl.ini" << 'EOF'
[LaunchApps]
%SYSTEMROOT%\System32\cmd.exe, "/c %SYSTEMROOT%\System32\wtg_setup.cmd"
EOF

cat > "$WORK_DIR/assign.txt" << 'EOF'
select disk 0
select partition 1
assign letter=S
select partition 2
assign letter=W
exit
EOF

cat > "$WORK_DIR/wtg_setup.cmd" << 'EOF'
@echo off
wpeinit
diskpart /s X:\Windows\System32\assign.txt > X:\dp.log 2>&1
copy /Y X:\dp.log S:\wtg_setup.log

bcdboot W:\Windows /s S: /f UEFI >> S:\wtg_setup.log 2>&1
bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} bootmenupolicy Legacy >> S:\wtg_setup.log 2>&1

reg load HKLM\OFFSYS W:\Windows\System32\config\SYSTEM >> S:\wtg_setup.log 2>&1
reg add "HKLM\OFFSYS\ControlSet001\Control" /v BootDriverFlags /t REG_DWORD /d 0x1c /f >> S:\wtg_setup.log 2>&1
reg add "HKLM\OFFSYS\ControlSet001\Control" /v PortableOperatingSystem /t REG_DWORD /d 1 /f >> S:\wtg_setup.log 2>&1
reg add "HKLM\OFFSYS\ControlSet001\Control\Power" /v HibernateEnabled /t REG_DWORD /d 0 /f >> S:\wtg_setup.log 2>&1
reg add "HKLM\OFFSYS\ControlSet001\Control\Power" /v HibernateEnabledDefault /t REG_DWORD /d 0 /f >> S:\wtg_setup.log 2>&1
reg add "HKLM\OFFSYS\ControlSet001\Control\Session Manager\Memory Management" /v PagingFiles /t REG_MULTI_SZ /d "c:\pagefile.sys 1024 2048" /f >> S:\wtg_setup.log 2>&1
for %%S in (USBXHCI UCX01000 USBHUB3 usbehci usbhub USBSTOR uaspstor sdbus sdstor) do (
    reg add "HKLM\OFFSYS\ControlSet001\Services\%%S" /v Start /t REG_DWORD /d 0 /f >> S:\wtg_setup.log 2>&1
)
reg unload HKLM\OFFSYS >> S:\wtg_setup.log 2>&1

mkdir S:\EFI\BOOT 2>nul
if exist S:\EFI\Microsoft\Boot\bootmgfw.efi copy /Y S:\EFI\Microsoft\Boot\bootmgfw.efi S:\EFI\Microsoft\Boot\bootmgfw_x64.efi >> S:\wtg_setup.log 2>&1
if exist X:\CustomBOOTX64.EFI copy /Y X:\CustomBOOTX64.EFI S:\EFI\BOOT\BOOTX64.EFI >> S:\wtg_setup.log 2>&1
if exist X:\CustomBOOTIA32.EFI copy /Y X:\CustomBOOTIA32.EFI S:\EFI\BOOT\BOOTIA32.EFI >> S:\wtg_setup.log 2>&1
if exist X:\quibble_ntfs_x64.efi (
    mkdir S:\EFI\BOOT\drivers_x64 2>nul
    mkdir S:\EFI\BOOT\drivers_ia32 2>nul
    copy /Y X:\quibble_ntfs_x64.efi S:\EFI\BOOT\drivers_x64\ntfs.efi >> S:\wtg_setup.log 2>&1
    copy /Y X:\quibble_ntfs_ia32.efi S:\EFI\BOOT\drivers_ia32\ntfs.efi >> S:\wtg_setup.log 2>&1
    copy /Y X:\freeldr.ini S:\EFI\BOOT\freeldr.ini >> S:\wtg_setup.log 2>&1
    copy /Y X:\CustomBOOTIA32.EFI S:\EFI\Microsoft\Boot\bootmgfw.efi >> S:\wtg_setup.log 2>&1
    mkdir S:\EFI\Microsoft\Boot\drivers_ia32 2>nul
    copy /Y X:\quibble_ntfs_ia32.efi S:\EFI\Microsoft\Boot\drivers_ia32\ntfs.efi >> S:\wtg_setup.log 2>&1
    copy /Y X:\freeldr.ini S:\EFI\Microsoft\Boot\freeldr.ini >> S:\wtg_setup.log 2>&1
)
echo === WTG_SETUP_COMPLETE === >> S:\wtg_setup.log
wpeutil shutdown
EOF

WIM_CMDS="add $WORK_DIR/winpeshl.ini /Windows/System32/winpeshl.ini
add $WORK_DIR/wtg_setup.cmd /Windows/System32/wtg_setup.cmd
add $WORK_DIR/assign.txt /Windows/System32/assign.txt"

if [[ "$BOOTLOADER_MODE" == "quibble" ]]; then
    WIM_CMDS="$WIM_CMDS
add $SCRIPT_DIR/quibble_standalone_installer/payload/BOOTX64.EFI /CustomBOOTX64.EFI
add $SCRIPT_DIR/quibble_standalone_installer/payload/BOOTIA32.EFI /CustomBOOTIA32.EFI
add $SCRIPT_DIR/quibble_standalone_installer/payload/drivers_x64/ntfs.efi /quibble_ntfs_x64.efi
add $SCRIPT_DIR/quibble_standalone_installer/payload/drivers_ia32/ntfs.efi /quibble_ntfs_ia32.efi
add $SCRIPT_DIR/quibble_standalone_installer/payload/freeldr.ini /freeldr.ini"
elif [[ "$BOOTLOADER_MODE" == "dual" ]]; then
    WIM_CMDS="$WIM_CMDS
add $SCRIPT_DIR/EFI/BOOT/BOOTX64.EFI /CustomBOOTX64.EFI
add $SCRIPT_DIR/thunk32to64/build/BOOTIA32.EFI /CustomBOOTIA32.EFI"
else
    WIM_CMDS="$WIM_CMDS
add $SCRIPT_DIR/EFI/BOOT/BOOTX64.EFI /CustomBOOTX64.EFI"
fi

wimlib-imagex update "$BOOT_WIM" "$BOOT_IDX" <<< "$WIM_CMDS" >/dev/null

# Build a bootable FAT32 raw disk for WinPE Stage 2 (hdiutil on macOS, mtools/mkfs.vfat on Linux)
WINPE_RAW="$WORK_DIR/winpe_boot.raw"
if [[ "$HOST_OS" == "Darwin" ]]; then
    hdiutil create -ov -size 800m -fs "MS-DOS FAT32" -volname WINPE -layout MBRSPUD -format UDRW -srcfolder "$WINPE_DIR" "$WORK_DIR/winpe_boot.dmg" >/dev/null
    mv "$WORK_DIR/winpe_boot.dmg" "$WINPE_RAW"
else
    need_cmd mcopy
    need_cmd mmd
    python3 -c 'import sys; f=open(sys.argv[1],"wb"); f.truncate(800*1024*1024)' "$WINPE_RAW"
    mkfs.vfat -F 32 -n WINPE "$WINPE_RAW" >/dev/null
    mcopy -s -i "$WINPE_RAW" "$WINPE_DIR"/* ::/
fi
rm -rf "$WINPE_DIR"

cp "$OVMF_VARS" "$WORK_DIR/ovmf_vars_wtg.fd"
S2_ACCEL=(-accel tcg,thread=multi -cpu qemu64)
if [[ "$HOST_OS" == "Linux" && "$HOST_ARCH" == "x86_64" && -w /dev/kvm ]]; then
    S2_ACCEL=(-enable-kvm -cpu host)
elif [[ "$HOST_OS" == "Darwin" && "$HOST_ARCH" == "x86_64" ]]; then
    S2_ACCEL=(-accel hvf -cpu host)
fi

echo "[*] Booting headless WinPE x86_64 to run bcdboot, offline registry edits, & ESP bootloader install..."
qemu-system-x86_64 \
    -machine q35 \
    "${S2_ACCEL[@]}" \
    -smp 4 \
    -m 2048M \
    -display none \
    -no-reboot \
    -drive "if=pflash,format=raw,readonly=on,file=$OVMF_CODE" \
    -drive "if=pflash,format=raw,file=$WORK_DIR/ovmf_vars_wtg.fd" \
    -drive "id=d0,if=none,format=raw,discard=unmap,file=$OUT_RAW_ABS" \
    -device ide-hd,drive=d0,bus=ide.0 \
    -drive "id=d1,if=none,format=raw,snapshot=on,file=$WINPE_RAW" \
    -device ide-hd,drive=d1,bus=ide.1

rm -f "$WINPE_RAW" "$WORK_DIR/ovmf_vars_wtg.fd"

echo ""
echo "=== [4/4] Windows-To-Go Raw Image Ready! ==="
ls -lh "$OUT_RAW_ABS"
du -sh "$OUT_RAW_ABS"
echo ""
echo "Bootloader configuration installed: $BOOTLOADER_MODE"
echo "  - Ubuntu 14.04 64-bit BIOS mode : \\EFI\\BOOT\\BOOTX64.EFI"
if [[ "$BOOTLOADER_MODE" != "shim" ]]; then
    echo "  - Windows 8.1/10 32-bit mode    : \\EFI\\BOOT\\BOOTIA32.EFI"
fi
echo "  - Offline Bay Trail x64 drivers : C:\\drivers_x64\\install_drivers.cmd"
echo ""
echo "To flash safely onto a USB drive / USB SSD on macOS:"
echo "  sudo bash \"$SCRIPT_DIR/flash_tiny10_usb.sh\" /dev/diskN \"$OUT_RAW_ABS\""
