#!/usr/bin/env python3
"""
automate_winxp_setup_qmp.py — QMP Automation Helper for Windows XP SP3 Pre-Install

Combines the three QMP automation helpers used during headless Windows XP image
preparation (drive_xp_phase1.py, wait_gui_dialog.py, wait_xp_reboot_oobe.py):
  - phase1   : Reads live 80x25 VGA text RAM at GPA 0xB8000 via QMP `pmemsave`
               and drives Text-Mode Setup (ENTER -> F8 EULA -> ENTER partition ->
               Quick NTFS format -> File copy progress -> ENTER reboot).
  - wait-gui : Polls QMP `screendump` during GUI-Mode "Installing Devices" until
               the Win32 wizard dialog (#ECE9D8) appears ("Regional Options").
  - wait-oobe: Monitors the remainder of GUI Setup across the automatic reboot
               into First Boot / OOBE.

Usage:
  # Terminal 1: Launch QEMU with QMP enabled
  ./tools/preinstall_winxp_qemu.sh /path/to/winxp_sp3.iso --qmp /tmp/qmp_xp_preinstall.sock

  # Terminal 2: Automate Text-Mode Phase 1 + wait for GUI wizard dialog
  python3 ./tools/automate_winxp_setup_qmp.py --qmp /tmp/qmp_xp_preinstall.sock --stage phase1
  python3 ./tools/automate_winxp_setup_qmp.py --qmp /tmp/qmp_xp_preinstall.sock --stage wait-gui
"""
import argparse
import json
import os
import socket
import struct
import sys
import tempfile
import time
import zlib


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
    return w, h, rgb


def read_ppm(ppm_path):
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
    return w, h, data[idx:]


class QmpClient:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.connect(path)
        self.buf = b""
        self._read_msg()
        self.cmd("qmp_capabilities")

    def _read_msg(self):
        while b"\n" not in self.buf:
            chunk = self.s.recv(8192)
            if not chunk:
                raise RuntimeError("QMP connection closed")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line.decode())

    def cmd(self, execute, arguments=None):
        req = {"execute": execute}
        if arguments is not None:
            req["arguments"] = arguments
        self.s.sendall(json.dumps(req).encode() + b"\n")
        while True:
            msg = self._read_msg()
            if "return" in msg or "error" in msg:
                return msg

    def send_key(self, key):
        self.cmd("send-key", {"keys": [{"type": "qcode", "data": key}]})

    def read_text_screen(self, tmp_bin):
        self.cmd("pmemsave", {"val": 0xB8000, "size": 8000, "filename": tmp_bin})
        with open(tmp_bin, "rb") as f:
            raw = f.read()
        lines = []
        for row in range(50):
            chars = []
            for col in range(80):
                off = (row * 80 + col) * 2
                ch = raw[off] if off < len(raw) else 32
                chars.append(chr(ch) if 32 <= ch < 127 else " ")
            lines.append("".join(chars).rstrip())
        return "\n".join(lines)

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def run_phase1(q, out_dir):
    tmp_bin = os.path.join(out_dir, "xp_b8000.bin")
    sent_welcome = sent_eula = sent_part = sent_format = sent_reboot = saw_copying = False
    last_status = ""
    t0 = time.time()

    while time.time() - t0 < 900:
        scr = q.read_text_screen(tmp_bin)
        non_empty = [ln.strip() for ln in scr.splitlines() if ln.strip()]
        summary = " | ".join(non_empty[-3:]) if non_empty else "(graphics / blank)"
        if summary != last_status:
            print(f"[{int(time.time() - t0):3d}s] {summary}", flush=True)
            last_status = summary

        low = scr.lower()
        if not sent_welcome and "to set up windows xp now, press enter" in low:
            print(">>> Pressing ENTER at Welcome to Setup", flush=True)
            q.send_key("ret")
            sent_welcome = True
        elif not sent_eula and ("f8=i agree" in low or "licensing agreement" in low):
            print(">>> Pressing F8 to accept Licensing Agreement", flush=True)
            q.send_key("f8")
            sent_eula = True
        elif sent_eula and not sent_part and "unpartitioned space" in low:
            print(">>> Pressing ENTER to install on Unpartitioned space", flush=True)
            q.send_key("ret")
            sent_part = True
        elif sent_part and not sent_format and "ntfs file system (quick)" in low:
            print(">>> Selecting NTFS (Quick) format and pressing ENTER", flush=True)
            q.send_key("ret")
            sent_format = True
        elif "setup is copying files" in low or "please wait while setup copies files" in low:
            saw_copying = True
        elif saw_copying and not sent_reboot and ("enter=restart" in low or "will reboot in" in low):
            print(">>> Phase 1 file copy complete — pressing ENTER to reboot into C:", flush=True)
            q.send_key("ret")
            sent_reboot = True
        elif saw_copying and ("booting from hard disk" in low or (sent_reboot and not non_empty)):
            print(">>> Rebooted from Hard Disk into Windows XP GUI-Mode Setup!", flush=True)
            if os.path.exists(tmp_bin):
                os.remove(tmp_bin)
            return 0
        time.sleep(2.0)

    print("Timeout waiting for Phase 1!", file=sys.stderr)
    return 1


def run_wait_gui(q, out_dir):
    ppm = os.path.join(out_dir, "xp_wizard_check.ppm")
    png = os.path.join(out_dir, "xp_wizard_1.png")
    t0 = time.time()
    while time.time() - t0 < 900:
        q.cmd("screendump", {"filename": ppm})
        w, h, rgb = read_ppm(ppm)
        cx0, cx1 = int(w * 0.35), int(w * 0.65)
        cy0, cy1 = int(h * 0.30), int(h * 0.65)
        beige = total = 0
        for y in range(cy0, cy1, 4):
            for x in range(cx0, cx1, 4):
                off = (y * w + x) * 3
                r, g, b = rgb[off], rgb[off + 1], rgb[off + 2]
                total += 1
                if r > 195 and g > 195 and b > 185 and abs(r - g) < 25:
                    beige += 1
        ratio = beige / max(total, 1)
        print(f"[{int(time.time() - t0):3d}s] screen={w}x{h} center_dialog_ratio={ratio:.2f}", flush=True)
        if ratio > 0.45:
            ppm_to_png(ppm, png)
            os.remove(ppm)
            print(f">>> Interactive GUI Setup Wizard dialog detected! Saved {png}", flush=True)
            return 0
        time.sleep(4.0)
    return 1


def run_wait_oobe(q, out_dir):
    ppm = os.path.join(out_dir, "xp_oobe_check.ppm")
    png = os.path.join(out_dir, "xp_post_reboot.png")
    saw_reboot = False
    post_reboot_ticks = 0
    t0 = time.time()
    while time.time() - t0 < 1200:
        q.cmd("screendump", {"filename": ppm})
        w, h, rgb = read_ppm(ppm)
        tl_off = (10 * w + 10) * 3
        tr, tg, tb = rgb[tl_off], rgb[tl_off + 1], rgb[tl_off + 2]
        cx0, cx1 = int(w * 0.30), int(w * 0.70)
        cy0, cy1 = int(h * 0.35), int(h * 0.65)
        beige = non_black = total = 0
        for y in range(cy0, cy1, 4):
            for x in range(cx0, cx1, 4):
                off = (y * w + x) * 3
                r, g, b = rgb[off], rgb[off + 1], rgb[off + 2]
                total += 1
                if r + g + b > 40:
                    non_black += 1
                if r > 195 and g > 195 and b > 185 and abs(r - g) < 25:
                    beige += 1
        beige_ratio = beige / max(total, 1)
        nb_ratio = non_black / max(total, 1)
        print(f"[{int(time.time() - t0):3d}s] {w}x{h} TL=({tr},{tg},{tb}) beige={beige_ratio:.2f} nb={nb_ratio:.2f} reboot={saw_reboot}", flush=True)
        if not saw_reboot:
            if beige_ratio > 0.45:
                ppm_to_png(ppm, png)
                os.remove(ppm)
                print(f">>> Wizard dialog appeared during GUI setup! Saved {png}", flush=True)
                return 0
            if (w, h) != (640, 480) or (tr < 10 and tg < 10 and tb < 20):
                print(">>> Detected reboot into First Boot!", flush=True)
                saw_reboot = True
        else:
            post_reboot_ticks += 1
            if post_reboot_ticks >= 4 and (beige_ratio > 0.15 or (tr + tg + tb > 60 and nb_ratio > 0.60)):
                time.sleep(3.0)
                q.cmd("screendump", {"filename": ppm})
                ppm_to_png(ppm, png)
                os.remove(ppm)
                print(f">>> Reached First Boot UI / OOBE! Saved {png}", flush=True)
                return 0
        time.sleep(5.0)
    return 1


def main():
    ap = argparse.ArgumentParser(description="Automate Windows XP SP3 QEMU installation stages over QMP")
    ap.add_argument("--qmp", default="/tmp/qmp_xp_preinstall.sock", help="QMP Unix socket path")
    ap.add_argument("--stage", choices=["phase1", "wait-gui", "wait-oobe", "phase1+gui"], default="phase1+gui")
    ap.add_argument("--out-dir", default=tempfile.gettempdir(), help="Directory for milestone PNG screenshots")
    args = ap.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)
    q = QmpClient(args.qmp)
    try:
        if args.stage == "phase1":
            return run_phase1(q, args.out_dir)
        elif args.stage == "wait-gui":
            return run_wait_gui(q, args.out_dir)
        elif args.stage == "wait-oobe":
            return run_wait_oobe(q, args.out_dir)
        elif args.stage == "phase1+gui":
            rc = run_phase1(q, args.out_dir)
            if rc != 0:
                return rc
            return run_wait_gui(q, args.out_dir)
    finally:
        q.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
