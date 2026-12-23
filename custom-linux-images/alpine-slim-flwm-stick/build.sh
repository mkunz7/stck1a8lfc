#!/usr/bin/env bash
# ==============================================================================
# Reproducible Cross-Platform Image Builder (macOS & Linux)
# Target: Alpine-Slim 3.25 + FLWM + QEMU/KVM for Intel Compute Stick (STCK1A8LFC)
# Output: alpine-slim-flwm-computestick-x86_64.img.gz (+ .sha256)
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORK_DIR="${WORK_DIR:-$SCRIPT_DIR/work}"
OUT_IMG_NAME="alpine-slim-flwm-computestick-x86_64.img"
OUT_GZ="$SCRIPT_DIR/${OUT_IMG_NAME}.gz"
RAW_SIZE="${RAW_SIZE:-1440M}"
ALPINE_MIRROR="${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine/latest-stable}"

export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"

need_cmd() {
    if ! command -v "$1" >/dev/null 2>&1; then
        echo "ERROR: Missing required host tool '$1'." >&2
        echo "  macOS (Homebrew): brew install qemu cdrtools sevenzip python3" >&2
        echo "  Debian/Ubuntu   : sudo apt install qemu-system-x86 qemu-utils genisoimage p7zip-full python3 curl" >&2
        exit 1
    fi
}

need_cmd qemu-system-x86_64
need_cmd qemu-img
need_cmd python3
need_cmd curl
need_cmd gzip

# Pick ISO9660 generator (mkisofs / genisoimage / xorrisofs)
ISO_MK=""
for c in mkisofs genisoimage xorrisofs; do
    if command -v "$c" >/dev/null 2>&1; then
        ISO_MK="$c"
        break
    fi
done
if [[ -z "$ISO_MK" ]]; then
    echo "ERROR: Need mkisofs, genisoimage, or xorrisofs (brew install cdrtools / apt install genisoimage)." >&2
    exit 1
fi

# Pick ISO kernel/initrd extractor (7z / 7zz / bsdtar)
extract_iso_boot() {
    local iso="$1" outdir="$2"
    if command -v 7z >/dev/null 2>&1; then
        7z e -y "-o$outdir" "$iso" boot/vmlinuz-virt boot/initramfs-virt >/dev/null
    elif command -v 7zz >/dev/null 2>&1; then
        7zz e -y "-o$outdir" "$iso" boot/vmlinuz-virt boot/initramfs-virt >/dev/null
    elif command -v bsdtar >/dev/null 2>&1; then
        bsdtar -xf "$iso" -C "$outdir" --strip-components=1 boot/vmlinuz-virt boot/initramfs-virt
    else
        echo "ERROR: Need 7z (sevenzip / p7zip-full) or bsdtar (libarchive-tools) to extract kernel from ISO." >&2
        exit 1
    fi
}

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1"
    else
        shasum -a 256 "$1"
    fi
}

mkdir -p "$WORK_DIR"

echo "=== [1/5] Resolving latest Alpine x86_64 Virt ISO & 32-bit IA32 grub-efi APK ==="
python3 - "$ALPINE_MIRROR" "$WORK_DIR" << 'PYEOF'
import hashlib, io, os, re, sys, tarfile, urllib.request

mirror, work = sys.argv[1], sys.argv[2]

# 1. Resolve latest alpine-virt x86_64 ISO + SHA256 from latest-releases.yaml
yaml_url = f"{mirror}/releases/x86_64/latest-releases.yaml"
yaml_txt = urllib.request.urlopen(yaml_url).read().decode()
blocks = re.split(r"(?m)^-(?:\s|$)", yaml_txt)
iso_file = iso_sha = None
for b in blocks:
    m_file = re.search(r"file:\s*(alpine-virt-[0-9.]+-x86_64\.iso)", b)
    m_sha = re.search(r"sha256:\s*([0-9a-fA-F]{64})", b)
    if m_file and m_sha:
        iso_file, iso_sha = m_file.group(1), m_sha.group(1).lower()
        break
assert iso_file, "Could not locate alpine-virt x86_64 ISO in latest-releases.yaml"

iso_dst = os.path.join(work, "alpine-virt-x86_64.iso")
need_dl = True
if os.path.exists(iso_dst):
    h = hashlib.sha256(open(iso_dst, "rb").read()).hexdigest()
    if h == iso_sha:
        print(f"  [cached] {iso_file} (SHA-256 verified)")
        need_dl = False
if need_dl:
    iso_url = f"{mirror}/releases/x86_64/{iso_file}"
    print(f"  Downloading {iso_url} ...")
    data = urllib.request.urlopen(iso_url).read()
    h = hashlib.sha256(data).hexdigest()
    assert h == iso_sha, f"SHA-256 mismatch for {iso_file}: {h} != {iso_sha}"
    with open(iso_dst, "wb") as f:
        f.write(data)
    print(f"  Verified {iso_file} ({len(data)//1024//1024} MiB)")

# 2. Resolve 32-bit x86 grub-efi-<ver>.apk from main/x86/APKINDEX.tar.gz (for BOOTIA32.EFI)
idx_url = f"{mirror}/main/x86/APKINDEX.tar.gz"
idx_raw = urllib.request.urlopen(idx_url).read()
with tarfile.open(fileobj=io.BytesIO(idx_raw), mode="r:gz") as tf:
    idx_txt = tf.extractfile("APKINDEX").read().decode()

grub_ver = None
for entry in idx_txt.split("\n\n"):
    kv = dict(line.split(":", 1) for line in entry.splitlines() if ":" in line)
    if kv.get("P") == "grub-efi":
        grub_ver = kv.get("V")
        break
assert grub_ver, "Could not find x86 grub-efi in APKINDEX"

apk_name = f"grub-efi-{grub_ver}.apk"
apk_url = f"{mirror}/main/x86/{apk_name}"
apk_dst = os.path.join(work, "grub-efi-ia32.apk")
print(f"  Downloading 32-bit IA32 GRUB modules: {apk_url} ...")
apk_data = urllib.request.urlopen(apk_url).read()
with open(apk_dst, "wb") as f:
    f.write(apk_data)
print(f"  Saved grub-efi-ia32.apk ({len(apk_data)//1024} KiB)")
PYEOF

echo "=== [2/5] Extracting builder kernel/initramfs & packing seed ISO ==="
extract_iso_boot "$WORK_DIR/alpine-virt-x86_64.iso" "$WORK_DIR"

SEED_DIR="$WORK_DIR/seed_dir"
rm -rf "$SEED_DIR" "$WORK_DIR/seed.iso"
mkdir -p "$SEED_DIR"
cp "$SCRIPT_DIR"/payload/* "$SEED_DIR/"
cp "$WORK_DIR/grub-efi-ia32.apk" "$SEED_DIR/grub-efi-ia32.apk"
"$ISO_MK" -quiet -R -J -joliet-long -V SLIMSEED -o "$WORK_DIR/seed.iso" "$SEED_DIR"

RAW_IMG="$WORK_DIR/$OUT_IMG_NAME"
rm -f "$RAW_IMG"
qemu-img create -f raw "$RAW_IMG" "$RAW_SIZE"

echo "=== [3/5] Running isolated QEMU builder VM to provision Dual-UEFI Alpine-Slim ==="
python3 -u - "$WORK_DIR" "$RAW_IMG" << 'PYEOF'
import os, platform, subprocess, sys, time

work, raw_img = sys.argv[1], sys.argv[2]

accel = ["-accel", "tcg,thread=multi", "-cpu", "qemu64,+ssse3,+sse4.1,+sse4.2"]
if platform.system() == "Linux" and platform.machine() == "x86_64" and os.access("/dev/kvm", os.R_OK | os.W_OK):
    accel = ["-enable-kvm", "-cpu", "host"]

cmd = [
    "qemu-system-x86_64",
    "-machine", "q35",
    *accel,
    "-smp", "4",
    "-m", "1536M",
    "-nographic",
    "-no-reboot",
    "-kernel", os.path.join(work, "vmlinuz-virt"),
    "-initrd", os.path.join(work, "initramfs-virt"),
    "-append", "console=ttyS0,115200 modules=loop,squashfs,sd-mod,usb-storage,sr_mod,virtio_blk,virtio_net quiet",
    "-drive", f"file={os.path.join(work, 'alpine-virt-x86_64.iso')},media=cdrom,readonly=on",
    "-drive", f"file={os.path.join(work, 'seed.iso')},media=cdrom,readonly=on",
    "-drive", f"file={raw_img},format=raw,if=virtio",
    "-netdev", "user,id=n0",
    "-device", "virtio-net-pci,netdev=n0",
]

proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
buf = b""
stage = 0
ok = False
start = time.time()

while True:
    ch = proc.stdout.read(1)
    if not ch:
        break
    sys.stdout.buffer.write(ch)
    sys.stdout.buffer.flush()
    buf += ch
    if b"ALPINE_SLIM_BUILD_SUCCESS" in buf:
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
        boot_cmds = (
            "ip link set eth0 up && udhcpc -i eth0 && "
            "echo 'nameserver 1.1.1.1' >> /etc/resolv.conf && "
            "mkdir -p /mnt/seed && mount /dev/sr1 /mnt/seed && "
            "(sh /mnt/seed/provision_slim.sh || { echo '=== SLIM_BUILD_FAILED ==='; poweroff -f; })\n"
        )
        proc.stdin.write(boot_cmds.encode())
        proc.stdin.flush()

rc = proc.wait()
if not ok:
    sys.exit(f"ERROR: QEMU builder exited without ALPINE_SLIM_BUILD_SUCCESS (rc={rc})")

# Ensure FAT32 volume dirty byte at LBA 2048 + 65 is clean (0x00)
with open(raw_img, "r+b") as f:
    f.seek(2048 * 512 + 65)
    if f.read(1) != b"\x00":
        f.seek(2048 * 512 + 65)
        f.write(b"\x00")
        print("[BUILDER] Cleared FAT32 dirty flag at LBA 2048 + 65")

print(f"\n[BUILDER] Completed cleanly in {time.time() - start:.1f}s")
PYEOF

echo "=== [4/5] Compressing $OUT_GZ & generating SHA-256 ==="
gzip -c -9 "$RAW_IMG" > "$OUT_GZ"
(cd "$SCRIPT_DIR" && sha256_file "$(basename "$OUT_GZ")" | tee "$(basename "$OUT_GZ").sha256")

if [[ "${KEEP_WORK:-0}" != "1" ]]; then
    echo "=== [5/5] Cleaning temporary $WORK_DIR (set KEEP_WORK=1 to retain) ==="
    rm -rf "$WORK_DIR"
fi

echo ""
echo "========================================================================"
echo " BUILD COMPLETE: $OUT_GZ"
echo " Flash to USB  : sudo bash $SCRIPT_DIR/flash_alpine_slim_usb.sh"
echo "========================================================================"
