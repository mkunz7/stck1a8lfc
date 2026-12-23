#!/usr/bin/env bash
# ==============================================================================
# build_all.sh — Build All Binaries for compute-stick-linux-kvm-xp-3d (XpLinux-3D)
#
# Builds:
#   1. build/BOOTX64.EFI         (8 KB PE32+ 3-Option UEFI Boot Selector + eMMC Trigger)
#   2. build/BOOTIA32.EFI        (32-bit IA32 UEFI GRUB Mixed-Mode Loader for Win32 BIOS)
#   3. build/XPLINUX3D.EFI       (Unified EFI-Stub Linux Kernel + zstd-19 Stage-1 initrd)
#   4. build/xplinux3d.sqfs      (XZ+BCJ Stage-2 SquashFS: Mesa Crocus, SDL2 KMSDRM,
#                                 patched QEMU 9.2.2 + qemu-3dfx, OpenGLide, eMMC setup)
#   5. build/xp_3dfx_drivers.iso (Guest WinXP 32-bit OpenGL + Glide + WineD3D DX8/9 ISO)
#   6. build/xp3d_hotkeyd & build/xp_fb_viewer
#
# Usage:
#   ./build_all.sh                         # Auto-detects Linux root, Docker, SSH, or local QEMU VM
#   ./build_all.sh --qemu-vm               # Zero-root isolated QEMU Alpine builder VM (macOS & Linux!)
#   ./build_all.sh --docker                # Build inside Docker/OrbStack (linux/amd64)
#   ./build_all.sh --remote root@HOST      # Build on a remote x86_64 Linux box over SSH
#   ./build_all.sh --local                 # Build natively on x86_64 Linux (requires root for chroot)
#   ./build_all.sh --drivers-only          # Rebuild drivers_xp/ + build/xp_3dfx_drivers.iso from source
#   ./build_all.sh --efi-only              # Only rebuild build/BOOTX64.EFI
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export PATH="/opt/homebrew/bin:/opt/homebrew/opt/llvm/bin:/usr/local/bin:$PATH"

cd "$SCRIPT_DIR"

MODE="auto"
REMOTE_HOST="${LINUX_BUILD_HOST:-}"
REBUILD_3DFX="${REBUILD_3DFX:-0}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --efi-only)     MODE="efi-only"; shift ;;
        --drivers-only) MODE="drivers-only"; shift ;;
        --docker)       MODE="docker"; shift ;;
        --local)        MODE="local"; shift ;;
        --qemu-vm)      MODE="qemu-vm"; shift ;;
        --rebuild-3dfx) REBUILD_3DFX="1"; shift ;;
        --remote)       MODE="remote"; REMOTE_HOST="${2:?--remote requires user@host}"; shift 2 ;;
        -h|--help)
            sed -n '2,23p' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        *)
            echo "Unknown option: $1 (try --help)" >&2
            exit 1
            ;;
    esac
done

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$@"
    else
        shasum -a 256 "$@"
    fi
}

if [[ "$MODE" == "drivers-only" ]]; then
    echo "=== Building Windows XP SP3 Guest Drivers (drivers_xp/ + build/xp_3dfx_drivers.iso) ==="
    sh "$SCRIPT_DIR/scripts/build_drivers_xp.sh"
    echo ""
    echo "=== SHA-256 Checksums ==="
    sha256_file build/xp_3dfx_drivers.iso
    exit 0
fi

echo "=== [1/2] Building UEFI 3-Option Boot Selector (build/BOOTX64.EFI) ==="
make clean
make all
ls -lh build/BOOTX64.EFI

if [[ "$MODE" == "efi-only" ]]; then
    echo ""
    echo "=== SHA-256 Checksums ==="
    sha256_file build/BOOTX64.EFI
    exit 0
fi

# Auto-select Linux x86_64 appliance build backend
if [[ "$MODE" == "auto" ]]; then
    if [[ -n "$REMOTE_HOST" ]]; then
        MODE="remote"
    elif [[ "$(uname -s)" == "Linux" && "$(uname -m)" == "x86_64" && "$(id -u)" == "0" ]]; then
        MODE="local"
    elif command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1; then
        MODE="docker"
    elif command -v qemu-system-x86_64 >/dev/null 2>&1; then
        MODE="qemu-vm"
    else
        echo ""
        echo "[!] Cannot build Linux x86_64 3D appliance without Docker, QEMU, or LINUX_BUILD_HOST." >&2
        echo "    Install QEMU (brew install qemu cdrtools) or Docker, or pass --remote root@<linux-ip>." >&2
        exit 1
    fi
fi

echo ""
echo "=== [2/2] Building XpLinux-3D Appliance + qemu-3dfx + XP 3D Driver ISO (backend: $MODE) ==="

case "$MODE" in
    local)
        if [[ "$(uname -s)" != "Linux" || "$(uname -m)" != "x86_64" ]]; then
            echo "ERROR: --local requires an x86_64 Linux host (use --qemu-vm, --docker, or --remote on macOS)." >&2
            exit 1
        fi
        if [[ -f /etc/alpine-release ]]; then
            USE_HOST_ALPINE=1 WORK_DIR="$SCRIPT_DIR/.work_alpine3d" SRC_ROOT="$SCRIPT_DIR" OUT_DIR="$SCRIPT_DIR/build" \
                sh "$SCRIPT_DIR/scripts/build_appliance_3d.sh"
        else
            WORK_DIR="${WORK_DIR:-/var/tmp/xp3d_efi_appliance}" SRC_ROOT="$SCRIPT_DIR" OUT_DIR="$SCRIPT_DIR/build" \
                sh "$SCRIPT_DIR/scripts/build_appliance_3d.sh"
        fi
        ;;

    docker)
        mkdir -p "$SCRIPT_DIR/.cache_3d"
        docker run --rm --platform linux/amd64 \
            -e USE_HOST_ALPINE=1 \
            -e WORK_DIR=/var/tmp/xp3d_work \
            -e CACHE_DIR=/src/.cache_3d \
            -e SRC_ROOT=/src \
            -e OUT_DIR=/src/build \
            -v "$SCRIPT_DIR:/src" \
            alpine:latest \
            sh /src/scripts/build_appliance_3d.sh
        ;;

    remote)
        if [[ -z "$REMOTE_HOST" ]]; then
            echo "ERROR: --remote requires user@host (or set LINUX_BUILD_HOST)." >&2
            exit 1
        fi
        REMOTE_WORK="${REMOTE_WORK:-/root/xp3d_efi_appliance}"
        echo "[*] Syncing sources to $REMOTE_HOST:$REMOTE_WORK..."
        ssh "$REMOTE_HOST" "mkdir -p '$REMOTE_WORK/include' '$REMOTE_WORK/src/win32_tests' '$REMOTE_WORK/scripts' '$REMOTE_WORK/patches' '$REMOTE_WORK/tools'"
        scp "$SCRIPT_DIR/include/vga_font8x16.h"       "$REMOTE_HOST:$REMOTE_WORK/include/"
        scp "$SCRIPT_DIR/src/xp_fb_viewer.c"           "$REMOTE_HOST:$REMOTE_WORK/src/"
        scp "$SCRIPT_DIR/src/xp3d_hotkeyd.c"           "$REMOTE_HOST:$REMOTE_WORK/src/"
        scp "$SCRIPT_DIR/src/kms_xrgb_preload.c"       "$REMOTE_HOST:$REMOTE_WORK/src/"
        scp "$SCRIPT_DIR/src/openglide_sdl2_qemu.cpp"  "$REMOTE_HOST:$REMOTE_WORK/src/"
        scp "$SCRIPT_DIR/src/win32_tests/"*            "$REMOTE_HOST:$REMOTE_WORK/src/win32_tests/"
        scp "$SCRIPT_DIR/patches/"*                    "$REMOTE_HOST:$REMOTE_WORK/patches/"
        scp "$SCRIPT_DIR/tools/xp_pe_check.py"         "$REMOTE_HOST:$REMOTE_WORK/tools/"
        scp "$SCRIPT_DIR/tools/xp_sp3_core_exports.json" "$REMOTE_HOST:$REMOTE_WORK/tools/"
        scp "$SCRIPT_DIR/scripts/install_to_emmc.sh"   "$REMOTE_HOST:$REMOTE_WORK/scripts/"
        scp "$SCRIPT_DIR/scripts/clean_emmc.sh"        "$REMOTE_HOST:$REMOTE_WORK/scripts/"
        scp "$SCRIPT_DIR/scripts/xp_hud.sh"            "$REMOTE_HOST:$REMOTE_WORK/scripts/"
        scp "$SCRIPT_DIR/scripts/gendef_pe32.py"       "$REMOTE_HOST:$REMOTE_WORK/scripts/"
        scp "$SCRIPT_DIR/scripts/pack_xp_drivers_iso.py" "$REMOTE_HOST:$REMOTE_WORK/scripts/"
        scp "$SCRIPT_DIR/scripts/build_drivers_xp.sh"  "$REMOTE_HOST:$REMOTE_WORK/scripts/"
        scp "$SCRIPT_DIR/scripts/build_appliance_3d.sh" "$REMOTE_HOST:$REMOTE_WORK/scripts/build_appliance_3d.sh"
        echo "[*] Executing build_appliance_3d.sh on $REMOTE_HOST..."
        ssh "$REMOTE_HOST" "WORK_DIR='$REMOTE_WORK' SRC_ROOT='$REMOTE_WORK' OUT_DIR='$REMOTE_WORK/out' sh '$REMOTE_WORK/scripts/build_appliance_3d.sh'"
        echo "[*] Pulling compiled artifacts into $SCRIPT_DIR/build/..."
        for art in XPLINUX3D.EFI xplinux3d.sqfs xp_3dfx_drivers.iso BOOTIA32.EFI vmlinuz initrd.img xp_fb_viewer xp3d_hotkeyd libxp3d_kms_fix.so; do
            scp "$REMOTE_HOST:$REMOTE_WORK/out/$art" "$SCRIPT_DIR/build/$art" 2>/dev/null || true
        done
        ;;

    qemu-vm)
        ALPINE_MIRROR="${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine/latest-stable}"
        VM_WORK="${VM_WORK:-$SCRIPT_DIR/.work_qemu_vm}"
        mkdir -p "$VM_WORK"

        ISO_MK=""
        for c in mkisofs genisoimage xorrisofs; do
            if command -v "$c" >/dev/null 2>&1; then ISO_MK="$c"; break; fi
        done
        if [[ -z "$ISO_MK" ]]; then
            echo "ERROR: Need mkisofs, genisoimage, or xorrisofs (brew install cdrtools / apt install genisoimage)." >&2
            exit 1
        fi

        echo "[*] Resolving Alpine x86_64 Virt builder ISO..."
        python3 - "$ALPINE_MIRROR" "$VM_WORK" << 'PYEOF'
import hashlib, os, re, shutil, sys, urllib.request
mirror, work = sys.argv[1], sys.argv[2]
yaml_txt = urllib.request.urlopen(f"{mirror}/releases/x86_64/latest-releases.yaml").read().decode()
m = re.search(r"file:\s*(alpine-virt-[0-9.]+-x86_64\.iso)\b[\s\S]{0,400}?sha256:\s*([0-9a-fA-F]{64})", yaml_txt)
assert m, "Could not resolve alpine-virt x86_64 ISO + sha256"
iso_file, iso_sha = m.group(1), m.group(2).lower()
dst = os.path.join(work, "alpine-virt-x86_64.iso")
tmp_cache = "/tmp/xp3d_alpine_iso_cache/alpine-virt-x86_64.iso"
if not (os.path.exists(dst) and hashlib.sha256(open(dst, "rb").read()).hexdigest() == iso_sha):
    if os.path.exists(tmp_cache) and hashlib.sha256(open(tmp_cache, "rb").read()).hexdigest() == iso_sha:
        shutil.copyfile(tmp_cache, dst)
        print(f"    [cached] {iso_file} from {tmp_cache} (SHA-256 verified)")
    else:
        print(f"    Downloading {mirror}/releases/x86_64/{iso_file} ...")
        data = urllib.request.urlopen(f"{mirror}/releases/x86_64/{iso_file}").read()
        assert hashlib.sha256(data).hexdigest() == iso_sha, "Alpine ISO SHA-256 mismatch!"
        open(dst, "wb").write(data)
        os.makedirs(os.path.dirname(tmp_cache), exist_ok=True)
        shutil.copyfile(dst, tmp_cache)
else:
    print(f"    [cached] {iso_file} (SHA-256 verified)")
PYEOF

        if command -v 7z >/dev/null 2>&1; then
            7z e -y "-o$VM_WORK" "$VM_WORK/alpine-virt-x86_64.iso" boot/vmlinuz-virt boot/initramfs-virt >/dev/null
        elif command -v bsdtar >/dev/null 2>&1; then
            bsdtar -xf "$VM_WORK/alpine-virt-x86_64.iso" -C "$VM_WORK" --strip-components=1 boot/vmlinuz-virt boot/initramfs-virt
        else
            echo "ERROR: Need 7z or bsdtar to extract vmlinuz-virt from ISO." >&2
            exit 1
        fi

        SEED_DIR="$VM_WORK/seed_src"
        rm -rf "$SEED_DIR" "$VM_WORK/seed.iso"
        mkdir -p "$SEED_DIR/include" "$SEED_DIR/src/win32_tests" "$SEED_DIR/scripts" "$SEED_DIR/patches" "$SEED_DIR/tools"
        cp "$SCRIPT_DIR/include/vga_font8x16.h"          "$SEED_DIR/include/"
        cp "$SCRIPT_DIR/src/xp_fb_viewer.c"              "$SEED_DIR/src/"
        cp "$SCRIPT_DIR/src/xp3d_hotkeyd.c"              "$SEED_DIR/src/"
        cp "$SCRIPT_DIR/src/kms_xrgb_preload.c"          "$SEED_DIR/src/"
        cp "$SCRIPT_DIR/src/openglide_sdl2_qemu.cpp"     "$SEED_DIR/src/"
        cp "$SCRIPT_DIR/src/win32_tests/"*               "$SEED_DIR/src/win32_tests/"
        cp "$SCRIPT_DIR/patches/"*                       "$SEED_DIR/patches/"
        cp "$SCRIPT_DIR/tools/xp_pe_check.py"            "$SEED_DIR/tools/"
        cp "$SCRIPT_DIR/tools/xp_sp3_core_exports.json"  "$SEED_DIR/tools/"
        cp "$SCRIPT_DIR/scripts/install_to_emmc.sh"      "$SEED_DIR/scripts/"
        cp "$SCRIPT_DIR/scripts/clean_emmc.sh"           "$SEED_DIR/scripts/"
        cp "$SCRIPT_DIR/scripts/xp_hud.sh"               "$SEED_DIR/scripts/"
        cp "$SCRIPT_DIR/scripts/gendef_pe32.py"          "$SEED_DIR/scripts/"
        cp "$SCRIPT_DIR/scripts/pack_xp_drivers_iso.py"  "$SEED_DIR/scripts/"
        cp "$SCRIPT_DIR/scripts/build_drivers_xp.sh"     "$SEED_DIR/scripts/"
        cp "$SCRIPT_DIR/scripts/build_appliance_3d.sh"   "$SEED_DIR/scripts/"
        if [[ "$REBUILD_3DFX" != "1" && -f "$SCRIPT_DIR/build/xplinux3d.sqfs" ]]; then
            mkdir -p "$SEED_DIR/prebuilt"
            cp "$SCRIPT_DIR/build/xplinux3d.sqfs" "$SEED_DIR/prebuilt/"
            [[ -f "$SCRIPT_DIR/build/xp_3dfx_drivers.iso" ]] && cp "$SCRIPT_DIR/build/xp_3dfx_drivers.iso" "$SEED_DIR/prebuilt/"
        fi

        cat > "$SEED_DIR/do_build.sh" << VMEOF
#!/bin/sh
set -eu
ip link set eth0 up && udhcpc -i eth0
echo "nameserver 1.1.1.1" >> /etc/resolv.conf
echo "nameserver 8.8.8.8" >> /etc/resolv.conf
cat > /etc/apk/repositories << 'REOF'
${ALPINE_MIRROR}/main
${ALPINE_MIRROR}/community
REOF
apk update
apk add --no-cache e2fsprogs blkid curl tar gzip
if ! blkid /dev/vda | grep -q ext4; then
    mkfs.ext4 -F /dev/vda
else
    e2fsck -fy /dev/vda >/dev/null 2>&1 || true
fi
mkdir -p /mnt/work
mount -t ext4 -o noatime /dev/vda /mnt/work
# Build inside /mnt/work/w/chroot on the 12 GiB ext4 disk (NOT live tmpfs /) so 1.5+ GiB packages fit easily!
USE_HOST_ALPINE=0 \
REBUILD_3DFX="${REBUILD_3DFX}" \
ALPINE_MIRROR="${ALPINE_MIRROR}" \
WORK_DIR=/mnt/work/w \
CACHE_DIR=/mnt/work/cache \
BUILD_REL_DIR=/var/tmp/xp3d_build \
SRC_ROOT=/mnt/seed \
OUT_DIR=/mnt/work/out \
    sh /mnt/seed/scripts/build_appliance_3d.sh
cd /mnt/work/out
tar -cf /dev/vdb XPLINUX3D.EFI xplinux3d.sqfs xp_3dfx_drivers.iso xp_fb_viewer xp3d_hotkeyd libxp3d_kms_fix.so vmlinuz initrd.img BOOTIA32.EFI
cd /
sync
umount /mnt/work
sync
VMEOF
        cat > "$SEED_DIR/run_vm_build.sh" << 'RUNEOF'
#!/bin/sh
if sh /mnt/seed/do_build.sh; then
    echo "=== XPLINUX3D_VM_BUILD_SUCCESS ==="
else
    echo "=== XPLINUX3D_VM_BUILD_FAILED ==="
fi
poweroff -f
RUNEOF
        chmod +x "$SEED_DIR/do_build.sh" "$SEED_DIR/run_vm_build.sh"
        "$ISO_MK" -quiet -R -J -joliet-long -V XP3DSEED -o "$VM_WORK/seed.iso" "$SEED_DIR"

        SCRATCH_DISK="$VM_WORK/scratch_ext4.raw"
        OUT_TAR_DISK="$VM_WORK/out_artifacts.raw"
        [[ -f "$SCRATCH_DISK" ]] || qemu-img create -f raw "$SCRATCH_DISK" 12G >/dev/null
        rm -f "$OUT_TAR_DISK"
        qemu-img create -f raw "$OUT_TAR_DISK" 512M >/dev/null

        echo "[*] Running isolated QEMU x86_64 builder VM (compiling QEMU 9.2.2 + qemu-3dfx + SquashFS)..."
        python3 -u - "$VM_WORK" "$SCRATCH_DISK" "$OUT_TAR_DISK" << 'PYVM'
import os, platform, subprocess, sys, time

work, scratch_disk, out_disk = sys.argv[1:4]
ncpu = min(os.cpu_count() or 4, 8)
accel = ["-accel", "tcg,thread=multi", "-cpu", "qemu64,+ssse3,+sse4.1,+sse4.2"]
if platform.system() == "Linux" and platform.machine() == "x86_64" and os.access("/dev/kvm", os.R_OK | os.W_OK):
    ncpu = min(os.cpu_count() or 4, 8)
    accel = ["-enable-kvm", "-cpu", "host"]

cmd = [
    "qemu-system-x86_64",
    "-machine", "q35",
    *accel,
    "-smp", str(ncpu),
    "-m", "4096M",
    "-nographic",
    "-no-reboot",
    "-kernel", os.path.join(work, "vmlinuz-virt"),
    "-initrd", os.path.join(work, "initramfs-virt"),
    "-append", "console=ttyS0,115200 modules=loop,squashfs,sd-mod,sr_mod,virtio_blk,virtio_net,ext4 quiet",
    "-drive", f"file={os.path.join(work, 'alpine-virt-x86_64.iso')},media=cdrom,readonly=on",
    "-drive", f"file={os.path.join(work, 'seed.iso')},media=cdrom,readonly=on",
    "-drive", f"file={scratch_disk},format=raw,if=virtio,cache=unsafe",
    "-drive", f"file={out_disk},format=raw,if=virtio,cache=writeback",
    "-netdev", "user,id=n0",
    "-device", "virtio-net-pci,netdev=n0",
]

proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
buf = b""
stage = 0
ok = False
t0 = time.time()

while True:
    ch = proc.stdout.read(1)
    if not ch:
        break
    sys.stdout.buffer.write(ch)
    sys.stdout.buffer.flush()
    buf += ch
    if b"XPLINUX3D_VM_BUILD_SUCCESS" in buf:
        ok = True
    if len(buf) > 4096:
        buf = buf[-2048:]

    if stage == 0 and b"localhost login:" in buf:
        stage = 1
        time.sleep(0.3)
        proc.stdin.write(b"root\n")
        proc.stdin.flush()
    elif stage == 1 and (b"localhost:~#" in buf or b"# " in buf[-16:]):
        stage = 2
        proc.stdin.write(b"mkdir -p /mnt/seed && mount /dev/sr1 /mnt/seed && sh /mnt/seed/run_vm_build.sh\n")
        proc.stdin.flush()

rc = proc.wait()
if not ok:
    sys.exit(f"ERROR: QEMU builder VM failed without XPLINUX3D_VM_BUILD_SUCCESS (rc={rc})")
print(f"\n[QEMU-VM BUILDER] Completed cleanly in {time.time() - t0:.1f}s")
PYVM

        echo "[*] Extracting compiled artifacts from VM output volume into $SCRIPT_DIR/build/..."
        tar -xf "$OUT_TAR_DISK" -C "$SCRIPT_DIR/build"
        rm -f "$OUT_TAR_DISK"
        if [[ "${KEEP_WORK:-0}" != "1" ]]; then
            rm -rf "$VM_WORK"
        fi
        ;;
esac

echo ""
echo "=== XpLinux-3D Build Summary ==="
ls -lh build/BOOTX64.EFI build/XPLINUX3D.EFI build/xplinux3d.sqfs build/xp_3dfx_drivers.iso \
       build/xp_fb_viewer build/xp3d_hotkeyd build/libxp3d_kms_fix.so build/BOOTIA32.EFI 2>/dev/null || true
echo ""
echo "=== SHA-256 Checksums ==="
sha256_file build/BOOTX64.EFI build/XPLINUX3D.EFI build/xplinux3d.sqfs build/xp_3dfx_drivers.iso \
            build/xp_fb_viewer build/xp3d_hotkeyd build/libxp3d_kms_fix.so
