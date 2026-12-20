#!/usr/bin/env bash
# ==============================================================================
# Reproducible Cross-Platform Image Builder (macOS & Linux)
# Target: Tiny CorePure64 17.1 + Xfbdev + FLWM + Custom RTL8723BS Wi-Fi
#         + Consolidated Single-Mount On-Demand QEMU 11.1.2 / KVM
# Output: tinycore-flwm-computestick-x86_64.img.gz (+ .sha256)
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORK_DIR="${WORK_DIR:-$SCRIPT_DIR/work}"
OUT_IMG_NAME="tinycore-flwm-computestick-x86_64.img"
OUT_GZ="$SCRIPT_DIR/${OUT_IMG_NAME}.gz"
RAW_SIZE="${RAW_SIZE:-640M}"

ALPINE_MIRROR="${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine/latest-stable}"
TC_MIRROR="${TC_MIRROR:-https://mirrors.dotsrc.org/tinycorelinux/17.x/x86_64}"
KERNEL_URL="${KERNEL_URL:-https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.18.35.tar.xz}"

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

ISO_MK=""
for c in mkisofs genisoimage xorrisofs; do
    if command -v "$c" >/dev/null 2>&1; then
        ISO_MK="$c"
        break
    fi
done
if [[ -z "$ISO_MK" ]]; then
    echo "ERROR: Need mkisofs, genisoimage, or xorrisofs." >&2
    exit 1
fi

SEVENZ=""
for c in 7z 7zz; do
    if command -v "$c" >/dev/null 2>&1; then
        SEVENZ="$c"
        break
    fi
done
if [[ -z "$SEVENZ" ]]; then
    echo "ERROR: Need 7z or 7zz (brew install sevenzip / apt install p7zip-full) to inspect .tcz ELF deps." >&2
    exit 1
fi

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1"
    else
        shasum -a 256 "$1"
    fi
}

mkdir -p "$WORK_DIR"

echo "=== [1/5] Downloading Tiny Core 17.1 base, Linux 6.18.35 source, & MD5-verified .tcz packages ==="
python3 -u - "$ALPINE_MIRROR" "$TC_MIRROR" "$KERNEL_URL" "$WORK_DIR" "$SEVENZ" << 'PYEOF'
import glob, gzip, hashlib, io, os, re, shutil, struct, subprocess, sys, tarfile, urllib.request

alpine_mirror, tc_mirror, kernel_url, work, sevenz = sys.argv[1:6]
kver = "6.18.35-tinycore64"

def fetch(url, dst, sha256=None, md5=None):
    if os.path.exists(dst):
        data = open(dst, "rb").read()
        if (not sha256 or hashlib.sha256(data).hexdigest() == sha256) and (not md5 or hashlib.md5(data).hexdigest() == md5):
            return
    print(f"  GET {url}")
    req = urllib.request.Request(url, headers={"User-Agent": "ComputeStickBuilder/1.0"})
    with urllib.request.urlopen(req) as resp, open(dst + ".part", "wb") as out:
        shutil.copyfileobj(resp, out)
    data = open(dst + ".part", "rb").read()
    if sha256:
        h = hashlib.sha256(data).hexdigest()
        assert h == sha256, f"SHA-256 mismatch for {url}: {h} != {sha256}"
    if md5:
        h = hashlib.md5(data).hexdigest()
        assert h == md5, f"MD5 mismatch for {url}: {h} != {md5}"
    os.replace(dst + ".part", dst)

# 1. Builder Alpine Virt ISO + 32-bit IA32 grub-efi APK
yaml_txt = urllib.request.urlopen(f"{alpine_mirror}/releases/x86_64/latest-releases.yaml").read().decode()
iso_file = iso_sha = None
for b in yaml_txt.split("- branch:"):
    mf = re.search(r"file:\s*(alpine-virt-[0-9.]+-x86_64\.iso)", b)
    ms = re.search(r"sha256:\s*([0-9a-fA-F]{64})", b)
    if mf and ms:
        iso_file, iso_sha = mf.group(1), ms.group(1).lower()
        break
assert iso_file
fetch(f"{alpine_mirror}/releases/x86_64/{iso_file}", os.path.join(work, "alpine-virt-x86_64.iso"), sha256=iso_sha)

idx_raw = urllib.request.urlopen(f"{alpine_mirror}/main/x86/APKINDEX.tar.gz").read()
with tarfile.open(fileobj=io.BytesIO(idx_raw), mode="r:gz") as tf:
    idx_txt = tf.extractfile("APKINDEX").read().decode()
grub_ver = next(
    dict(l.split(":", 1) for l in e.splitlines() if ":" in l)["V"]
    for e in idx_txt.split("\n\n")
    if dict(l.split(":", 1) for l in e.splitlines() if ":" in l).get("P") == "grub-efi"
)
fetch(f"{alpine_mirror}/main/x86/grub-efi-{grub_ver}.apk", os.path.join(work, "grub-efi-ia32.apk"))

# 2. Tiny Core 17.x kernel + split initrds + kernel config + Linux 6.18.35 source + RTL8723BS firmware
fetch(f"{tc_mirror}/release/distribution_files/vmlinuz64",   os.path.join(work, "vmlinuz64"))
fetch(f"{tc_mirror}/release/distribution_files/rootfs64.gz", os.path.join(work, "rootfs64.gz"))
fetch(f"{tc_mirror}/release/distribution_files/modules64.gz", os.path.join(work, "modules64.gz"))
fetch(f"{tc_mirror}/release/src/kernel/config-{kver}",       os.path.join(work, f"config-{kver}"))
fetch(kernel_url,                                            os.path.join(work, "linux-6.18.35.tar.xz"))

fw_dir = os.path.join(work, "firmware_rtl")
os.makedirs(fw_dir, exist_ok=True)
fw_base = "https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/rtlwifi"
fetch(f"{fw_base}/rtl8723bs_nic.bin",    os.path.join(fw_dir, "rtl8723bs_nic.bin"))
fetch(f"{fw_base}/rtl8723bs_wowlan.bin", os.path.join(fw_dir, "rtl8723bs_wowlan.bin"))

# 3. Resolve & MD5-verify Tiny Core 17.x .tcz extensions
tcz_url_base = f"{tc_mirror}/tcz"
md5_raw = gzip.decompress(urllib.request.urlopen(f"{tcz_url_base}/md5.db.gz").read()).decode()
md5_map = {p[1]: p[0] for line in md5_raw.splitlines() if len(p := line.split()) == 2}

def resolve_tree(roots):
    pkgs, deps = set(), {}
    def walk(pkg):
        pkg = pkg.strip().replace("KERNEL", kver)
        if not pkg or pkg in pkgs:
            return
        pkgs.add(pkg)
        try:
            raw = urllib.request.urlopen(f"{tcz_url_base}/{pkg}.dep").read().decode()
            deps[pkg + ".dep"] = raw.replace("KERNEL", kver)
            for d in raw.splitlines():
                walk(d)
        except Exception:
            pass
    for r in roots:
        walk(r)
    return pkgs, deps

desktop_roots = [
    "Xfbdev.tcz", "flwm.tcz", "aterm.tcz", "wbar.tcz",
    f"graphics-{kver}.tcz", f"wireless-{kver}.tcz", f"alsa-modules-{kver}.tcz",
    "dillo.tcz", "fluff.tcz", "wifi.tcz", "alsa.tcz",
    "parted.tcz", "dosfstools.tcz", "e2fsprogs.tcz", "util-linux.tcz", "gdisk.tcz",
]
desk_pkgs, desk_deps = resolve_tree(desktop_roots)
tcz_cache = os.path.join(work, "tcz_cache")
os.makedirs(tcz_cache, exist_ok=True)
print(f"  Fetching {len(desk_pkgs)} desktop & utility .tcz packages...")
for pkg in sorted(desk_pkgs):
    fetch(f"{tcz_url_base}/{pkg}", os.path.join(tcz_cache, pkg), md5=md5_map.get(pkg))
    if pkg in md5_map:
        open(os.path.join(tcz_cache, f"{pkg}.md5.txt"), "w").write(f"{md5_map[pkg]}  {pkg}\n")
for dfn, dtxt in desk_deps.items():
    open(os.path.join(tcz_cache, dfn), "w").write(dtxt)

# 4. Resolve QEMU 11.1.2 + KVM & compute exact ELF DT_NEEDED + libEGL/libgallium closure
qemu_all_pkgs, _ = resolve_tree(["qemu.tcz", f"kvm-{kver}.tcz"])
q_raw_dir = os.path.join(work, "qemu_raw_tcz")
os.makedirs(q_raw_dir, exist_ok=True)
print(f"  Fetching {len(qemu_all_pkgs)} QEMU/KVM candidate .tcz packages...")
for pkg in sorted(qemu_all_pkgs):
    src_cached = os.path.join(tcz_cache, pkg)
    dst = os.path.join(q_raw_dir, pkg)
    if os.path.exists(src_cached):
        shutil.copyfile(src_cached, dst)
    else:
        fetch(f"{tcz_url_base}/{pkg}", dst, md5=md5_map.get(pkg))

shutil.copyfile(os.path.join(q_raw_dir, f"kvm-{kver}.tcz"), os.path.join(work, f"kvm-{kver}.tcz"))

unp = os.path.join(work, "so_scan")
if os.path.exists(unp):
    shutil.rmtree(unp)
os.makedirs(unp)
so_provider = {}
for tcz in sorted(glob.glob(os.path.join(q_raw_dir, "*.tcz"))):
    bn = os.path.basename(tcz)
    sub = os.path.join(unp, bn)
    os.makedirs(sub)
    subprocess.run([sevenz, "x", "-y", f"-o{sub}", tcz, "-r", "*.so*", "qemu-system-x86_64", "qemu-img"],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for root, _, files in os.walk(sub):
        for fn in files:
            if ".so" in fn:
                so_provider.setdefault(fn, []).append((bn, os.path.join(root, fn)))

def elf_needed(path):
    try:
        rp = path
        while os.path.islink(rp):
            t = os.readlink(rp)
            rp = t if os.path.isabs(t) else os.path.join(os.path.dirname(rp), t)
        data = open(rp, "rb").read()
        if data[:4] != b"\x7fELF":
            return []
        e_phoff = struct.unpack_from("<Q", data, 32)[0]
        e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
        vaddrs, dyn_off, dyn_sz = [], 0, 0
        for i in range(e_phnum):
            off = e_phoff + i * e_phentsize
            pt, pf, po, pv, pp, pfs, pms, pa = struct.unpack_from("<IIQQQQQQ", data, off)
            if pt == 1:
                vaddrs.append((pv, pms, po))
            elif pt == 2:
                dyn_off, dyn_sz = po, pfs
        def v2o(va):
            for v, m, o in vaddrs:
                if v <= va < v + m:
                    return o + (va - v)
            return 0
        needed, strtab, entries = [], 0, []
        for pos in range(dyn_off, dyn_off + dyn_sz, 16):
            tag, val = struct.unpack_from("<QQ", data, pos)
            if tag == 0:
                break
            entries.append((tag, val))
            if tag == 5:
                strtab = v2o(val)
        for tag, val in entries:
            if tag == 1 and strtab:
                end = data.find(b"\x00", strtab + val)
                needed.append(data[strtab + val:end].decode())
        return needed
    except Exception:
        return []

base_libc = {"libc.so.6", "libm.so.6", "libpthread.so.0", "libdl.so.2", "librt.so.1", "libresolv.so.2", "libutil.so.1", "ld-linux-x86-64.so.2"}
bundle_tcz = {"qemu.tcz", "gcc_libs.tcz", "mesa.tcz", "libGL.tcz", "libEGL.tcz"}
visited_so, queue = set(), []
for b in ["usr/local/bin/qemu-system-x86_64", "usr/local/bin/qemu-img"]:
    queue.extend(elf_needed(os.path.join(unp, "qemu.tcz", b)))
for extra in ("mesa.tcz", "libGL.tcz", "libEGL.tcz"):
    for root, _, files in os.walk(os.path.join(unp, extra)):
        for fn in files:
            if ".so" in fn:
                queue.extend(elf_needed(os.path.join(root, fn)))
while queue:
    so = queue.pop(0)
    if so in visited_so or so in base_libc:
        continue
    visited_so.add(so)
    provs = so_provider.get(so, [])
    if not provs:
        continue
    chosen_tcz, chosen_path = sorted(provs, key=lambda x: os.path.getsize(os.path.join(q_raw_dir, x[0])))[0]
    bundle_tcz.add(chosen_tcz)
    queue.extend(elf_needed(chosen_path))
shutil.rmtree(unp)

q_bundle_dir = os.path.join(work, "qemu_bundle_tcz")
if os.path.exists(q_bundle_dir):
    shutil.rmtree(q_bundle_dir)
os.makedirs(q_bundle_dir)
for fn in sorted(bundle_tcz):
    shutil.copyfile(os.path.join(q_raw_dir, fn), os.path.join(q_bundle_dir, fn))
shutil.rmtree(q_raw_dir)
print(f"  Selected {len(bundle_tcz)} exact runtime .tcz libraries for consolidated computestick-qemu-11.1.2.tcz")
PYEOF

echo "=== [2/5] Extracting builder kernel & staging host_work ISO ==="
"$SEVENZ" e -y "-o$WORK_DIR" "$WORK_DIR/alpine-virt-x86_64.iso" boot/vmlinuz-virt boot/initramfs-virt >/dev/null

STAGE_DIR="$WORK_DIR/stage_iso"
rm -rf "$STAGE_DIR" "$WORK_DIR/host_work.iso"
mkdir -p "$STAGE_DIR/payload"
cp "$SCRIPT_DIR"/payload/* "$STAGE_DIR/payload/"
for item in vmlinuz64 rootfs64.gz modules64.gz config-6.18.35-tinycore64 linux-6.18.35.tar.xz grub-efi-ia32.apk kvm-6.18.35-tinycore64.tcz firmware_rtl tcz_cache qemu_bundle_tcz; do
    cp -R "$WORK_DIR/$item" "$STAGE_DIR/"
done
"$ISO_MK" -quiet -R -J -joliet-long -V TCHOSTWORK -o "$WORK_DIR/host_work.iso" "$STAGE_DIR"
rm -rf "$STAGE_DIR"

RAW_IMG="$WORK_DIR/$OUT_IMG_NAME"
SCRATCH_QCOW="$WORK_DIR/kbuild_scratch.qcow2"
rm -f "$RAW_IMG" "$SCRATCH_QCOW"
qemu-img create -f raw "$RAW_IMG" "$RAW_SIZE"
qemu-img create -f qcow2 "$SCRATCH_QCOW" 4G

echo "=== [3/5] Running isolated QEMU builder VM (compiling r8723bs.ko & assembling image) ==="
python3 -u - "$WORK_DIR" "$RAW_IMG" "$SCRATCH_QCOW" << 'PYEOF'
import os, platform, subprocess, sys, time

work, raw_img, scratch_qcow = sys.argv[1:4]

accel = ["-accel", "tcg,thread=multi", "-cpu", "max"]
if platform.system() == "Linux" and platform.machine() == "x86_64" and os.access("/dev/kvm", os.R_OK | os.W_OK):
    accel = ["-enable-kvm", "-cpu", "host"]

cmd = [
    "qemu-system-x86_64",
    "-machine", "q35",
    *accel,
    "-smp", "4",
    "-m", "2048M",
    "-nographic",
    "-no-reboot",
    "-kernel", os.path.join(work, "vmlinuz-virt"),
    "-initrd", os.path.join(work, "initramfs-virt"),
    "-append", "console=ttyS0,115200 modules=loop,squashfs,sd-mod,usb-storage,sr_mod,virtio_blk,virtio_net,ext4 quiet",
    "-drive", f"file={os.path.join(work, 'alpine-virt-x86_64.iso')},media=cdrom,readonly=on",
    "-drive", f"file={os.path.join(work, 'host_work.iso')},media=cdrom,readonly=on",
    "-drive", f"file={raw_img},format=raw,if=virtio",
    "-drive", f"file={scratch_qcow},format=qcow2,if=virtio",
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
    if b"TINYCORE_FLWM_BUILD_SUCCESS" in buf:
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
            "mkdir -p /mnt/host_work && mount /dev/sr1 /mnt/host_work && "
            "(sh /mnt/host_work/payload/build_tinycore_image.sh || { echo '=== TC_BUILD_FAILED ==='; poweroff -f; })\n"
        )
        proc.stdin.write(boot_cmds.encode())
        proc.stdin.flush()

rc = proc.wait()
if not ok:
    sys.exit(f"ERROR: QEMU builder exited without TINYCORE_FLWM_BUILD_SUCCESS (rc={rc})")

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
echo " Flash to USB  : sudo bash $SCRIPT_DIR/flash_tinycore_usb.sh"
echo "========================================================================"
