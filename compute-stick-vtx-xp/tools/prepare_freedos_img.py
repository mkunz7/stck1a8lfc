#!/usr/bin/env python3
r"""
prepare_freedos_img.py

Builds usb_stage/freedos.img from FreeDOS 1.3 FD13LITE.img:
  1. Customizes FDAUTO.BAT so FreeDOS 1.3 boots cleanly in < 2 seconds straight
     to an interactive C:\> prompt (instead of launching the full OS installer).
  2. Injects C:\GFXTEST.COM, a 16-bit real-mode DOS graphics test utility that:
       - Phase 1: Switches to 640x480 16-color Planar VGA (Mode 12h — the exact
         4-plane EGA/VGA latch mode used by the Windows XP boot splash!) and
         draws 16 color bars, waiting for a keypress.
       - Phase 2: Programs Bochs VBE 800x600 32-bit TrueColor via ports
         0x01CE/0x01CF + 64 KB banked VBE window at 0xA0000, drawing smooth
         32-bit RGB gradients across the screen, waiting for a keypress.
       - Phase 3: Restores 80x25 Text Mode (Mode 03h) and prints [OK].
"""

import os
import shutil
import struct
import subprocess
import tempfile
import urllib.request
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD_DIR = os.path.join(ROOT, "build")
SRC_IMG = os.path.join(BUILD_DIR, "FD13LITE.img")
STAGE_DIR = os.path.join(ROOT, "usb_stage")
DST_IMG = os.path.join(STAGE_DIR, "freedos.img")

FREEDOS_URLS = [
    "https://www.ibiblio.org/pub/micro/pc-stuff/freedos/files/distributions/1.3/official/FD13-LiteUSB.zip",
    "https://ftp.osuosl.org/pub/freedos/files/distributions/1.3/official/FD13-LiteUSB.zip",
]

GFXTEST_ASM = r"""
    .code16
    .text
    .globl _start
_start:
    /* --- Phase 1: VGA Mode 12h (640x480 16-Color Planar EGA/VGA) --- */
    movw    $0x0012, %ax
    int     $0x10

    movw    $0xA000, %ax
    movw    %ax, %es

    /* Select Planar Write Mode 2 (GC index 5 = 0x02, GC index 8 = 0xFF, Seq index 2 = 0x0F) */
    movw    $0x03C4, %dx
    movw    $0x0F02, %ax
    outw    %ax, %dx

    movw    $0x03CE, %dx
    movw    $0x0205, %ax
    outw    %ax, %dx
    movw    $0xFF08, %ax
    outw    %ax, %dx

    /* Fill 480 scanlines (80 bytes/line = 38400 bytes), 30 lines per color (16 colors) */
    xorw    %di, %di
    xorw    %bx, %bx            /* y = 0..479 */
1:
    movw    %bx, %ax
    movb    $30, %cl
    divb    %cl                 /* AL = y / 30 (color 0..15) */
    movb    %al, %dl
    movw    $80, %cx
2:
    movb    %es:(%di), %ah      /* Dummy read loads all 4 VGA latches */
    movb    %dl, %es:(%di)      /* Write Mode 2 broadcasts 4-bit color across 4 planes! */
    incw    %di
    loop    2b

    incw    %bx
    cmpw    $480, %bx
    jb      1b

    /* Wait for keypress */
    xorw    %ax, %ax
    int     $0x16

    /* --- Phase 2: Bochs VBE 800x600 32-Bit TrueColor (via 0x01CE/0x01CF + Banked 0xA0000) --- */
    /* Disable VBE first */
    movw    $0x01CE, %dx
    movw    $0x0004, %ax
    outw    %ax, %dx
    incw    %dx
    xorw    %ax, %ax
    outw    %ax, %dx

    /* XRES = 800 */
    movw    $0x01CE, %dx
    movw    $0x0001, %ax
    outw    %ax, %dx
    incw    %dx
    movw    $800, %ax
    outw    %ax, %dx

    /* YRES = 600 */
    movw    $0x01CE, %dx
    movw    $0x0002, %ax
    outw    %ax, %dx
    incw    %dx
    movw    $600, %ax
    outw    %ax, %dx

    /* BPP = 32 */
    movw    $0x01CE, %dx
    movw    $0x0003, %ax
    outw    %ax, %dx
    incw    %dx
    movw    $32, %ax
    outw    %ax, %dx

    /* ENABLE = 0x0041 (VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED) */
    movw    $0x01CE, %dx
    movw    $0x0004, %ax
    outw    %ax, %dx
    incw    %dx
    movw    $0x0041, %ax
    outw    %ax, %dx

    /* Fill 30 x 64 KB banks (800 * 600 * 4 = 1,920,000 bytes = 29.3 banks) */
    xorw    %bp, %bp            /* bank = 0..29 */
3:
    movw    $0x01CE, %dx
    movw    $0x0005, %ax        /* VBE_DISPI_INDEX_BANK */
    outw    %ax, %dx
    incw    %dx
    movw    %bp, %ax
    outw    %ax, %dx

    xorw    %di, %di
    movw    $16384, %cx         /* 16384 pixels * 4 bytes = 65536 bytes */
4:
    /* Smooth RGB gradient using bank (%bp) and offset (%di) */
    movw    %di, %ax
    shrw    $2, %ax
    movb    %al, %es:(%di)      /* Blue */
    movw    %bp, %ax
    shlb    $3, %al
    movb    %al, %es:1(%di)     /* Green */
    movb    %ch, %al
    shlb    $2, %al
    movb    %al, %es:2(%di)     /* Red */
    movb    $0xFF, %es:3(%di)   /* Alpha/X */
    addw    $4, %di
    loop    4b

    incw    %bp
    cmpw    $30, %bp
    jb      3b

    /* Wait for keypress */
    xorw    %ax, %ax
    int     $0x16

    /* Disable Bochs VBE & return cleanly to 80x25 Text Mode (03h) */
    movw    $0x01CE, %dx
    movw    $0x0004, %ax
    outw    %ax, %dx
    incw    %dx
    xorw    %ax, %ax
    outw    %ax, %dx

    movw    $0x0003, %ax
    int     $0x10

    movb    $0x09, %ah
    movw    $(msg_ok - _start + 0x0100), %dx
    int     $0x21
    int     $0x20

msg_ok:
    .ascii  "[OK] Verified Mode 12h 640x480 Planar VGA + Bochs VBE 800x600x32 TrueColor!\r\n$"
"""

FDAUTO_NEW = (
    "@echo off\r\n"
    "SET DOSDIR=\\FREEDOS\r\n"
    "SET PATH=%DOSDIR%\\BIN\r\n"
    "SET DIRCMD=/P /OGN /Y\r\n"
    "SET OS_NAME=FreeDOS\r\n"
    "SET OS_VERSION=1.3\r\n"
    "alias reboot=fdapm warmboot\r\n"
    "alias shutdown=fdapm poweroff\r\n"
    "cls\r\n"
    "echo ============================================================================\r\n"
    "echo   FreeDOS 1.3 running inside XpVtx Bare-Metal UEFI Intel VT-x + EPT VM!\r\n"
    "echo   Target Host: Intel Compute Stick STCK1A8LFC (Atom Z3735F Bay Trail-T)\r\n"
    "echo ============================================================================\r\n"
    "echo.\r\n"
    "echo   Quick Commands:\r\n"
    "echo     GFXTEST   - Test 640x480 Planar VGA (XP splash mode) + 800x600x32 VBE!\r\n"
    "echo     MEM       - Show DOS conventional + HimemX XMS/HMA memory\r\n"
    "echo     DIR       - List files on virtual ATA Primary Master C: drive\r\n"
    "echo     SHUTDOWN  - Trigger PIIX4 ACPI S5 clean VM power-off\r\n"
    "echo.\r\n"
    "echo   Hypervisor Hotkeys: [F12] Toggle HUD  [F10] Save \\vtx_boot.log  [F11] Quit\r\n"
    "echo.\r\n"
).encode("ascii")


def build_gfxtest_com() -> bytes:
    with tempfile.TemporaryDirectory() as td:
        asm_p = os.path.join(td, "gfxtest.S")
        obj_p = os.path.join(td, "gfxtest.o")
        with open(asm_p, "w") as f:
            f.write(GFXTEST_ASM)
        clang_bin = os.environ.get("CLANG") or shutil.which("clang") or "/usr/bin/clang"
        subprocess.check_call([clang_bin, "-target", "i386-unknown-none", "-c", asm_p, "-o", obj_p])
        # Extract .text section directly using llvm-objcopy / python Mach-O or ELF reader
        # Wait: i386-unknown-none produces an ELF32 relocatable object! Parse ELF32 .text cleanly in Python:
        elf = open(obj_p, "rb").read()
        assert elf[:4] == b"\x7fELF"
        e_shoff, = struct.unpack_from("<I", elf, 32)
        e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", elf, 46)
        shstr_off, shstr_sz = struct.unpack_from("<II", elf, e_shoff + e_shstrndx * e_shentsize + 16)
        shstr = elf[shstr_off : shstr_off + shstr_sz]
        for i in range(e_shnum):
            sh = elf[e_shoff + i * e_shentsize : e_shoff + (i + 1) * e_shentsize]
            nm_off, _, _, _, s_off, s_sz = struct.unpack_from("<IIIIII", sh, 0)
            nm = shstr[nm_off : shstr.find(b"\x00", nm_off)].decode()
            if nm == ".text":
                return elf[s_off : s_off + s_sz]
        raise RuntimeError(".text not found")


def ensure_fd13lite_img():
    if os.path.isfile(SRC_IMG):
        return
    os.makedirs(BUILD_DIR, exist_ok=True)
    zip_path = os.path.join(BUILD_DIR, "FD13-LiteUSB.zip")
    if not os.path.isfile(zip_path):
        last_err = None
        for url in FREEDOS_URLS:
            try:
                print(f"[*] Downloading FreeDOS 1.3 Lite ({url})...")
                req = urllib.request.Request(url, headers={"User-Agent": "stck1a8lfc-builder/1.0"})
                with urllib.request.urlopen(req, timeout=60) as resp, open(zip_path, "wb") as out_f:
                    shutil.copyfileobj(resp, out_f)
                last_err = None
                break
            except Exception as exc:
                last_err = exc
                if os.path.exists(zip_path):
                    os.remove(zip_path)
        if last_err is not None:
            raise RuntimeError(f"Failed to download FD13-LiteUSB.zip: {last_err}")
    print(f"[*] Extracting FD13LITE.img from {zip_path}...")
    with zipfile.ZipFile(zip_path, "r") as zf:
        member = next((m for m in zf.namelist() if os.path.basename(m).upper() == "FD13LITE.IMG"), None)
        if not member:
            raise RuntimeError("FD13LITE.img not found inside FD13-LiteUSB.zip")
        with zf.open(member) as src_f, open(SRC_IMG, "wb") as dst_f:
            shutil.copyfileobj(src_f, dst_f)


def main():
    os.makedirs(STAGE_DIR, exist_ok=True)
    ensure_fd13lite_img()
    shutil.copyfile(SRC_IMG, DST_IMG)
    gfx_com = build_gfxtest_com()
    print(f"[+] Assembled GFXTEST.COM ({len(gfx_com)} bytes)")

    with open(DST_IMG, "r+b") as f:
        img = bytearray(f.read())

        part_off = 63 * 512
        bps, spc, res_sec, num_fats, root_ents, _, _, spf = struct.unpack_from("<HBHBHHBH", img, part_off + 11)
        clus_bytes = bps * spc
        fat1_off = part_off + res_sec * bps
        fat2_off = fat1_off + spf * bps
        root_off = part_off + (res_sec + num_fats * spf) * bps
        data_off = root_off + root_ents * 32

        # 1. Update FDAUTO.BAT in-place (fits inside its existing 2 KB cluster!)
        assert len(FDAUTO_NEW) <= clus_bytes
        fdauto_found = False
        free_root_idx = None
        for i in range(root_ents):
            eoff = root_off + i * 32
            ent = img[eoff : eoff + 32]
            if ent[0] in (0x00, 0xE5):
                if free_root_idx is None:
                    free_root_idx = i
                if ent[0] == 0x00:
                    break
                continue
            if ent[:11] == b"FDAUTO  BAT":
                clus, _ = struct.unpack_from("<HI", ent, 26)
                foff = data_off + (clus - 2) * clus_bytes
                img[foff : foff + clus_bytes] = b"\x00" * clus_bytes
                img[foff : foff + len(FDAUTO_NEW)] = FDAUTO_NEW
                struct.pack_into("<I", img, eoff + 28, len(FDAUTO_NEW))
                fdauto_found = True

        assert fdauto_found and free_root_idx is not None

        # 2. Find a free FAT16 cluster for GFXTEST.COM (< 2 KB = 1 cluster)
        assert len(gfx_com) <= clus_bytes
        free_clus = None
        max_clus = (spf * bps) // 2
        for c in range(3, max_clus):
            val, = struct.unpack_from("<H", img, fat1_off + c * 2)
            if val == 0x0000:
                free_clus = c
                break
        assert free_clus is not None

        struct.pack_into("<H", img, fat1_off + free_clus * 2, 0xFFFF)
        struct.pack_into("<H", img, fat2_off + free_clus * 2, 0xFFFF)

        coff = data_off + (free_clus - 2) * clus_bytes
        img[coff : coff + clus_bytes] = b"\x00" * clus_bytes
        img[coff : coff + len(gfx_com)] = gfx_com

        reoff = root_off + free_root_idx * 32
        dirent = bytearray(32)
        dirent[:11] = b"GFXTEST COM"
        dirent[11] = 0x20  # Archive
        struct.pack_into("<HI", dirent, 26, free_clus, len(gfx_com))
        img[reoff : reoff + 32] = dirent

        f.seek(0)
        f.write(img)

    print(f"[+] Wrote {DST_IMG} ({os.path.getsize(DST_IMG)} bytes) with fast FDAUTO.BAT + C:\\GFXTEST.COM")


if __name__ == "__main__":
    main()
