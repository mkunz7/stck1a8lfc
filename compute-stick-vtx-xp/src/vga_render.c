/*
 * vga_render.c
 *
 * Software compositor for Legacy VGA & Bochs VBE -> 32-bit UEFI GOP Framebuffer:
 *   1. Bochs VBE Linear Framebuffer (8/15/16/24/32 bpp, e.g. 640x480..1920x1080)
 *   2. Standard VGA 80x25 16-color Text Mode (0xB8000 + CRTC cursor + CP437 font)
 *   3. Standard VGA Mode 12h/10h 4-Plane 16-Color Planar Graphics (640x480, XP Boot Logo!)
 *   4. Standard VGA Mode 13h 256-Color Graphics (320x200)
 *   5. Live 1-line Telemetry HUD Bar along top of display (16px tall)
 */

#include "../include/pc_machine.h"
#include "../include/vga_font8x16.h"

static inline uint32_t pack_pixel(uint8_t r, uint8_t g, uint8_t b, int is_rgbx) {
    return is_rgbx
        ? ((uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | 0xFF000000U)
        : ((uint32_t)b | ((uint32_t)g << 8) | ((uint32_t)r << 16) | 0xFF000000U);
}

static inline uint32_t dac_color(const VGA_STATE *v, uint8_t dac_idx, int is_rgbx) {
    uint8_t idx = dac_idx & v->DacMask;
    uint8_t r6 = v->DacPal[idx * 3 + 0] & 0x3FU;
    uint8_t g6 = v->DacPal[idx * 3 + 1] & 0x3FU;
    uint8_t b6 = v->DacPal[idx * 3 + 2] & 0x3FU;
    uint8_t r8 = (uint8_t)((r6 << 2) | (r6 >> 4));
    uint8_t g8 = (uint8_t)((g6 << 2) | (g6 >> 4));
    uint8_t b8 = (uint8_t)((b6 << 2) | (b6 >> 4));
    return pack_pixel(r8, g8, b8, is_rgbx);
}

static inline uint32_t attr_color16(const VGA_STATE *v, uint8_t color4, int is_rgbx) {
    uint8_t pal_reg = v->Attr[color4 & 0x0FU] & 0x3FU;
    uint8_t col_sel = v->Attr[0x14] & 0x0FU;
    uint8_t dac_idx;
    if (v->Attr[0x10] & 0x80U) {
        dac_idx = (uint8_t)((pal_reg & 0x0FU) | ((col_sel & 0x0FU) << 4));
    } else {
        dac_idx = (uint8_t)((pal_reg & 0x3FU) | ((col_sel & 0x0CU) << 4));
    }
    return dac_color(v, dac_idx, is_rgbx);
}

static void draw_hud_bar(uint32_t *fb, uint32_t fb_w, uint32_t fb_h, uint32_t pitch, int is_rgbx, const char *hud) {
    if (!hud || fb_h < 18) return;
    uint32_t bg = pack_pixel(0x12, 0x18, 0x26, is_rgbx);
    uint32_t fg = pack_pixel(0x7E, 0xF9, 0xB8, is_rgbx);
    uint32_t border = pack_pixel(0x2E, 0x40, 0x64, is_rgbx);

    for (uint32_t y = 0; y < 17; y++) {
        uint32_t *row = fb + y * pitch;
        uint32_t c = (y == 16) ? border : bg;
        for (uint32_t x = 0; x < fb_w; x++) row[x] = c;
    }

    uint32_t max_cols = (fb_w > 8) ? ((fb_w - 8) / 8) : 0;
    for (uint32_t i = 0; hud[i] && i < max_cols; i++) {
        uint8_t ch = (uint8_t)hud[i];
        const uint8_t *glyph = &gVgaFont8x16[(uint32_t)ch * 16U];
        uint32_t x0 = 4 + i * 8;
        for (uint32_t gy = 0; gy < 16; gy++) {
            uint8_t bits = glyph[gy];
            uint32_t *dst = fb + gy * pitch + x0;
            for (uint32_t gx = 0; gx < 8; gx++) {
                if (bits & (0x80U >> gx)) dst[gx] = fg;
            }
        }
    }
}

void pc_render_frame(
    PC_MACHINE *m,
    uint32_t   *fb_out,
    uint32_t    fb_w,
    uint32_t    fb_h,
    uint32_t    fb_pitch_pixels,
    int         is_rgbx,
    const char *hud_text
) {
    if (!m || !fb_out || fb_w == 0 || fb_h == 0) return;

    const VGA_STATE *v = &m->Vga;
    uint32_t top_y = hud_text ? 18U : 0U;
    uint32_t avail_h = (fb_h > top_y) ? (fb_h - top_y) : fb_h;

    uint32_t src_w = 640, src_h = 400;
    int mode_type = 0; /* 0=text, 1=vbe, 2=mode13h, 3=planar16 */

    if (v->VbeRegs[VBE_DISPI_INDEX_ENABLE] & VBE_DISPI_ENABLED) {
        src_w = v->VbeRegs[VBE_DISPI_INDEX_XRES];
        src_h = v->VbeRegs[VBE_DISPI_INDEX_YRES];
        if (src_w < 160 || src_w > 2048) src_w = 640;
        if (src_h < 120 || src_h > 1536) src_h = 480;
        mode_type = 1;
    } else if (!(v->Gc[6] & 0x01U)) {
        /* Text Mode (80x25 -> 640x400) */
        src_w = 640;
        src_h = 400;
        mode_type = 0;
    } else if ((v->Gc[5] & 0x40U) || (v->Seq[4] & 0x08U)) {
        /* 256-Color Mode 13h (320x200) */
        src_w = 320;
        src_h = 200;
        mode_type = 2;
    } else {
        /* Planar 16-Color Graphics (Mode 12h 640x480 or Mode 10h 640x350) */
        src_w = 640;
        uint32_t vde = (uint32_t)v->Crtc[0x12]
                     | (((uint32_t)v->Crtc[0x07] & 0x02U) << 7)
                     | (((uint32_t)v->Crtc[0x07] & 0x40U) << 3);
        src_h = (vde >= 340 && vde <= 485) ? (vde + 1U) : 480U;
        mode_type = 3;
    }

    /* Compute aspect-preserving centered destination rectangle */
    uint32_t dst_w = fb_w;
    uint32_t dst_h = (src_w > 0) ? ((fb_w * src_h) / src_w) : avail_h;
    if (dst_h > avail_h) {
        dst_h = avail_h;
        dst_w = (src_h > 0) ? ((avail_h * src_w) / src_h) : fb_w;
    }
    if (dst_w == 0) dst_w = 1;
    if (dst_h == 0) dst_h = 1;
    uint32_t off_x = (fb_w - dst_w) / 2U;
    uint32_t off_y = top_y + (avail_h - dst_h) / 2U;

    /* Precompute 16-color attribute palette & 256-color DAC LUT for fast scanline rendering */
    uint32_t pal16[16];
    for (int i = 0; i < 16; i++) pal16[i] = attr_color16(v, (uint8_t)i, is_rgbx);

    uint32_t black = pack_pixel(0, 0, 0, is_rgbx);

    /* Clear letterbox borders */
    for (uint32_t y = top_y; y < off_y; y++) {
        uint32_t *r = fb_out + y * fb_pitch_pixels;
        for (uint32_t x = 0; x < fb_w; x++) r[x] = black;
    }
    for (uint32_t y = off_y + dst_h; y < fb_h; y++) {
        uint32_t *r = fb_out + y * fb_pitch_pixels;
        for (uint32_t x = 0; x < fb_w; x++) r[x] = black;
    }

    uint32_t start_addr = ((uint32_t)v->Crtc[0x0C] << 8) | (uint32_t)v->Crtc[0x0D];
    uint32_t cursor_pos = ((uint32_t)v->Crtc[0x0E] << 8) | (uint32_t)v->Crtc[0x0F];
    int cursor_on = !(v->Crtc[0x0A] & 0x20U) && ((m->UptimeUs / 250000ULL) & 1ULL);
    uint8_t cur_start = v->Crtc[0x0A] & 0x1FU;
    uint8_t cur_end   = v->Crtc[0x0B] & 0x1FU;

    uint16_t vbe_bpp  = v->VbeRegs[VBE_DISPI_INDEX_BPP];
    uint32_t vbe_virt = v->VbeRegs[VBE_DISPI_INDEX_VIRT_WIDTH];
    if (vbe_virt < src_w) vbe_virt = src_w;
    uint32_t vbe_xoff = v->VbeRegs[VBE_DISPI_INDEX_X_OFFSET];
    uint32_t vbe_yoff = v->VbeRegs[VBE_DISPI_INDEX_Y_OFFSET];

    static uint32_t line_buf[4096];
    static uint16_t x_lut[4096];
    if (src_w > 4096U) src_w = 4096U;
    uint32_t lut_w = (dst_w <= 4096U) ? dst_w : 4096U;
    if (dst_w != src_w) {
        for (uint32_t dx = 0; dx < lut_w; dx++) {
            x_lut[dx] = (uint16_t)((dx * src_w) / dst_w);
        }
    }
    uint32_t prev_sy = 0xFFFFFFFFU;

    for (uint32_t dy = 0; dy < dst_h; dy++) {
        uint32_t sy = (dy * src_h) / dst_h;
        uint32_t *dst_row = fb_out + (off_y + dy) * fb_pitch_pixels;
        for (uint32_t x = 0; x < off_x; x++) dst_row[x] = black;
        for (uint32_t x = off_x + dst_w; x < fb_w; x++) dst_row[x] = black;

        if (sy != prev_sy) {
            prev_sy = sy;
            if (mode_type == 0) {
                /* 80x25 Text Mode from Guest RAM 0xB8000 */
                uint32_t text_row = sy / 16U;
                uint32_t glyph_y  = sy % 16U;
                const uint8_t *vram = m->Ram + 0xB8000U + ((start_addr + text_row * 80U) * 2U);
                for (uint32_t col = 0; col < 80U; col++) {
                    uint8_t ch   = vram[col * 2 + 0];
                    uint8_t attr = vram[col * 2 + 1];
                    uint32_t fg_c = pal16[attr & 0x0FU];
                    uint32_t bg_c = pal16[(attr >> 4) & 0x07U];
                    uint8_t bits  = gVgaFont8x16[(uint32_t)ch * 16U + glyph_y];
                    uint32_t cell_idx = start_addr + text_row * 80U + col;
                    if (cursor_on && cell_idx == cursor_pos && glyph_y >= cur_start && glyph_y <= cur_end) {
                        bits = 0xFFU;
                    }
                    uint32_t *out8 = &line_buf[col * 8U];
                    for (uint32_t gx = 0; gx < 8U; gx++) {
                        out8[gx] = (bits & (0x80U >> gx)) ? fg_c : bg_c;
                    }
                }
            } else if (mode_type == 1) {
                /* Bochs VBE Linear Framebuffer */
                uint32_t vy = sy + vbe_yoff;
                if (vbe_bpp == 32) {
                    const uint32_t *s32 = (const uint32_t *)m->VbeLfb + vy * vbe_virt + vbe_xoff;
                    if (!is_rgbx) {
                        for (uint32_t x = 0; x < src_w; x++) line_buf[x] = s32[x] | 0xFF000000U;
                    } else {
                        for (uint32_t x = 0; x < src_w; x++) {
                            uint32_t px = s32[x];
                            line_buf[x] = pack_pixel((px >> 16) & 0xFFU, (px >> 8) & 0xFFU, px & 0xFFU, 1);
                        }
                    }
                } else if (vbe_bpp == 24) {
                    const uint8_t *s24 = m->VbeLfb + (vy * vbe_virt + vbe_xoff) * 3U;
                    for (uint32_t x = 0; x < src_w; x++) {
                        line_buf[x] = pack_pixel(s24[x*3+2], s24[x*3+1], s24[x*3+0], is_rgbx);
                    }
                } else if (vbe_bpp == 16) {
                    const uint16_t *s16 = (const uint16_t *)m->VbeLfb + vy * vbe_virt + vbe_xoff;
                    for (uint32_t x = 0; x < src_w; x++) {
                        uint16_t p = s16[x];
                        uint8_t r = (uint8_t)(((p >> 11) & 0x1FU) * 255U / 31U);
                        uint8_t g = (uint8_t)(((p >> 5)  & 0x3FU) * 255U / 63U);
                        uint8_t b = (uint8_t)((p & 0x1FU) * 255U / 31U);
                        line_buf[x] = pack_pixel(r, g, b, is_rgbx);
                    }
                } else if (vbe_bpp == 15) {
                    const uint16_t *s15 = (const uint16_t *)m->VbeLfb + vy * vbe_virt + vbe_xoff;
                    for (uint32_t x = 0; x < src_w; x++) {
                        uint16_t p = s15[x];
                        uint8_t r = (uint8_t)(((p >> 10) & 0x1FU) * 255U / 31U);
                        uint8_t g = (uint8_t)(((p >> 5)  & 0x1FU) * 255U / 31U);
                        uint8_t b = (uint8_t)((p & 0x1FU) * 255U / 31U);
                        line_buf[x] = pack_pixel(r, g, b, is_rgbx);
                    }
                } else {
                    const uint8_t *s8 = m->VbeLfb + vy * vbe_virt + vbe_xoff;
                    for (uint32_t x = 0; x < src_w; x++) line_buf[x] = dac_color(v, s8[x], is_rgbx);
                }
            } else if (mode_type == 2) {
                /* Mode 13h 320x200x256 (stored linearly in Guest RAM 0xA0000 or VgaPlanes) */
                const uint8_t *s8 = m->Ram + 0xA0000U + sy * 320U;
                for (uint32_t x = 0; x < 320U; x++) line_buf[x] = dac_color(v, s8[x], is_rgbx);
            } else {
                /* Planar 16-Color VGA (Mode 12h 640x480: 80 bytes per scanline per plane) */
                uint32_t stride = (v->Crtc[0x13] != 0) ? ((uint32_t)v->Crtc[0x13] * 2U) : 80U;
                uint32_t off = (start_addr + sy * stride) & 0xFFFFU;
                const uint8_t *p0 = m->VgaPlanes + 0 * VGA_PLANE_SIZE + off;
                const uint8_t *p1 = m->VgaPlanes + 1 * VGA_PLANE_SIZE + off;
                const uint8_t *p2 = m->VgaPlanes + 2 * VGA_PLANE_SIZE + off;
                const uint8_t *p3 = m->VgaPlanes + 3 * VGA_PLANE_SIZE + off;
                for (uint32_t bx = 0; bx < 80U; bx++) {
                    uint8_t b0 = p0[bx], b1 = p1[bx], b2 = p2[bx], b3 = p3[bx];
                    for (uint32_t bit = 0; bit < 8U; bit++) {
                        uint8_t sh = (uint8_t)(7U - bit);
                        uint8_t c4 = (uint8_t)(((b0 >> sh) & 1U)
                                   | (((b1 >> sh) & 1U) << 1)
                                   | (((b2 >> sh) & 1U) << 2)
                                   | (((b3 >> sh) & 1U) << 3));
                        line_buf[bx * 8U + bit] = pal16[c4];
                    }
                }
            }
        }

        /* Scale line_buf[0..src_w-1] -> dst_row[off_x .. off_x+dst_w-1] */
        uint32_t *out = dst_row + off_x;
        if (dst_w == src_w) {
            for (uint32_t dx = 0; dx < lut_w; dx++) out[dx] = line_buf[dx];
        } else {
            for (uint32_t dx = 0; dx < lut_w; dx++) out[dx] = line_buf[x_lut[dx]];
        }
    }

    if (hud_text) {
        draw_hud_bar(fb_out, fb_w, fb_h, fb_pitch_pixels, is_rgbx, hud_text);
    }
}
