#!/usr/bin/env python3
"""
expand_winxp_img.py - Grow a Windows XP raw disk image (single NTFS partition) offline.

Usage:  tools/expand_winxp_img.py SRC.img DST.img [SIZE_GIB=5]

Copies SRC to DST, extends the file to SIZE_GIB, grows MBR partition 1 to the end of the disk
and runs ntfsresize inside a throw-away Alpine x86_64 QEMU VM (rootless; works on macOS/Linux).
XP runs a one-time CHKDSK on its first boot after the resize - this is normal.
The source image is never modified.
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request

MIRROR = "https://dl-cdn.alpinelinux.org/alpine/latest-stable"


def seabios_heads(total_sectors: int) -> int:
    """Heads SeaBIOS reports through INT 13h (LBA translation) for a disk of this size."""
    for limit, heads in ((1024 * 16 * 63, 16), (1024 * 32 * 63, 32), (1024 * 64 * 63, 64), (1024 * 128 * 63, 128)):
        if total_sectors <= limit:
            return heads
    return 255


def fix_bpb_geometry(path: str) -> None:
    """NTFS boot code trusts the BPB 'heads' field; it must match what SeaBIOS now reports for the bigger disk."""
    import struct
    disk_sectors = os.path.getsize(path) // 512
    heads = seabios_heads(disk_sectors)
    with open(path, "r+b") as f:
        mbr = f.read(512)
        start = struct.unpack_from("<I", mbr, 446 + 8)[0]
        f.seek(start * 512)
        bs = f.read(512)
        assert bs[3:11] == b"NTFS    ", "partition 1 is not NTFS"
        total = struct.unpack_from("<Q", bs, 0x28)[0]
        old = struct.unpack_from("<H", bs, 0x1A)[0]
        for lba in (start, start + total):  # primary boot sector + backup in the last sector
            f.seek(lba * 512)
            sec = bytearray(f.read(512))
            if sec[3:11] != b"NTFS    ":
                continue
            struct.pack_into("<H", sec, 0x1A, heads)
            f.seek(lba * 512)
            f.write(sec)
    print(f"[*] BPB heads {old} -> {heads} (matches SeaBIOS translation for {disk_sectors} sectors)")


def main() -> None:
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    src, dst = sys.argv[1], sys.argv[2]
    gib = int(sys.argv[3]) if len(sys.argv) > 3 else 5
    os.environ["PATH"] = "/opt/homebrew/bin:/usr/local/bin:" + os.environ.get("PATH", "")
    size = gib * 1024 ** 3
    if os.path.getsize(src) >= size:
        sys.exit(f"{src} is already >= {gib} GiB")

    cache = os.path.join(tempfile.gettempdir(), "xp3d_alpine_iso_cache")
    os.makedirs(cache, exist_ok=True)
    yml = urllib.request.urlopen(f"{MIRROR}/releases/x86_64/latest-releases.yaml").read().decode()
    m = re.search(r"file:\s*(alpine-virt-[0-9.]+-x86_64\.iso)\b[\s\S]{0,400}?sha256:\s*([0-9a-fA-F]{64})", yml)
    iso_file, iso_sha = m.group(1), m.group(2).lower()
    iso = os.path.join(cache, "alpine-virt-x86_64.iso")
    if not (os.path.exists(iso) and hashlib.sha256(open(iso, "rb").read()).hexdigest() == iso_sha):
        data = urllib.request.urlopen(f"{MIRROR}/releases/x86_64/{iso_file}").read()
        assert hashlib.sha256(data).hexdigest() == iso_sha
        open(iso, "wb").write(data)

    print(f"[*] Copying {src} -> {dst} and extending to {gib} GiB...")
    shutil.copyfile(src, dst)
    os.truncate(dst, size)

    work = tempfile.mkdtemp(prefix="xp_expand_")
    try:
        if shutil.which("7z"):
            subprocess.run(["7z", "e", "-y", f"-o{work}", iso, "boot/vmlinuz-virt", "boot/initramfs-virt"],
                           check=True, stdout=subprocess.DEVNULL)
        else:
            subprocess.run(["bsdtar", "-xf", iso, "-C", work, "--strip-components=1",
                            "boot/vmlinuz-virt", "boot/initramfs-virt"], check=True)
        seed = os.path.join(work, "seed")
        os.makedirs(seed)
        open(os.path.join(seed, "run.sh"), "w", newline="\n").write(f"""#!/bin/sh
set -u
ip link set eth0 up && udhcpc -i eth0 >/dev/null
printf '%s\\n' '{MIRROR}/main' '{MIRROR}/community' > /etc/apk/repositories
apk add --no-cache ntfs-3g-progs util-linux-misc sfdisk >/dev/null 2>&1 || apk add --no-cache ntfs-3g-progs util-linux-misc
echo "--- partition table BEFORE ---"; sfdisk -d /dev/vda
echo ',+' | sfdisk -N 1 --force --no-reread /dev/vda >/dev/null 2>&1
echo "--- partition table AFTER ---"; sfdisk -d /dev/vda
START=$(sfdisk -J /dev/vda | sed -n 's/.*"start": *\\([0-9]*\\).*/\\1/p' | head -n 1)
SIZE=$(sfdisk -J /dev/vda | sed -n 's/.*"size": *\\([0-9]*\\).*/\\1/p' | head -n 1)
echo "p1 start=$START size=$SIZE sectors"
blockdev --rereadpt /dev/vda 2>/dev/null || partx -u /dev/vda 2>/dev/null
mdev -s 2>/dev/null; sleep 1
ls -la /dev/vda1 || {{ echo "no /dev/vda1"; echo "=== XP_EXPAND_FAIL ==="; poweroff -f; }}
echo "--- ntfsresize info (before) ---"; ntfsresize -f --info /dev/vda1 | tail -n 8
echo y | ntfsresize -f /dev/vda1
RC=$?
echo "--- ntfsfix (read-only check) ---"; ntfsfix -n /dev/vda1
sync
[ "$RC" = 0 ] && echo "=== XP_EXPAND_OK ===" || echo "=== XP_EXPAND_FAIL ==="
poweroff -f
""")
        iso_mk = shutil.which("mkisofs") or shutil.which("genisoimage") or shutil.which("xorrisofs")
        seed_iso = os.path.join(work, "seed.iso")
        subprocess.run([iso_mk, "-quiet", "-R", "-J", "-V", "XPEXPAND", "-o", seed_iso, seed], check=True)
        cmd = ["qemu-system-x86_64", "-machine", "q35", "-accel", "tcg,thread=multi",
               "-cpu", "qemu64,+ssse3,+sse4.1,+sse4.2", "-smp", "4", "-m", "1536M", "-nographic", "-no-reboot",
               "-kernel", os.path.join(work, "vmlinuz-virt"), "-initrd", os.path.join(work, "initramfs-virt"),
               "-append", "console=ttyS0,115200 modules=loop,squashfs,sd-mod,sr_mod,virtio_blk,virtio_net,ext4 quiet",
               "-drive", f"file={iso},media=cdrom,readonly=on",
               "-drive", f"file={seed_iso},media=cdrom,readonly=on",
               "-drive", f"file={dst},format=raw,if=virtio,cache=writeback",
               "-netdev", "user,id=n0", "-device", "virtio-net-pci,netdev=n0"]
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
        buf, stage, ok, t0 = b"", 0, False, time.time()
        while True:
            ch = proc.stdout.read(1)
            if not ch:
                break
            sys.stdout.buffer.write(ch)
            sys.stdout.buffer.flush()
            buf += ch
            if b"XP_EXPAND_OK" in buf:
                ok = True
            buf = buf[-2048:]
            if stage == 0 and b"localhost login:" in buf:
                stage = 1
                time.sleep(0.3)
                proc.stdin.write(b"root\n")
                proc.stdin.flush()
            elif stage == 1 and (b"localhost:~#" in buf or b"# " in buf[-16:]):
                stage = 2
                proc.stdin.write(b"mkdir -p /mnt/seed && mount /dev/sr1 /mnt/seed && sh /mnt/seed/run.sh\n")
                proc.stdin.flush()
        proc.wait()
        if not ok:
            sys.exit("ntfsresize failed - see log above")
        fix_bpb_geometry(dst)
        print(f"\n[OK] {dst} is now {gib} GiB with NTFS grown to fill it ({time.time() - t0:.0f}s)")
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
