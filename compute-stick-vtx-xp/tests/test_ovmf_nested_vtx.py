#!/usr/bin/env python3
r"""
test_ovmf_nested_vtx.py — Automated Nested VT-x + EPT OVMF Test Harness for XpVtx.efi

Sanitized, self-contained version of the remote x86_64 KVM test scripts
(run_nested_test.py, run_nested_90s.py, and the 250 Hz XHCI USB mouse sweep /
right-click tap verifier) used to develop and debug XpVtx.efi before flashing
the physical Intel Compute Stick STCK1A8LFC.

Requirements:
  - x86_64 Linux host with Intel VT-x nested virtualization enabled:
      cat /sys/module/kvm_intel/parameters/nested   # must be 'Y' or '1'
  - Packages: qemu-system-x86, ovmf, dosfstools, mtools (or root loop-mount), sfdisk

Examples:
  # Quick 30s nested-VT-x smoke test using auto-downloaded 32 MB FreeDOS 1.3 image:
  python3 tests/test_ovmf_nested_vtx.py --auto-freedos --duration 25

  # Full 1 GB Compute Stick simulation (16 MB LRU disk cache) with winxp.img:
  python3 tests/test_ovmf_nested_vtx.py --disk usb_stage/winxp.img --ram 1024 --duration 60

  # Fast 4.5 GB RAM-preload XP desktop boot + 250 Hz XHCI USB mouse right-click test:
  python3 tests/test_ovmf_nested_vtx.py --disk usb_stage/winxp.img --ram 4608 --duration 35 --test-mouse
"""
import argparse
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT_DIR = os.path.dirname(SCRIPT_DIR)


def find_ovmf():
    code_candidates = [
        "/usr/share/OVMF/OVMF_CODE_4M.fd",
        "/usr/share/OVMF/OVMF_CODE.fd",
        "/usr/share/edk2/ovmf/OVMF_CODE.fd",
        "/usr/share/edk2-ovmf/x64/OVMF_CODE.4m.fd",
        "/usr/share/edk2-ovmf/x64/OVMF_CODE.fd",
        "/usr/share/qemu/OVMF.fd",
        "/opt/homebrew/share/qemu/edk2-x86_64-code.fd",
    ]
    vars_candidates = [
        "/usr/share/OVMF/OVMF_VARS_4M.fd",
        "/usr/share/OVMF/OVMF_VARS.fd",
        "/usr/share/edk2/ovmf/OVMF_VARS.fd",
        "/usr/share/edk2-ovmf/x64/OVMF_VARS.4m.fd",
        "/usr/share/edk2-ovmf/x64/OVMF_VARS.fd",
    ]
    code = next((p for p in code_candidates if os.path.isfile(p)), None)
    vars_fd = next((p for p in vars_candidates if os.path.isfile(p)), None)
    return code, vars_fd


def ppm_to_png(ppm_path, png_path):
    """Pure-Python PPM (P6) -> PNG converter (zero ImageMagick/sips dependency)."""
    with open(ppm_path, "rb") as f:
        data = f.read()
    lines = []
    idx = 0
    while len(lines) < 3:
        nl = data.index(b"\n", idx)
        ln = data[idx:nl].strip()
        idx = nl + 1
        if not ln.startswith(b"#"):
            lines.append(ln)
    w, h = map(int, lines[1].split())
    rgb = data[idx : idx + w * h * 3]

    raw_rows = bytearray()
    stride = w * 3
    for y in range(h):
        raw_rows.append(0)  # PNG filter type 0 (None)
        raw_rows.extend(rgb[y * stride : (y + 1) * stride])

    def chunk(tag, body):
        crc = zlib.crc32(tag + body) & 0xFFFFFFFF
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw_rows), 6)) + chunk(b"IEND", b"")
    with open(png_path, "wb") as f:
        f.write(png)
    return w, h, rgb


def build_fat32_usb_disk(img_path, efi_bin, payload_name, payload_path):
    """Creates a single-partition MBR FAT32 disk image (rootless via mtools when available)."""
    payload_sz = os.path.getsize(payload_path)
    total_mb = max(64, (payload_sz // (1024 * 1024)) + 64)
    part_offset = 1048576  # 1 MiB (sector 2048)

    with open(img_path, "wb") as f:
        f.truncate(total_mb * 1024 * 1024)

    sfdisk = shutil.which("sfdisk") or "/sbin/sfdisk"
    subprocess.run(
        [sfdisk, img_path],
        input=b"label: dos\nstart=2048, type=c, bootable\n",
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=True,
    )

    if shutil.which("mformat") and shutil.which("mmd") and shutil.which("mcopy"):
        img_part = f"{img_path}@@{part_offset}"
        total_sectors = ((total_mb * 1024 * 1024) - part_offset) // 512
        mkfs_vfat = shutil.which("mkfs.vfat") or "/sbin/mkfs.vfat"
        if os.path.isfile(mkfs_vfat):
            subprocess.run(
                [mkfs_vfat, "-F", "32", "-n", "XPVTX", "--offset=2048", img_path, str(total_sectors // 2)],
                stdout=subprocess.DEVNULL,
                check=True,
            )
        else:
            subprocess.run(["mformat", "-i", img_part, "-F", "-v", "XPVTX", "::"], check=True)
        subprocess.run(["mmd", "-i", img_part, "::/EFI", "::/EFI/BOOT"], check=True)
        subprocess.run(["mcopy", "-i", img_part, efi_bin, "::/EFI/BOOT/BOOTX64.EFI"], check=True)
        subprocess.run(["mcopy", "-i", img_part, payload_path, f"::/{payload_name}"], check=True)
    else:
        if os.geteuid() != 0:
            sys.exit("ERROR: Install 'mtools' + 'dosfstools' for rootless FAT32 creation, or run with sudo.")
        mnt = tempfile.mkdtemp(prefix="xpvtx_mnt_")
        loop = subprocess.check_output(["losetup", "--find", "--show", "-P", img_path], text=True).strip()
        try:
            subprocess.run(["mkfs.vfat", "-F", "32", "-n", "XPVTX", f"{loop}p1"], stdout=subprocess.DEVNULL, check=True)
            subprocess.run(["mount", f"{loop}p1", mnt], check=True)
            try:
                os.makedirs(os.path.join(mnt, "EFI", "BOOT"), exist_ok=True)
                shutil.copyfile(efi_bin, os.path.join(mnt, "EFI", "BOOT", "BOOTX64.EFI"))
                shutil.copyfile(payload_path, os.path.join(mnt, payload_name))
                subprocess.run(["sync"], check=True)
            finally:
                subprocess.run(["umount", mnt], check=True)
        finally:
            subprocess.run(["losetup", "-d", loop], check=False)
            os.rmdir(mnt)


def extract_file_from_fat32(img_path, filename, dst_path):
    part_offset = 1048576
    if shutil.which("mcopy"):
        res = subprocess.run(
            ["mcopy", "-n", "-i", f"{img_path}@@{part_offset}", f"::/{filename}", dst_path],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        return res.returncode == 0 and os.path.isfile(dst_path)
    if os.geteuid() == 0:
        mnt = tempfile.mkdtemp(prefix="xpvtx_ro_")
        res = subprocess.run(["mount", "-o", f"ro,loop,offset={part_offset}", img_path, mnt])
        if res.returncode == 0:
            try:
                src = os.path.join(mnt, filename)
                if os.path.isfile(src):
                    shutil.copyfile(src, dst_path)
                    return True
            finally:
                subprocess.run(["umount", mnt], check=False)
                os.rmdir(mnt)
    return False


class QmpSession:
    def __init__(self, sock_path):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        for _ in range(30):
            try:
                self.sock.connect(sock_path)
                break
            except OSError:
                time.sleep(0.2)
        else:
            raise RuntimeError(f"Timed out waiting for QMP socket {sock_path}")
        self.fp = self.sock.makefile("r")
        self.fp.readline()  # QMP greeting
        self.call("qmp_capabilities")

    def call(self, execute, arguments=None):
        req = {"execute": execute}
        if arguments is not None:
            req["arguments"] = arguments
        self.sock.sendall((json.dumps(req) + "\n").encode())
        while True:
            line = self.fp.readline()
            if not line:
                return {}
            msg = json.loads(line)
            if "return" in msg or "error" in msg:
                return msg

    def close(self):
        try:
            self.fp.close()
            self.sock.close()
        except OSError:
            pass


def main():
    ap = argparse.ArgumentParser(description="Nested KVM + OVMF test harness for XpVtx.efi")
    ap.add_argument("--efi", default=os.path.join(ROOT_DIR, "build", "XpVtx.efi"), help="Path to XpVtx.efi / BOOTX64.EFI")
    ap.add_argument("--disk", default="", help="Path to winxp.img or freedos.img")
    ap.add_argument("--auto-freedos", action="store_true", help="Auto-build usb_stage/freedos.img if --disk is omitted")
    ap.add_argument("--ram", type=int, default=1024, help="OVMF VM RAM in MiB (1024 = Compute Stick LRU mode; 4608 = RAM-preload mode)")
    ap.add_argument("--duration", type=int, default=30, help="Boot observation duration in seconds")
    ap.add_argument("--interval", type=int, default=10, help="Screenshot interval in seconds")
    ap.add_argument("--test-mouse", action="store_true", help="Inject 250 Hz XHCI USB mouse sweep + 1 ms right-click tap at end of boot")
    ap.add_argument("--out-dir", default=os.path.join(ROOT_DIR, "build", "ovmf_test_out"), help="Output directory for PNGs & vtx_boot.log")
    args = ap.parse_args()

    if not os.path.isfile(args.efi):
        sys.exit(f"ERROR: Missing {args.efi} — run ./build_all.sh first.")

    disk_path = args.disk
    if not disk_path:
        cand_xp = os.path.join(ROOT_DIR, "usb_stage", "winxp.img")
        cand_fd = os.path.join(ROOT_DIR, "usb_stage", "freedos.img")
        if os.path.isfile(cand_xp) and not args.auto_freedos:
            disk_path = cand_xp
        elif os.path.isfile(cand_fd):
            disk_path = cand_fd
        elif args.auto_freedos:
            subprocess.run([sys.executable, os.path.join(ROOT_DIR, "tools", "prepare_freedos_img.py")], check=True)
            disk_path = cand_fd
        else:
            sys.exit("ERROR: Pass --disk /path/to/winxp.img or --auto-freedos.")

    payload_name = "winxp.img" if "xp" in os.path.basename(disk_path).lower() else "freedos.img"

    nested_param = "/sys/module/kvm_intel/parameters/nested"
    if not os.path.exists("/dev/kvm"):
        sys.exit("ERROR: /dev/kvm not available. XpVtx.efi requires an x86_64 Linux host with Intel VT-x KVM.")
    if os.path.isfile(nested_param):
        val = open(nested_param).read().strip().upper()
        if val not in ("Y", "1"):
            sys.exit("ERROR: kvm_intel nested VT-x is disabled. Enable with:\n  sudo modprobe -r kvm_intel && sudo modprobe kvm_intel nested=1")

    ovmf_code, ovmf_vars = find_ovmf()
    if not ovmf_code:
        sys.exit("ERROR: Could not locate 64-bit OVMF_CODE.fd (sudo apt install ovmf).")

    os.makedirs(args.out_dir, exist_ok=True)
    usb_img = os.path.join(args.out_dir, "usb_disk.img")
    print(f"[*] Building virtual FAT32 USB image ({usb_img}) with {os.path.basename(args.efi)} + {payload_name}...")
    build_fat32_usb_disk(usb_img, args.efi, payload_name, disk_path)

    qmp_sock = os.path.join(tempfile.gettempdir(), f"qmp_xpvtx_{os.getpid()}.sock")
    if os.path.exists(qmp_sock):
        os.remove(qmp_sock)

    cmd = [
        "qemu-system-x86_64",
        "-M", "q35",
        "-enable-kvm",
        "-cpu", "host",
        "-smp", "1",
        "-m", f"{args.ram}M",
        "-drive", f"if=pflash,format=raw,readonly=on,file={ovmf_code}",
    ]
    if ovmf_vars:
        local_vars = os.path.join(args.out_dir, "OVMF_VARS.fd")
        shutil.copyfile(ovmf_vars, local_vars)
        cmd += ["-drive", f"if=pflash,format=raw,file={local_vars}"]

    cmd += [
        "-drive", f"file={usb_img},format=raw,if=virtio,cache=unsafe",
        "-device", "qemu-xhci,id=xhci",
        "-device", "usb-kbd,bus=xhci.0",
        "-device", "usb-tablet,bus=xhci.0",
        "-device", "usb-mouse,bus=xhci.0",
        "-vga", "std",
        "-net", "none",
        "-display", "none",
        "-serial", f"file:{os.path.join(args.out_dir, 'ovmf_serial.log')}",
        "-qmp", f"unix:{qmp_sock},server=on,wait=off",
    ]

    print(f"[*] Launching Nested KVM + OVMF ({args.ram} MiB RAM, duration={args.duration}s)...")
    proc = subprocess.Popen(cmd)
    qmp = None
    try:
        qmp = QmpSession(qmp_sock)
        elapsed = 0
        step = max(2, args.interval)
        while elapsed < args.duration:
            wait_s = min(step, args.duration - elapsed)
            time.sleep(wait_s)
            elapsed += wait_s
            if proc.poll() is not None:
                print(f"[!] QEMU exited early at t={elapsed}s (code={proc.returncode})")
                break
            ppm = os.path.join(args.out_dir, f"snap_{elapsed:03d}s.ppm")
            png = os.path.join(args.out_dir, f"snap_{elapsed:03d}s.png")
            qmp.call("screendump", {"filename": ppm})
            w, h, _ = ppm_to_png(ppm, png)
            os.remove(ppm)
            print(f"[+] Captured {png} ({w}x{h})")

        if args.test_mouse and proc.poll() is None:
            print("[*] Injecting 60-packet 250 Hz XHCI USB mouse sweep + 1 ms right-click tap...")
            for i in range(60):
                val = 1000 + int((19000 * i) / 59)
                qmp.call("input-send-event", {"events": [
                    {"type": "abs", "data": {"axis": "x", "value": val}},
                    {"type": "abs", "data": {"axis": "y", "value": val}},
                ]})
                time.sleep(0.004)
            qmp.call("input-send-event", {"events": [{"type": "btn", "data": {"down": True, "button": "right"}}]})
            qmp.call("input-send-event", {"events": [{"type": "btn", "data": {"down": False, "button": "right"}}]})
            time.sleep(0.15)
            ppm = os.path.join(args.out_dir, "fast_click_150ms.ppm")
            png = os.path.join(args.out_dir, "fast_click_150ms.png")
            qmp.call("screendump", {"filename": ppm})
            w, h, rgb = ppm_to_png(ppm, png)
            os.remove(ppm)
            menu_px = 0
            for y in range(int(h * 0.40), int(h * 0.88)):
                for x in range(int(w * 0.40), int(w * 0.80)):
                    off = (y * w + x) * 3
                    r, g, b = rgb[off], rgb[off + 1], rgb[off + 2]
                    if 225 <= r <= 245 and 220 <= g <= 242 and 205 <= b <= 228:
                        menu_px += 1
            print(f"[+] Captured {png} ({w}x{h}, Win32 context-menu pixels detected: {menu_px})")

        if proc.poll() is None:
            print("[*] Sending F10 (flush \\vtx_boot.log) and F11 (EfiResetShutdown)...")
            qmp.call("send-key", {"keys": [{"type": "qcode", "data": "f10"}]})
            time.sleep(0.6)
            qmp.call("send-key", {"keys": [{"type": "qcode", "data": "f11"}]})
            try:
                proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                proc.terminate()
                proc.wait()
    finally:
        if qmp:
            qmp.close()
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        if os.path.exists(qmp_sock):
            os.remove(qmp_sock)

    boot_log = os.path.join(args.out_dir, "vtx_boot.log")
    if extract_file_from_fat32(usb_img, "vtx_boot.log", boot_log):
        print(f"\n=== Extracted \\vtx_boot.log ({boot_log}) ===")
        with open(boot_log, "r", errors="replace") as f:
            for ln in f:
                ln_s = ln.strip()
                if any(k in ln_s for k in ("XpVtx", "Preloaded", "LRU", "GOP:", "Input:", "Exit Stats", "SeaBIOS", "User pressed")):
                    print(" ", ln_s)
    else:
        print("[!] Note: vtx_boot.log was not found on usb_disk.img (install 'mtools' or run as root to extract).")

    os.remove(usb_img)
    print(f"[+] Test complete. Artifacts saved in: {args.out_dir}")


if __name__ == "__main__":
    main()
