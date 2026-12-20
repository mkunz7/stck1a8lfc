#!/usr/bin/env python3
r"""
test_dualboot_ovmf_kvm.py — End-to-End 1 GB RAM Dual-Boot OVMF + KVM Verification Suite

Sanitized, self-contained version of the remote x86_64 KVM test suite used to
validate the shared FAT32 Dual-Boot USB image before booting on the physical
1 GB Intel Compute Stick STCK1A8LFC:

  * Test A — Option [1] XpLinux (EFI-Stub Micro-Linux + KVM Appliance):
      - Boots \EFI\BOOT\BOOTX64.EFI -> selects Option [1] (\EFI\LINUX\XPLINUX.EFI)
      - Loop-mounts \EFI\LINUX\xplinux.sqfs (0 MB tmpfs copy) + zram0 + swap
      - Probes ALSA 80000us/20000us playback on virtual AC'97 sound card
      - Connects over Dropbear SSH (127.0.0.1:<port> -> :22) to inspect live
        /mnt/usb/xplinux_audio.log and /mnt/usb/xplinux_qemu.log
      - Captures QMP framebuffer screenshot of xp_fb_viewer + status HUD
      - Sends F11 to verify graceful ACPI shutdown + swap teardown

  * Test B — Option [2] XpVtx.efi (Bare-Metal UEFI VT-x + EPT Hypervisor):
      - Boots the EXACT SAME dual-boot USB image, presses '2' in the 2s boot menu
        to launch \EFI\XPVTX\XpVtx.efi under nested Intel VT-x + EPT
      - Exercises XHCI USB keyboard/mouse/tablet input + 1080p GOP delta blitter
      - Sends F10 (\vtx_boot.log flush) + F11 (EfiResetShutdown) and inspects log

Requirements:
  - x86_64 Linux host with /dev/kvm (and kvm_intel nested=1 if running Test B)
  - Packages: qemu-system-x86, ovmf, dosfstools, mtools (or root loop-mount), sfdisk, openssh-client
"""
import argparse
import json
import os
import pty
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
LNX_DIR = os.path.dirname(SCRIPT_DIR)
REPO_ROOT = os.path.dirname(LNX_DIR)
VTX_DIR = os.path.join(REPO_ROOT, "compute-stick-vtx-xp")


def find_ovmf():
    code_candidates = [
        "/usr/share/OVMF/OVMF_CODE_4M.fd",
        "/usr/share/OVMF/OVMF_CODE.fd",
        "/usr/share/edk2/ovmf/OVMF_CODE.fd",
        "/usr/share/edk2-ovmf/x64/OVMF_CODE.4m.fd",
        "/usr/share/edk2-ovmf/x64/OVMF_CODE.fd",
        "/usr/share/qemu/OVMF.fd",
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


def pick_free_tcp_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def ppm_to_png(ppm_path, png_path):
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
        raw_rows.append(0)
        raw_rows.extend(rgb[y * stride : (y + 1) * stride])

    def chunk(tag, body):
        crc = zlib.crc32(tag + body) & 0xFFFFFFFF
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw_rows), 6)) + chunk(b"IEND", b"")
    with open(png_path, "wb") as f:
        f.write(png)
    return w, h


def build_dualboot_usb_img(img_path, chooser_efi, xplinux_efi, xplinux_sqfs, xpvtx_efi, wifi_txt, guest_disk):
    extra_sz = sum(os.path.getsize(p) for p in (chooser_efi, xplinux_efi, xplinux_sqfs, xpvtx_efi, guest_disk))
    # Leave >= 320 MiB free on FAT32 so XpLinux can also test background \xpswap.bin loop-swap creation
    total_mb = (extra_sz // (1024 * 1024)) + 360
    part_offset = 1048576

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

    if shutil.which("mmd") and shutil.which("mcopy"):
        img_part = f"{img_path}@@{part_offset}"
        total_sectors = ((total_mb * 1024 * 1024) - part_offset) // 512
        mkfs_vfat = shutil.which("mkfs.vfat") or "/sbin/mkfs.vfat"
        subprocess.run(
            [mkfs_vfat, "-F", "32", "-n", "XPVTX", "--offset=2048", img_path, str(total_sectors // 2)],
            stdout=subprocess.DEVNULL,
            check=True,
        )
        subprocess.run(["mmd", "-i", img_part, "::/EFI", "::/EFI/BOOT", "::/EFI/LINUX", "::/EFI/XPVTX"], check=True)
        subprocess.run(["mcopy", "-i", img_part, chooser_efi, "::/EFI/BOOT/BOOTX64.EFI"], check=True)
        subprocess.run(["mcopy", "-i", img_part, xplinux_efi, "::/EFI/LINUX/XPLINUX.EFI"], check=True)
        subprocess.run(["mcopy", "-i", img_part, xplinux_sqfs, "::/EFI/LINUX/xplinux.sqfs"], check=True)
        subprocess.run(["mcopy", "-i", img_part, xpvtx_efi, "::/EFI/XPVTX/XpVtx.efi"], check=True)
        subprocess.run(["mcopy", "-i", img_part, wifi_txt, "::/wifi.txt"], check=True)
        # XpLinux mounts /mnt/usb/winxp.img; XpVtx checks winxp.img then freedos.img
        subprocess.run(["mcopy", "-i", img_part, guest_disk, "::/winxp.img"], check=True)
    else:
        if os.geteuid() != 0:
            sys.exit("ERROR: Install 'mtools' + 'dosfstools' for rootless FAT32 creation, or run with sudo.")
        mnt = tempfile.mkdtemp(prefix="xplinux_mnt_")
        loop = subprocess.check_output(["losetup", "--find", "--show", "-P", img_path], text=True).strip()
        try:
            subprocess.run(["mkfs.vfat", "-F", "32", "-n", "XPVTX", f"{loop}p1"], stdout=subprocess.DEVNULL, check=True)
            subprocess.run(["mount", f"{loop}p1", mnt], check=True)
            try:
                for sub in (("EFI", "BOOT"), ("EFI", "LINUX"), ("EFI", "XPVTX")):
                    os.makedirs(os.path.join(mnt, *sub), exist_ok=True)
                shutil.copyfile(chooser_efi, os.path.join(mnt, "EFI", "BOOT", "BOOTX64.EFI"))
                shutil.copyfile(xplinux_efi, os.path.join(mnt, "EFI", "LINUX", "XPLINUX.EFI"))
                shutil.copyfile(xplinux_sqfs, os.path.join(mnt, "EFI", "LINUX", "xplinux.sqfs"))
                shutil.copyfile(xpvtx_efi, os.path.join(mnt, "EFI", "XPVTX", "XpVtx.efi"))
                shutil.copyfile(wifi_txt, os.path.join(mnt, "wifi.txt"))
                shutil.copyfile(guest_disk, os.path.join(mnt, "winxp.img"))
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
        self.fp.readline()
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


def ssh_inspect_xplinux(port, ssh_pass="xp"):
    pid, fd = pty.fork()
    if pid == 0:
        os.execvp(
            "ssh",
            [
                "ssh",
                "-o", "StrictHostKeyChecking=no",
                "-o", "UserKnownHostsFile=/dev/null",
                "-o", "ConnectTimeout=2",
                "-p", str(port),
                "root@127.0.0.1",
                "echo ===AUDIO_LOG===; cat /mnt/usb/xplinux_audio.log 2>/dev/null; "
                "echo ===STATUS_HUD===; cat /run/appliance_status.txt 2>/dev/null; "
                "echo ===QEMU_LOG===; cat /mnt/usb/xplinux_qemu.log 2>/dev/null; echo ===DONE===",
            ],
        )
    outb = b""
    sent_pw = False
    t0 = time.time()
    while time.time() - t0 < 6.0:
        r, _, _ = select.select([fd], [], [], 0.2)
        if r:
            try:
                chunk = os.read(fd, 4096)
            except OSError:
                break
            if not chunk:
                break
            outb += chunk
            if not sent_pw and b"password:" in outb.lower():
                os.write(fd, (ssh_pass + "\n").encode())
                sent_pw = True
            if b"===DONE===" in outb:
                break
    try:
        os.close(fd)
    except OSError:
        pass
    os.waitpid(pid, 0)
    return outb.decode("utf-8", errors="replace")


def main():
    ap = argparse.ArgumentParser(description="End-to-end 1 GB RAM OVMF + KVM verification for Dual-Boot XpLinux + XpVtx")
    ap.add_argument("--disk", default="", help="Path to winxp.img (or pass --auto-freedos for a quick 32 MB smoke test)")
    ap.add_argument("--auto-freedos", action="store_true", help="Auto-build 32 MB FreeDOS image if winxp.img is absent")
    ap.add_argument("--skip-xpvtx", action="store_true", help="Skip Test B (nested VT-x XpVtx.efi) on hosts without nested=1")
    ap.add_argument("--out-dir", default=os.path.join(LNX_DIR, "build", "dualboot_test_out"), help="Directory for test screenshots & logs")
    args = ap.parse_args()

    chooser_efi = os.path.join(LNX_DIR, "build", "BOOTX64.EFI")
    xplinux_efi = os.path.join(LNX_DIR, "build", "XPLINUX.EFI")
    xplinux_sqfs = os.path.join(LNX_DIR, "build", "xplinux.sqfs")
    xpvtx_efi = os.path.join(VTX_DIR, "build", "XpVtx.efi")
    wifi_txt = os.path.join(LNX_DIR, "wifi.txt")

    for req in (chooser_efi, xplinux_efi, xplinux_sqfs, xpvtx_efi):
        if not os.path.isfile(req):
            sys.exit(f"ERROR: Missing {req} — run ./build_xp_projects.sh from the repo root first.")

    guest_disk = args.disk
    if not guest_disk:
        cand_xp = os.path.join(VTX_DIR, "usb_stage", "winxp.img")
        cand_fd = os.path.join(VTX_DIR, "usb_stage", "freedos.img")
        if os.path.isfile(cand_xp) and not args.auto_freedos:
            guest_disk = cand_xp
        elif os.path.isfile(cand_fd):
            guest_disk = cand_fd
        elif args.auto_freedos:
            subprocess.run([sys.executable, os.path.join(VTX_DIR, "tools", "prepare_freedos_img.py")], check=True)
            guest_disk = cand_fd
        else:
            sys.exit("ERROR: Pass --disk /path/to/winxp.img or --auto-freedos.")

    if not os.path.exists("/dev/kvm"):
        sys.exit("ERROR: /dev/kvm not available (requires an x86_64 Linux KVM host).")

    ovmf_code, ovmf_vars = find_ovmf()
    if not ovmf_code:
        sys.exit("ERROR: Could not find 64-bit OVMF_CODE.fd (sudo apt install ovmf).")

    os.makedirs(args.out_dir, exist_ok=True)
    usb_img = os.path.join(args.out_dir, "dualboot_usb.img")
    print(f"[*] Building dual-boot FAT32 virtual USB image ({usb_img})...")
    build_dualboot_usb_img(usb_img, chooser_efi, xplinux_efi, xplinux_sqfs, xpvtx_efi, wifi_txt, guest_disk)

    # ================= TEST A: Option [1] XpLinux + ALSA AC97 + Dropbear SSH =================
    print("\n=== [Test A] Option [1] XpLinux (1024 MiB RAM, ALSA 80ms/20ms probe, SSH telemetry, F11 shutdown) ===")
    ssh_port = pick_free_tcp_port()
    q1_sock = os.path.join(tempfile.gettempdir(), f"qmp_xplinux_{os.getpid()}.sock")
    if os.path.exists(q1_sock):
        os.remove(q1_sock)

    cmd_a = [
        "qemu-system-x86_64", "-M", "q35", "-enable-kvm", "-cpu", "host", "-smp", "1", "-m", "1024M",
        "-drive", f"if=pflash,format=raw,readonly=on,file={ovmf_code}",
    ]
    if ovmf_vars:
        v_a = os.path.join(args.out_dir, "OVMF_VARS_A.fd")
        shutil.copyfile(ovmf_vars, v_a)
        cmd_a += ["-drive", f"if=pflash,format=raw,file={v_a}"]
    cmd_a += [
        "-drive", f"file={usb_img},format=raw,if=virtio",
        "-audiodev", "none,id=ha0", "-device", "AC97,audiodev=ha0",
        "-netdev", f"user,id=hn0,hostfwd=tcp:127.0.0.1:{ssh_port}-:22",
        "-device", "virtio-net-pci,netdev=hn0,romfile=",
        "-vga", "std", "-display", "none",
        "-qmp", f"unix:{q1_sock},server=on,wait=off",
    ]

    p1 = subprocess.Popen(cmd_a)
    q1 = None
    try:
        q1 = QmpSession(q1_sock)
        time.sleep(1.2)
        q1.call("send-key", {"keys": [{"type": "qcode", "data": "1"}]})
        time.sleep(12.0)

        for _ in range(8):
            telemetry = ssh_inspect_xplinux(ssh_port)
            if "===AUDIO_LOG===" in telemetry:
                print(telemetry.split("===AUDIO_LOG===", 1)[1].split("===DONE===")[0].strip())
                break
            time.sleep(1.5)

        ppm_a = os.path.join(args.out_dir, "test_a_xplinux.ppm")
        png_a = os.path.join(args.out_dir, "test_a_xplinux.png")
        q1.call("screendump", {"filename": ppm_a})
        w, h = ppm_to_png(ppm_a, png_a)
        os.remove(ppm_a)
        print(f"[+] Captured XpLinux screenshot: {png_a} ({w}x{h})")

        print("[*] Sending F11 to trigger graceful XpLinux ACPI shutdown & swap detach...")
        q1.call("send-key", {"keys": [{"type": "qcode", "data": "f11"}]})
        for _ in range(20):
            if p1.poll() is not None:
                print("[+] XpLinux powered off cleanly!")
                break
            time.sleep(0.5)
    finally:
        if q1:
            q1.close()
        if p1.poll() is None:
            p1.terminate()
            p1.wait()
        if os.path.exists(q1_sock):
            os.remove(q1_sock)

    # ================= TEST B: Option [2] XpVtx.efi + XHCI HID + 1080p GOP =================
    if not args.skip_xpvtx:
        print("\n=== [Test B] Option [2] XpVtx.efi (same USB image, press '2' in Dual-Boot Selector, Nested VT-x) ===")
        q2_sock = os.path.join(tempfile.gettempdir(), f"qmp_xpvtx_dual_{os.getpid()}.sock")
        if os.path.exists(q2_sock):
            os.remove(q2_sock)

        cmd_b = [
            "qemu-system-x86_64", "-M", "q35", "-enable-kvm", "-cpu", "host", "-smp", "1", "-m", "1024M",
            "-drive", f"if=pflash,format=raw,readonly=on,file={ovmf_code}",
        ]
        if ovmf_vars:
            v_b = os.path.join(args.out_dir, "OVMF_VARS_B.fd")
            shutil.copyfile(ovmf_vars, v_b)
            cmd_b += ["-drive", f"if=pflash,format=raw,file={v_b}"]
        cmd_b += [
            "-drive", f"file={usb_img},format=raw,if=virtio",
            "-device", "qemu-xhci", "-device", "usb-kbd", "-device", "usb-mouse", "-device", "usb-tablet",
            "-vga", "std", "-net", "none", "-display", "none",
            "-qmp", f"unix:{q2_sock},server=on,wait=off",
        ]

        p2 = subprocess.Popen(cmd_b)
        q2 = None
        try:
            q2 = QmpSession(q2_sock)
            for _ in range(5):
                time.sleep(0.45)
                q2.call("send-key", {"keys": [{"type": "qcode", "data": "2"}]})
            time.sleep(16.0)
            q2.call("input-send-event", {"events": [{"type": "rel", "data": {"axis": "x", "value": 25}}]})

            ppm_b = os.path.join(args.out_dir, "test_b_xpvtx.ppm")
            png_b = os.path.join(args.out_dir, "test_b_xpvtx.png")
            q2.call("screendump", {"filename": ppm_b})
            w, h = ppm_to_png(ppm_b, png_b)
            os.remove(ppm_b)
            print(f"[+] Captured XpVtx screenshot: {png_b} ({w}x{h})")

            q2.call("send-key", {"keys": [{"type": "qcode", "data": "f10"}]})
            time.sleep(0.6)
            q2.call("send-key", {"keys": [{"type": "qcode", "data": "f11"}]})
            try:
                p2.wait(timeout=8)
            except subprocess.TimeoutExpired:
                p2.terminate()
                p2.wait()
        finally:
            if q2:
                q2.close()
            if p2.poll() is None:
                p2.kill()
                p2.wait()
            if os.path.exists(q2_sock):
                os.remove(q2_sock)

        boot_log = os.path.join(args.out_dir, "vtx_boot.log")
        if extract_file_from_fat32(usb_img, "vtx_boot.log", boot_log):
            print(f"=== Extracted \\vtx_boot.log ({boot_log}) ===")
            with open(boot_log, "r", errors="replace") as f:
                for ln in f:
                    if any(k in ln for k in ("XpVtx", "GOP:", "Input:", "Exit Stats")):
                        print(" ", ln.strip())

    os.remove(usb_img)
    print(f"\n[+] Dual-Boot verification complete. Artifacts saved in: {args.out_dir}")


if __name__ == "__main__":
    main()
