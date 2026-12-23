#!/usr/bin/env python3
"""
xp_add_files.py - copy files into the NTFS partition of a Windows XP raw disk image (offline, rootless).

Usage:  tools/xp_add_files.py IMAGE.img PAYLOAD_DIR_OR_ISO

The payload mirrors C:\\ (e.g. PAYLOAD/Games/Foo -> C:\\Games\\Foo, PAYLOAD/WINDOWS/system32/x.exe ->
C:\\WINDOWS\\system32\\x.exe). A throw-away Alpine VM mounts partition 1 read-write with ntfs-3g, copies the
files, and unmounts cleanly. The image must not be in use (XP / QEMU shut down).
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


def main() -> None:
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    img, payload = sys.argv[1], sys.argv[2]
    os.environ["PATH"] = "/opt/homebrew/bin:/usr/local/bin:" + os.environ.get("PATH", "")
    work = tempfile.mkdtemp(prefix="xp_add_")
    try:
        if os.path.isdir(payload):
            iso_mk = shutil.which("mkisofs") or shutil.which("genisoimage") or shutil.which("xorrisofs")
            payload_iso = os.path.join(work, "payload.iso")
            subprocess.run([iso_mk, "-quiet", "-R", "-J", "-joliet-long", "-V", "XP_PAYLOAD", "-o", payload_iso, payload], check=True)
        else:
            payload_iso = payload

        cache = os.path.join(tempfile.gettempdir(), "xp3d_alpine_iso_cache")
        os.makedirs(cache, exist_ok=True)
        yml = urllib.request.urlopen(f"{MIRROR}/releases/x86_64/latest-releases.yaml").read().decode()
        m = re.search(r"file:\s*(alpine-virt-[0-9.]+-x86_64\.iso)\b[\s\S]{0,400}?sha256:\s*([0-9a-fA-F]{64})", yml)
        iso_file, iso_sha = m.group(1), m.group(2).lower()
        alpine = os.path.join(cache, "alpine-virt-x86_64.iso")
        if not (os.path.exists(alpine) and hashlib.sha256(open(alpine, "rb").read()).hexdigest() == iso_sha):
            data = urllib.request.urlopen(f"{MIRROR}/releases/x86_64/{iso_file}").read()
            assert hashlib.sha256(data).hexdigest() == iso_sha
            open(alpine, "wb").write(data)
        if shutil.which("7z"):
            subprocess.run(["7z", "e", "-y", f"-o{work}", alpine, "boot/vmlinuz-virt", "boot/initramfs-virt"], check=True, stdout=subprocess.DEVNULL)
        else:
            subprocess.run(["bsdtar", "-xf", alpine, "-C", work, "--strip-components=1", "boot/vmlinuz-virt", "boot/initramfs-virt"], check=True)

        seed = os.path.join(work, "seed")
        os.makedirs(seed)
        open(os.path.join(seed, "run.sh"), "w", newline="\n").write(f"""#!/bin/sh
ip link set eth0 up && udhcpc -i eth0 >/dev/null
printf '%s\\n' '{MIRROR}/main' '{MIRROR}/community' > /etc/apk/repositories
apk add --no-cache ntfs-3g ntfs-3g-progs util-linux-misc >/dev/null 2>&1 || apk add --no-cache ntfs-3g ntfs-3g-progs util-linux-misc
modprobe fuse 2>/dev/null; [ -c /dev/fuse ] || mknod /dev/fuse c 10 229
blockdev --rereadpt /dev/vda 2>/dev/null; mdev -s 2>/dev/null; sleep 1
mkdir -p /mnt/ntfs /mnt/payload
mount -o ro /dev/sr2 /mnt/payload || {{ echo "cannot mount payload"; echo "=== XP_ADD_FAIL ==="; poweroff -f; }}
if ! ntfs-3g -o rw,noatime,windows_names /dev/vda1 /mnt/ntfs 2>/tmp/m.err; then
    cat /tmp/m.err; echo "[*] unclean volume - clearing dirty flag with ntfsfix -d"
    ntfsfix -d /dev/vda1; ntfs-3g -o rw,noatime,windows_names /dev/vda1 /mnt/ntfs || {{ echo "=== XP_ADD_FAIL ==="; poweroff -f; }}
fi
echo "--- C:\\\\ before ---"; ls /mnt/ntfs; df -h /mnt/ntfs | tail -n 1
cp -rf /mnt/payload/. /mnt/ntfs/ ; RC=$?
echo "--- C:\\\\ after ---"; ls /mnt/ntfs; df -h /mnt/ntfs | tail -n 1
echo "--- spot check ---"; ls -la "/mnt/ntfs/Documents and Settings/All Users/Desktop" 2>&1 | head -n 12
sync; umount /mnt/ntfs; sync
ntfsfix -n /dev/vda1 | tail -n 3
[ "$RC" = 0 ] && echo "=== XP_ADD_OK ===" || echo "=== XP_ADD_FAIL ==="
poweroff -f
""")
        seed_iso = os.path.join(work, "seed.iso")
        iso_mk = shutil.which("mkisofs") or shutil.which("genisoimage") or shutil.which("xorrisofs")
        subprocess.run([iso_mk, "-quiet", "-R", "-J", "-V", "XPADD", "-o", seed_iso, seed], check=True)
        cmd = ["qemu-system-x86_64", "-machine", "q35", "-accel", "tcg,thread=multi", "-cpu", "qemu64,+ssse3,+sse4.1,+sse4.2",
               "-smp", "4", "-m", "2048M", "-nographic", "-no-reboot",
               "-kernel", os.path.join(work, "vmlinuz-virt"), "-initrd", os.path.join(work, "initramfs-virt"),
               "-append", "console=ttyS0,115200 modules=loop,squashfs,isofs,fuse,sd-mod,sr_mod,virtio_blk,virtio_net,ext4 quiet",
               "-drive", f"file={alpine},media=cdrom,readonly=on", "-drive", f"file={seed_iso},media=cdrom,readonly=on",
               "-drive", f"file={payload_iso},media=cdrom,readonly=on",
               "-drive", f"file={img},format={'qcow2' if img.endswith('.qcow2') else 'raw'},if=virtio,cache=writeback",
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
            if b"XP_ADD_OK" in buf:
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
            sys.exit("copy failed - see log above")
        print(f"\n[OK] payload copied into {img} ({time.time() - t0:.0f}s)")
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
