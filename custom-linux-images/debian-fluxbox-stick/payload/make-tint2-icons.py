#!/usr/bin/env python3
import math, os, struct, sys, zlib

out_dir = sys.argv[1] if len(sys.argv) > 1 else "/usr/local/share/tint2-icons"
os.makedirs(out_dir, exist_ok=True)

def save_png(path, w, h, rgba):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    raw = b"".join(b"\x00" + bytes(rgba[y * w * 4 : (y + 1) * w * 4]) for y in range(h))
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))

def make_canvas(w=24, h=24):
    return [0] * (w * h * 4)

def put_px(buf, w, h, x, y, r, g, b, a=255):
    if 0 <= x < w and 0 <= y < h:
        i = (y * w + x) * 4
        buf[i], buf[i+1], buf[i+2], buf[i+3] = r, g, b, a

def fill_rect(buf, w, h, x0, y0, x1, y1, col):
    for y in range(y0, y1 + 1):
        for x in range(x0, x1 + 1):
            put_px(buf, w, h, x, y, *col)

def fill_circle(buf, w, h, cx, cy, rad, col):
    for y in range(h):
        for x in range(w):
            d = math.hypot(x - cx, y - cy)
            if d <= rad + 0.35:
                a = int(col[3] * max(0.0, min(1.0, rad + 0.5 - d)))
                if a > 0:
                    put_px(buf, w, h, x, y, col[0], col[1], col[2], a)

# 1. Start icon: crisp 2x2 grid (MX/app-launcher style)
b = make_canvas()
c1 = (236, 239, 244, 255)
c2 = (137, 180, 250, 255)
fill_rect(b, 24, 24, 4, 4, 10, 10, c2)
fill_rect(b, 24, 24, 13, 4, 19, 10, c1)
fill_rect(b, 24, 24, 4, 13, 10, 19, c1)
fill_rect(b, 24, 24, 13, 13, 19, 19, c1)
save_png(os.path.join(out_dir, "start.png"), 24, 24, b)

# 2. Wi-Fi icon: 3 arcs + dot
b = make_canvas()
cw = (137, 180, 250, 255)
cx, cy = 11.5, 18.5
fill_circle(b, 24, 24, cx, cy, 1.8, cw)
for rad in (5.2, 8.8, 12.4):
    for y in range(24):
        for x in range(24):
            dx, dy = x - cx, y - cy
            if dy < -0.3 and abs(dx) <= -dy * 1.15:
                d = abs(math.hypot(dx, dy) - rad)
                if d <= 1.25:
                    a = int(255 * max(0.0, min(1.0, 1.35 - d)))
                    if a > 0:
                        put_px(b, 24, 24, x, y, cw[0], cw[1], cw[2], a)
save_png(os.path.join(out_dir, "wifi.png"), 24, 24, b)

# 3. Sound icon: speaker cone + 2 sound waves
b = make_canvas()
cs = (249, 226, 175, 255)
fill_rect(b, 24, 24, 3, 9, 6, 14, cs)
for x in range(7, 13):
    span = x - 5
    fill_rect(b, 24, 24, x, 11 - span, x, 12 + span, cs)
for rad in (4.5, 7.8):
    for y in range(24):
        for x in range(24):
            dx, dy = x - 12.0, y - 11.5
            if dx > 1.0 and abs(dy) <= dx * 1.05:
                d = abs(math.hypot(dx, dy) - rad)
                if d <= 1.1:
                    a = int(255 * max(0.0, min(1.0, 1.2 - d)))
                    if a > 0:
                        put_px(b, 24, 24, x, y, cs[0], cs[1], cs[2], a)
save_png(os.path.join(out_dir, "sound.png"), 24, 24, b)

# 4. Bluetooth icon: classic Nordic B rune
b = make_canvas()
cb = (116, 199, 236, 255)
def draw_seg(x0, y0, x1, y1, col, thick=1.1):
    steps = int(max(abs(x1 - x0), abs(y1 - y0), 1) * 4)
    for s in range(steps + 1):
        t = s / steps
        fx = x0 + (x1 - x0) * t
        fy = y0 + (y1 - y0) * t
        for iy in range(int(fy - thick - 1), int(fy + thick + 2)):
            for ix in range(int(fx - thick - 1), int(fx + thick + 2)):
                d = math.hypot(ix - fx, iy - fy)
                if d <= thick + 0.5:
                    a = int(col[3] * max(0.0, min(1.0, thick + 0.6 - d)))
                    if 0 <= ix < 24 and 0 <= iy < 24:
                        idx = (iy * 24 + ix) * 4
                        if a > b[idx + 3]:
                            b[idx], b[idx+1], b[idx+2], b[idx+3] = col[0], col[1], col[2], a

draw_seg(11.5, 3.0, 11.5, 20.0, cb, 1.0)
draw_seg(11.5, 3.0, 17.0, 7.5, cb, 0.95)
draw_seg(17.0, 7.5, 6.5, 16.0, cb, 0.95)
draw_seg(11.5, 20.0, 17.0, 15.5, cb, 0.95)
draw_seg(17.0, 15.5, 6.5, 7.0, cb, 0.95)
save_png(os.path.join(out_dir, "bluetooth.png"), 24, 24, b)
print("Generated icons in", out_dir)