#!/usr/bin/env python3
"""Extract the genuine 8x16 VGA BIOS font directly from vgabios-stdvga.bin!"""
import sys

def main():
    vga = open("/opt/homebrew/share/qemu/vgabios-stdvga.bin", "rb").read()
    # Standard IBM 8x16 glyph for 'A' (0x41) starts with 0x00,0x00,0x10,0x38,0x6C,0xC6,0xC6,0xFE,0xC6,0xC6,0xC6,0xC6
    # or 0x00,0x00,0x30,0x78,0xCC,0xCC,0xCC,0xFC,0xCC,0xCC,0xCC,0xCC,0x00,0x00,0x00,0x00
    patterns = [
        bytes([0x00,0x00,0x30,0x78,0xCC,0xCC,0xCC,0xFC,0xCC,0xCC,0xCC,0xCC,0x00,0x00]),
        bytes([0x00,0x00,0x10,0x38,0x6C,0xC6,0xC6,0xFE,0xC6,0xC6,0xC6,0xC6,0x00,0x00]),
    ]
    font_off = -1
    for pat in patterns:
        idx = vga.find(pat)
        if idx != -1 and idx >= 0x41 * 16:
            cand = idx - 0x41 * 16
            if cand + 4096 <= len(vga):
                font_off = cand
                break
    if font_off == -1:
        raise RuntimeError("Could not locate 8x16 font in vgabios-stdvga.bin")
    font = vga[font_off:font_off + 4096]
    lines = [
        "/* Genuine 256x16 VGA CP437 8x16 bitmap font extracted from vgabios-stdvga.bin */",
        "#pragma once",
        "#include <stdint.h>",
        "static const uint8_t gVgaFont8x16[4096] = {",
    ]
    for i in range(0, 4096, 16):
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in font[i:i+16]) + ",")
    lines.append("};\n")
    open(sys.argv[1], "w").write("\n".join(lines))
    print(f"Extracted 4096-byte 8x16 VGA font from offset {hex(font_off)} -> {sys.argv[1]}")

if __name__ == "__main__":
    main()
