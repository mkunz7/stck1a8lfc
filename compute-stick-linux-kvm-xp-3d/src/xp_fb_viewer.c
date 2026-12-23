/*
 * xp_fb_viewer.c
 *
 * Ultra-lightweight (~35 KB static musl binary) Direct-to-Framebuffer (/dev/fb0) +
 * Linux Universal Mouse (/dev/input/mice ImPS/2) + evdev Keyboard (/dev/input/event*)
 * VNC/QMP Console & Status HUD for QEMU/KVM.
 *
 * - Reads ALL mouse / Logitech Unifying / wireless touchpad movement, buttons, and
 *   scroll wheel from the kernel's universal /dev/input/mice multiplexer (ImPS/2)
 *   and injects unclamped hardware relative PS/2 mouse deltas directly into QEMU
 *   via a persistent non-blocking QMP UNIX socket (input-send-event).
 * - Scans up to 64 /dev/input/event* nodes via opendir("/dev/input") without EVIOCGRAB
 *   so mousedev keeps receiving pointer events and hotplugged keyboards always bind.
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "../include/vga_font8x16.h"

#define MAX_EVDEV 64

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int read_exact(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd = { .fd = fd, .events = POLLIN };
                poll(&pfd, 1, 1000);
                continue;
            }
            return -1;
        }
        if (n == 0) return -1;
        p += (size_t)n;
        len -= (size_t)n;
    }
    return 0;
}

static int write_exact(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd = { .fd = fd, .events = POLLOUT };
                poll(&pfd, 1, 500);
                continue;
            }
            return -1;
        }
        p += (size_t)n;
        len -= (size_t)n;
    }
    return 0;
}

static int connect_unix_retry(const char *path, int timeout_ms) {
    uint64_t deadline = now_ms() + (uint64_t)timeout_ms;
    while (now_ms() < deadline) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        struct sockaddr_un addr;
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);
        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            return fd;
        }
        close(fd);
        usleep(100000);
    }
    return -1;
}

static int open_persistent_qmp(const char *qmp_path) {
    if (!qmp_path || !*qmp_path) return -1;
    int fd = connect_unix_retry(qmp_path, 5000);
    if (fd < 0) return -1;
    char tmp[1024];
    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    if (poll(&pfd, 1, 500) > 0) (void)read(fd, tmp, sizeof(tmp));
    const char *cap = "{\"execute\":\"qmp_capabilities\"}\n";
    (void)write_exact(fd, cap, strlen(cap));
    if (poll(&pfd, 1, 500) > 0) (void)read(fd, tmp, sizeof(tmp));
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    return fd;
}

static void qmp_drain(int qmp_fd) {
    if (qmp_fd < 0) return;
    char drain[4096];
    while (read(qmp_fd, drain, sizeof(drain)) > 0) {}
}

static void qmp_send_simple(int qmp_fd, const char *cmd_name) {
    if (qmp_fd < 0) return;
    char msg[128];
    int n = snprintf(msg, sizeof(msg), "{\"execute\":\"%s\"}\n", cmd_name);
    if (n > 0) (void)write_exact(qmp_fd, msg, (size_t)n);
}

/* Inject true unclamped hardware relative PS/2 mouse deltas & button changes via QMP */
static void qmp_send_mouse_rel(int qmp_fd, int dx, int dy, int dz,
                               uint8_t old_btns, uint8_t new_btns) {
    if (qmp_fd < 0) return;
    char buf[1024];
    int pos = snprintf(buf, sizeof(buf), "{\"execute\":\"input-send-event\",\"arguments\":{\"events\":[");
    int first = 1;

    #define APPEND_EV(...) do { \
        if (!first && pos < (int)sizeof(buf) - 64) buf[pos++] = ','; \
        first = 0; \
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, __VA_ARGS__); \
    } while (0)

    if (dx != 0) APPEND_EV("{\"type\":\"rel\",\"data\":{\"axis\":\"x\",\"value\":%d}}", dx);
    if (dy != 0) APPEND_EV("{\"type\":\"rel\",\"data\":{\"axis\":\"y\",\"value\":%d}}", dy);

    if ((old_btns ^ new_btns) & 1U) {
        APPEND_EV("{\"type\":\"btn\",\"data\":{\"down\":%s,\"button\":\"left\"}}",
                  (new_btns & 1U) ? "true" : "false");
    }
    if ((old_btns ^ new_btns) & 2U) {
        APPEND_EV("{\"type\":\"btn\",\"data\":{\"down\":%s,\"button\":\"right\"}}",
                  (new_btns & 2U) ? "true" : "false");
    }
    if ((old_btns ^ new_btns) & 4U) {
        APPEND_EV("{\"type\":\"btn\",\"data\":{\"down\":%s,\"button\":\"middle\"}}",
                  (new_btns & 4U) ? "true" : "false");
    }
    if (dz != 0) {
        /* Linux ImPS/2 mousedev: dz < 0 is wheel-up, dz > 0 is wheel-down */
        const char *wbtn = (dz < 0) ? "wheel-up" : "wheel-down";
        APPEND_EV("{\"type\":\"btn\",\"data\":{\"down\":true,\"button\":\"%s\"}}", wbtn);
        APPEND_EV("{\"type\":\"btn\",\"data\":{\"down\":false,\"button\":\"%s\"}}", wbtn);
    }
    #undef APPEND_EV

    if (first) return;
    pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "]}}\n");
    (void)write_exact(qmp_fd, buf, (size_t)pos);
}

/* Open /dev/input/mice in 4-byte ImPS/2 mode (aggregates ALL mice, Logitech dongles & touchpads!) */
static int open_imps2_mice(int *pkt_size_out) {
    int fd = open("/dev/input/mice", O_RDWR | O_NONBLOCK);
    if (fd >= 0) {
        static const uint8_t imps2_magic[6] = { 0xF3, 200, 0xF3, 100, 0xF3, 80 };
        if (write(fd, imps2_magic, 6) == 6) {
            uint8_t ack[32];
            usleep(5000);
            while (read(fd, ack, sizeof(ack)) > 0) {}
            *pkt_size_out = 4;
            return fd;
        }
        *pkt_size_out = 3;
        return fd;
    }
    fd = open("/dev/input/mice", O_RDONLY | O_NONBLOCK);
    if (fd >= 0) {
        *pkt_size_out = 3;
        return fd;
    }
    return -1;
}

/* Map Linux input KEY_* codes to X11 keysyms expected by QEMU's VNC server */
static uint32_t evdev_to_keysym(uint16_t code, int shift) {
    switch (code) {
        case KEY_ESC:        return 0xFF1B;
        case KEY_1:          return shift ? '!' : '1';
        case KEY_2:          return shift ? '@' : '2';
        case KEY_3:          return shift ? '#' : '3';
        case KEY_4:          return shift ? '$' : '4';
        case KEY_5:          return shift ? '%' : '5';
        case KEY_6:          return shift ? '^' : '6';
        case KEY_7:          return shift ? '&' : '7';
        case KEY_8:          return shift ? '*' : '8';
        case KEY_9:          return shift ? '(' : '9';
        case KEY_0:          return shift ? ')' : '0';
        case KEY_MINUS:      return shift ? '_' : '-';
        case KEY_EQUAL:      return shift ? '+' : '=';
        case KEY_BACKSPACE:  return 0xFF08;
        case KEY_TAB:        return 0xFF09;
        case KEY_Q:          return shift ? 'Q' : 'q';
        case KEY_W:          return shift ? 'W' : 'w';
        case KEY_E:          return shift ? 'E' : 'e';
        case KEY_R:          return shift ? 'R' : 'r';
        case KEY_T:          return shift ? 'T' : 't';
        case KEY_Y:          return shift ? 'Y' : 'y';
        case KEY_U:          return shift ? 'U' : 'u';
        case KEY_I:          return shift ? 'I' : 'i';
        case KEY_O:          return shift ? 'O' : 'o';
        case KEY_P:          return shift ? 'P' : 'p';
        case KEY_LEFTBRACE:  return shift ? '{' : '[';
        case KEY_RIGHTBRACE: return shift ? '}' : ']';
        case KEY_ENTER:      return 0xFF0D;
        case KEY_LEFTCTRL:   return 0xFFE3;
        case KEY_RIGHTCTRL:  return 0xFFE4;
        case KEY_A:          return shift ? 'A' : 'a';
        case KEY_S:          return shift ? 'S' : 's';
        case KEY_D:          return shift ? 'D' : 'd';
        case KEY_F:          return shift ? 'F' : 'f';
        case KEY_G:          return shift ? 'G' : 'g';
        case KEY_H:          return shift ? 'H' : 'h';
        case KEY_J:          return shift ? 'J' : 'j';
        case KEY_K:          return shift ? 'K' : 'k';
        case KEY_L:          return shift ? 'L' : 'l';
        case KEY_SEMICOLON:  return shift ? ':' : ';';
        case KEY_APOSTROPHE: return shift ? '"' : '\'';
        case KEY_GRAVE:      return shift ? '~' : '`';
        case KEY_LEFTSHIFT:  return 0xFFE1;
        case KEY_BACKSLASH:  return shift ? '|' : '\\';
        case KEY_Z:          return shift ? 'Z' : 'z';
        case KEY_X:          return shift ? 'X' : 'x';
        case KEY_C:          return shift ? 'C' : 'c';
        case KEY_V:          return shift ? 'V' : 'v';
        case KEY_B:          return shift ? 'B' : 'b';
        case KEY_N:          return shift ? 'N' : 'n';
        case KEY_M:          return shift ? 'M' : 'm';
        case KEY_COMMA:      return shift ? '<' : ',';
        case KEY_DOT:        return shift ? '>' : '.';
        case KEY_SLASH:      return shift ? '?' : '/';
        case KEY_RIGHTSHIFT: return 0xFFE2;
        case KEY_KPASTERISK: return 0xFFAA;
        case KEY_LEFTALT:    return 0xFFE9;
        case KEY_RIGHTALT:   return 0xFFEA;
        case KEY_SPACE:      return ' ';
        case KEY_CAPSLOCK:   return 0xFFE5;
        case KEY_F1:         return 0xFFBE;
        case KEY_F2:         return 0xFFBF;
        case KEY_F3:         return 0xFFC0;
        case KEY_F4:         return 0xFFC1;
        case KEY_F5:         return 0xFFC2;
        case KEY_F6:         return 0xFFC3;
        case KEY_F7:         return 0xFFC4;
        case KEY_F8:         return 0xFFC5;
        case KEY_F9:         return 0xFFC6;
        case KEY_F10:        return 0xFFC7;
        case KEY_F11:        return 0xFFC8;
        case KEY_F12:        return 0xFFC9;
        case KEY_NUMLOCK:    return 0xFF7F;
        case KEY_SCROLLLOCK: return 0xFF14;
        case KEY_HOME:       return 0xFF50;
        case KEY_UP:         return 0xFF52;
        case KEY_PAGEUP:     return 0xFF55;
        case KEY_LEFT:       return 0xFF51;
        case KEY_RIGHT:      return 0xFF53;
        case KEY_END:        return 0xFF57;
        case KEY_DOWN:       return 0xFF54;
        case KEY_PAGEDOWN:   return 0xFF56;
        case KEY_INSERT:     return 0xFF63;
        case KEY_DELETE:     return 0xFFFF;
        case KEY_LEFTMETA:   return 0xFFEB;
        case KEY_RIGHTMETA:  return 0xFFEC;
        case KEY_MENU:       return 0xFF67;
        case KEY_KPENTER:    return 0xFF8D;
        case KEY_KPSLASH:    return 0xFFAF;
        case KEY_KPMINUS:    return 0xFFAD;
        case KEY_KPPLUS:     return 0xFFAB;
        case KEY_KP0:        return 0xFFB0;
        case KEY_KP1:        return 0xFFB1;
        case KEY_KP2:        return 0xFFB2;
        case KEY_KP3:        return 0xFFB3;
        case KEY_KP4:        return 0xFFB4;
        case KEY_KP5:        return 0xFFB5;
        case KEY_KP6:        return 0xFFB6;
        case KEY_KP7:        return 0xFFB7;
        case KEY_KP8:        return 0xFFB8;
        case KEY_KP9:        return 0xFFB9;
        case KEY_KPDOT:      return 0xFFAE;
        default:             return 0;
    }
}

static void rfb_send_key(int vnc_fd, int down, uint32_t keysym) {
    uint8_t pkt[8];
    pkt[0] = 4; /* KeyEvent */
    pkt[1] = down ? 1 : 0;
    pkt[2] = 0;
    pkt[3] = 0;
    uint32_t ks = htonl(keysym);
    memcpy(pkt + 4, &ks, 4);
    (void)write_exact(vnc_fd, pkt, 8);
}

/* Send RFB PointerEvent (type 5) for 1:1 absolute QEMU usb-tablet input
 * (with automatic PS/2 fallback inside QEMU while XP finishes USB HID PnP init) */
static void rfb_send_pointer(int vnc_fd, int x, int y, uint16_t vm_w, uint16_t vm_h,
                             uint8_t imps2_btns, int dz) {
    if (vnc_fd < 0) return;
    if (x < 0) x = 0; else if (vm_w > 0 && x >= (int)vm_w) x = (int)vm_w - 1;
    if (y < 0) y = 0; else if (vm_h > 0 && y >= (int)vm_h) y = (int)vm_h - 1;

    /* ImPS/2 bits: 1=Left, 2=Right, 4=Middle -> RFB bits: 1=Left, 2=Middle, 4=Right */
    uint8_t mask = (uint8_t)(((imps2_btns & 1U) ? 1U : 0U)
                           | ((imps2_btns & 4U) ? 2U : 0U)
                           | ((imps2_btns & 2U) ? 4U : 0U));
    uint16_t nx = htons((uint16_t)x);
    uint16_t ny = htons((uint16_t)y);

    if (dz != 0) {
        uint8_t wbit = (dz < 0) ? 0x08U : 0x10U; /* bit 3 = wheel-up, bit 4 = wheel-down */
        uint8_t wpkt[6];
        wpkt[0] = 5;
        wpkt[1] = (uint8_t)(mask | wbit);
        memcpy(wpkt + 2, &nx, 2);
        memcpy(wpkt + 4, &ny, 2);
        (void)write_exact(vnc_fd, wpkt, 6);
    }

    uint8_t pkt[6];
    pkt[0] = 5; /* PointerEvent */
    pkt[1] = mask;
    memcpy(pkt + 2, &nx, 2);
    memcpy(pkt + 4, &ny, 2);
    (void)write_exact(vnc_fd, pkt, 6);
}

static void write_mouse_mode_tag(int use_tablet) {
    FILE *f = fopen("/run/xp_mouse_mode", "w");
    if (f) {
        fputs(use_tablet ? "tablet\n" : "ps2\n", f);
        fclose(f);
    }
}

static void rfb_request_update(int vnc_fd, int incremental, uint16_t w, uint16_t h) {
    uint8_t pkt[10];
    pkt[0] = 3; /* FramebufferUpdateRequest */
    pkt[1] = incremental ? 1 : 0;
    pkt[2] = 0; pkt[3] = 0;
    pkt[4] = 0; pkt[5] = 0;
    uint16_t nw = htons(w), nh = htons(h);
    memcpy(pkt + 6, &nw, 2);
    memcpy(pkt + 8, &nh, 2);
    (void)write_exact(vnc_fd, pkt, 10);
}

static inline uint32_t pack_fb32(const struct fb_var_screeninfo *vi, uint8_t r, uint8_t g, uint8_t b) {
    return ((uint32_t)r << vi->red.offset) |
           ((uint32_t)g << vi->green.offset) |
           ((uint32_t)b << vi->blue.offset);
}

static void draw_hud_bar(uint8_t *fb_mem, const struct fb_var_screeninfo *vi,
                         uint32_t stride_bytes, const char *text) {
    uint32_t bar_h = 16;
    if (vi->yres < bar_h) return;
    uint32_t bg = pack_fb32(vi, 12, 24, 42);
    uint32_t fg = pack_fb32(vi, 90, 245, 220);
    uint32_t border = pack_fb32(vi, 35, 95, 145);

    if (vi->bits_per_pixel == 32) {
        for (uint32_t y = 0; y < bar_h; y++) {
            uint32_t *row = (uint32_t *)(fb_mem + y * stride_bytes);
            uint32_t c = (y == bar_h - 1) ? border : bg;
            for (uint32_t x = 0; x < vi->xres; x++) row[x] = c;
        }
        uint32_t cx = 6;
        for (const char *p = text; *p && cx + 8 <= vi->xres; p++, cx += 8) {
            uint8_t ch = (uint8_t)*p;
            const uint8_t *glyph = &gVgaFont8x16[(uint32_t)ch * 16U];
            for (uint32_t gy = 0; gy < 16; gy++) {
                uint8_t bits = glyph[gy];
                uint32_t *row = (uint32_t *)(fb_mem + gy * stride_bytes);
                for (uint32_t gx = 0; gx < 8; gx++) {
                    if (bits & (0x80U >> gx)) row[cx + gx] = fg;
                }
            }
        }
    }
}

typedef struct {
    int fd;
    int id;
} EV_SLOT;

static void scan_evdev(EV_SLOT slots[MAX_EVDEV]) {
    DIR *d = opendir("/dev/input");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        int id = atoi(de->d_name + 5);
        int already = 0;
        for (int s = 0; s < MAX_EVDEV; s++) {
            if (slots[s].fd >= 0 && slots[s].id == id) { already = 1; break; }
        }
        if (already) continue;

        char path[80];
        snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;

        /* Do NOT call EVIOCGRAB so kernel mousedev (/dev/input/mice) continues
         * multiplexing all mice, Logitech Unifying receivers, and touchpads! */
        unsigned long evbits = 0;
        if (ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), &evbits) >= 0 &&
            ((evbits & (1UL << EV_KEY)) || (evbits & (1UL << EV_REL)))) {
            int placed = 0;
            for (int s = 0; s < MAX_EVDEV; s++) {
                if (slots[s].fd < 0) {
                    slots[s].fd = fd;
                    slots[s].id = id;
                    placed = 1;
                    break;
                }
            }
            if (!placed) close(fd);
        } else {
            close(fd);
        }
    }
    closedir(d);
}

typedef struct {
    uint32_t dst_x0, dst_y0, dst_w, dst_h;
    uint16_t *x_lut;
    uint16_t *y_lut;
} SCALE_MAP;

static void build_scale_map(SCALE_MAP *sm, uint32_t fb_w, uint32_t fb_h,
                            uint32_t vm_w, uint32_t vm_h, int hud_on) {
    free(sm->x_lut);
    free(sm->y_lut);
    uint32_t top_pad = (hud_on && fb_h > vm_h + 16) ? 16 : 0;
    uint32_t avail_h = (fb_h > top_pad) ? (fb_h - top_pad) : fb_h;

    uint32_t dw = fb_w;
    uint32_t dh = (vm_w > 0) ? (dw * vm_h) / vm_w : avail_h;
    if (dh > avail_h) {
        dh = avail_h;
        dw = (vm_h > 0) ? (dh * vm_w) / vm_h : fb_w;
    }
    if (fb_w == vm_w && fb_h == vm_h) {
        dw = vm_w; dh = vm_h; top_pad = 0;
    }
    if (dw == 0) dw = 1;
    if (dh == 0) dh = 1;

    sm->dst_w  = dw;
    sm->dst_h  = dh;
    sm->dst_x0 = (fb_w > dw) ? ((fb_w - dw) / 2U) : 0;
    sm->dst_y0 = top_pad + ((avail_h > dh) ? ((avail_h - dh) / 2U) : 0);

    sm->x_lut = (uint16_t *)malloc(dw * sizeof(uint16_t));
    sm->y_lut = (uint16_t *)malloc(dh * sizeof(uint16_t));
    for (uint32_t x = 0; x < dw; x++) sm->x_lut[x] = (uint16_t)((x * vm_w) / dw);
    for (uint32_t y = 0; y < dh; y++) sm->y_lut[y] = (uint16_t)((y * vm_h) / dh);
}

static void blit_vm_to_fb(uint8_t *fb_mem, const struct fb_var_screeninfo *vi,
                          uint32_t stride_bytes, const uint32_t *vm_fb,
                          uint32_t vm_w, uint32_t vm_h, const SCALE_MAP *sm,
                          int show_hud, const char *hud_text) {
    if (!vm_fb || vm_w == 0 || vm_h == 0) return;
    uint32_t min_y = show_hud ? 16U : 0U;

    if (vi->bits_per_pixel == 32) {
        if (sm->dst_w == vm_w && sm->dst_h == vm_h) {
            for (uint32_t y = 0; y < vm_h; y++) {
                uint32_t fy = sm->dst_y0 + y;
                if (fy < min_y || fy >= vi->yres) continue;
                uint32_t *dst = (uint32_t *)(fb_mem + fy * stride_bytes) + sm->dst_x0;
                memcpy(dst, vm_fb + (size_t)y * vm_w, (size_t)vm_w * 4U);
            }
        } else {
            for (uint32_t dy = 0; dy < sm->dst_h; dy++) {
                uint32_t fy = sm->dst_y0 + dy;
                if (fy < min_y || fy >= vi->yres) continue;
                const uint32_t *src_row = vm_fb + (size_t)sm->y_lut[dy] * vm_w;
                uint32_t *dst_row = (uint32_t *)(fb_mem + fy * stride_bytes) + sm->dst_x0;
                const uint16_t *xl = sm->x_lut;
                uint32_t dw = sm->dst_w;
                for (uint32_t dx = 0; dx < dw; dx++) {
                    dst_row[dx] = src_row[xl[dx]];
                }
            }
        }
    } else if (vi->bits_per_pixel == 16) {
        for (uint32_t dy = 0; dy < sm->dst_h; dy++) {
            uint32_t fy = sm->dst_y0 + dy;
            if (fy < min_y || fy >= vi->yres) continue;
            const uint32_t *src_row = vm_fb + (size_t)sm->y_lut[dy] * vm_w;
            uint16_t *dst_row = (uint16_t *)(fb_mem + fy * stride_bytes) + sm->dst_x0;
            for (uint32_t dx = 0; dx < sm->dst_w; dx++) {
                uint32_t px = src_row[sm->x_lut[dx]];
                uint8_t r = (px >> 16) & 0xFF, g = (px >> 8) & 0xFF, b = px & 0xFF;
                dst_row[dx] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
            }
        }
    }

    if (show_hud) {
        draw_hud_bar(fb_mem, vi, stride_bytes, hud_text);
    }
}

static int is_vt1_active(int tty_fd) {
    if (tty_fd < 0) return 1;
    struct vt_stat vts;
    if (ioctl(tty_fd, VT_GETSTATE, &vts) == 0) {
        return (vts.v_active == 1);
    }
    return 1;
}

static void switch_to_vt(int tty_fd, int vnc_fd, int *shift_down, int *ctrl_down,
                         int *alt_down, int target_vt) {
    if (*shift_down) {
        rfb_send_key(vnc_fd, 0, 0xFFE1);
        rfb_send_key(vnc_fd, 0, 0xFFE2);
        *shift_down = 0;
    }
    if (*ctrl_down) {
        rfb_send_key(vnc_fd, 0, 0xFFE3);
        rfb_send_key(vnc_fd, 0, 0xFFE4);
        *ctrl_down = 0;
    }
    if (*alt_down) {
        rfb_send_key(vnc_fd, 0, 0xFFE9);
        rfb_send_key(vnc_fd, 0, 0xFFEA);
        *alt_down = 0;
    }
    if (tty_fd >= 0) {
        if (target_vt != 1) {
            (void)ioctl(tty_fd, KDSETMODE, KD_TEXT);
        }
        (void)ioctl(tty_fd, VT_ACTIVATE, target_vt);
    }
}

int main(int argc, char **argv) {
    const char *vnc_path  = (argc > 1) ? argv[1] : "/run/qemu_vnc.sock";
    const char *qmp_path  = (argc > 2) ? argv[2] : "/run/qmp.sock";
    const char *mouse_arg = (argc > 3) ? argv[3] : "tablet";
    int tablet_attached = (strcasecmp(mouse_arg, "ps2") != 0 &&
                           strcasecmp(mouse_arg, "rel") != 0 &&
                           strcasecmp(mouse_arg, "relative") != 0);
    int use_tablet = tablet_attached;
    write_mouse_mode_tag(use_tablet);
    uint32_t *vm_fb = NULL;
    SCALE_MAP sm = {0};
    int qmp_fd = -1;
    int mice_fd = -1;
    int mice_pktsz = 3;
    EV_SLOT ev_slots[MAX_EVDEV];
    for (int i = 0; i < MAX_EVDEV; i++) { ev_slots[i].fd = -1; ev_slots[i].id = -1; }

    int tty_fd = open("/dev/tty1", O_RDWR);
    if (tty_fd < 0) tty_fd = open("/dev/tty0", O_RDWR);
    if (tty_fd >= 0) {
        (void)ioctl(tty_fd, VT_ACTIVATE, 1);
        (void)ioctl(tty_fd, VT_WAITACTIVE, 1);
        const char *hide = "\033[?25l";
        (void)write(tty_fd, hide, strlen(hide));
        (void)ioctl(tty_fd, KDSETMODE, KD_GRAPHICS);
    }

    int fb_fd = open("/dev/fb0", O_RDWR);
    if (fb_fd < 0) {
        perror("open /dev/fb0");
        if (tty_fd >= 0) (void)ioctl(tty_fd, KDSETMODE, KD_TEXT);
        return 1;
    }

    struct fb_var_screeninfo vi;
    struct fb_fix_screeninfo fi;
    if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &vi) < 0 ||
        ioctl(fb_fd, FBIOGET_FSCREENINFO, &fi) < 0) {
        perror("ioctl /dev/fb0");
        if (tty_fd >= 0) (void)ioctl(tty_fd, KDSETMODE, KD_TEXT);
        return 1;
    }

    size_t fb_map_len = fi.smem_len ? fi.smem_len : ((size_t)fi.line_length * vi.yres);
    uint8_t *fb_mem = (uint8_t *)mmap(NULL, fb_map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
    if (fb_mem == MAP_FAILED) {
        perror("mmap /dev/fb0");
        if (tty_fd >= 0) (void)ioctl(tty_fd, KDSETMODE, KD_TEXT);
        return 1;
    }
    memset(fb_mem, 0, fb_map_len);

    int vnc_fd = connect_unix_retry(vnc_path, 20000);
    if (vnc_fd < 0) {
        fprintf(stderr, "Failed to connect to QEMU VNC socket %s\n", vnc_path);
        if (tty_fd >= 0) (void)ioctl(tty_fd, KDSETMODE, KD_TEXT);
        return 1;
    }
    qmp_fd  = open_persistent_qmp(qmp_path);
    mice_fd = open_imps2_mice(&mice_pktsz);

    /* 1. RFB 3.8 Handshake */
    char ver[12];
    if (read_exact(vnc_fd, ver, 12) < 0) goto cleanup;
    if (write_exact(vnc_fd, "RFB 003.008\n", 12) < 0) goto cleanup;

    uint8_t nsec = 0;
    if (read_exact(vnc_fd, &nsec, 1) < 0 || nsec == 0) goto cleanup;
    uint8_t sec_types[32];
    if (read_exact(vnc_fd, sec_types, nsec < 32 ? nsec : 32) < 0) goto cleanup;
    uint8_t pick_none = 1;
    if (write_exact(vnc_fd, &pick_none, 1) < 0) goto cleanup;
    uint32_t sec_res = 1;
    if (read_exact(vnc_fd, &sec_res, 4) < 0 || sec_res != 0) goto cleanup;

    uint8_t shared = 1;
    if (write_exact(vnc_fd, &shared, 1) < 0) goto cleanup;

    uint8_t sinit[24];
    if (read_exact(vnc_fd, sinit, 24) < 0) goto cleanup;
    uint16_t vm_w = (uint16_t)((sinit[0] << 8) | sinit[1]);
    uint16_t vm_h = (uint16_t)((sinit[2] << 8) | sinit[3]);
    uint32_t name_len = ((uint32_t)sinit[20] << 24) | ((uint32_t)sinit[21] << 16) |
                        ((uint32_t)sinit[22] << 8)  | (uint32_t)sinit[23];
    while (name_len > 0) {
        char discard[256];
        size_t chunk = (name_len > sizeof(discard)) ? sizeof(discard) : name_len;
        if (read_exact(vnc_fd, discard, chunk) < 0) goto cleanup;
        name_len -= (uint32_t)chunk;
    }

    uint8_t spf[20];
    memset(spf, 0, sizeof(spf));
    spf[0]  = 0;  /* SetPixelFormat */
    spf[4]  = 32;
    spf[5]  = 24;
    spf[6]  = 0;
    spf[7]  = 1;
    spf[8]  = 0; spf[9]  = 255;
    spf[10] = 0; spf[11] = 255;
    spf[12] = 0; spf[13] = 255;
    spf[14] = (vi.bits_per_pixel == 32) ? (uint8_t)vi.red.offset   : 16;
    spf[15] = (vi.bits_per_pixel == 32) ? (uint8_t)vi.green.offset : 8;
    spf[16] = (vi.bits_per_pixel == 32) ? (uint8_t)vi.blue.offset  : 0;
    if (write_exact(vnc_fd, spf, 20) < 0) goto cleanup;

    uint8_t senc[12];
    senc[0] = 2; senc[1] = 0;
    senc[2] = 0; senc[3] = 2;
    uint32_t enc0 = htonl(0);
    uint32_t enc1 = htonl((uint32_t)-223);
    memcpy(senc + 4, &enc0, 4);
    memcpy(senc + 8, &enc1, 4);
    if (write_exact(vnc_fd, senc, 12) < 0) goto cleanup;

    vm_fb = (uint32_t *)calloc((size_t)vm_w * vm_h, 4);
    int show_hud = 1;
    char hud_text[200] = "XpLinux-3D | Booting Windows XP... | [F12:HUD Ctrl+Alt+F12:Menu F10:Shell]";

    build_scale_map(&sm, vi.xres, vi.yres, vm_w, vm_h, show_hud);
    draw_hud_bar(fb_mem, &vi, fi.line_length, hud_text);
    rfb_request_update(vnc_fd, 0, vm_w, vm_h);
    int waiting_update = 1;

    scan_evdev(ev_slots);

    int shift_down = 0, ctrl_down = 0, alt_down = 0;
    int vt_active  = 1;
    int cur_x = (vm_w > 0) ? ((int)vm_w / 2) : 400;
    int cur_y = (vm_h > 0) ? ((int)vm_h / 2) : 300;
    uint8_t mouse_btns = 0;
    uint8_t mpkt_buf[4];
    int mpkt_have = 0;
    uint64_t last_scan_ms = now_ms();
    uint64_t last_hud_ms  = 0;
    uint64_t last_req_ms  = now_ms();
    uint64_t last_vt_ms   = now_ms();

    for (;;) {
        uint64_t tnow = now_ms();
        if (tnow - last_vt_ms >= 80ULL) {
            last_vt_ms = tnow;
            int now_act = is_vt1_active(tty_fd);
            if (!vt_active && now_act) {
                /* Returned from tty2/tty3 hypervisor shell back to tty1 Windows XP! */
                vt_active = 1;
                mpkt_have = 0;
                if (tty_fd >= 0) {
                    const char *hide = "\033[?25l";
                    (void)write(tty_fd, hide, strlen(hide));
                    (void)ioctl(tty_fd, KDSETMODE, KD_GRAPHICS);
                }
                memset(fb_mem, 0, fb_map_len);
                blit_vm_to_fb(fb_mem, &vi, fi.line_length, vm_fb, vm_w, vm_h, &sm, show_hud, hud_text);
                if (!waiting_update) {
                    waiting_update = 1;
                    rfb_request_update(vnc_fd, 0, vm_w, vm_h);
                }
            } else if (vt_active && !now_act) {
                vt_active = 0;
            }
        }
        if (tnow - last_scan_ms >= 2000ULL) {
            last_scan_ms = tnow;
            if (mice_fd < 0) mice_fd = open_imps2_mice(&mice_pktsz);
            scan_evdev(ev_slots);
        }
        if (tnow - last_hud_ms >= 1000ULL) {
            last_hud_ms = tnow;
            FILE *sf = fopen("/run/appliance_status.txt", "r");
            if (sf) {
                char line[200];
                if (fgets(line, sizeof(line), sf)) {
                    line[strcspn(line, "\r\n")] = 0;
                    if (line[0] && strcmp(line, hud_text) != 0) {
                        strncpy(hud_text, line, sizeof(hud_text) - 1);
                        if (vt_active && show_hud) draw_hud_bar(fb_mem, &vi, fi.line_length, hud_text);
                    }
                }
                fclose(sf);
            }
        }
        if (vt_active && !waiting_update && tnow - last_req_ms >= 16ULL) {
            last_req_ms = tnow;
            waiting_update = 1;
            rfb_request_update(vnc_fd, 1, vm_w, vm_h);
        }

        struct pollfd pfds[3 + MAX_EVDEV];
        int pmap[3 + MAX_EVDEV];
        int nfds = 0;

        pfds[nfds].fd = vnc_fd;
        pfds[nfds].events = POLLIN;
        pmap[nfds++] = -1;

        int qmp_pidx = -1;
        if (qmp_fd >= 0) {
            qmp_pidx = nfds;
            pfds[nfds].fd = qmp_fd;
            pfds[nfds].events = POLLIN;
            pmap[nfds++] = -2;
        }

        int mice_pidx = -1;
        if (mice_fd >= 0) {
            mice_pidx = nfds;
            pfds[nfds].fd = mice_fd;
            pfds[nfds].events = POLLIN;
            pmap[nfds++] = -3;
        }

        int ev_start = nfds;
        for (int i = 0; i < MAX_EVDEV; i++) {
            if (ev_slots[i].fd >= 0) {
                pfds[nfds].fd = ev_slots[i].fd;
                pfds[nfds].events = POLLIN;
                pmap[nfds++] = i;
            }
        }

        int prc = poll(pfds, (nfds_t)nfds, 16);
        if (prc < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (qmp_pidx >= 0 && (pfds[qmp_pidx].revents & POLLIN)) {
            qmp_drain(qmp_fd);
        }

        /* 2. Handle Universal Mouse / Touchpad / Logitech Unifying Stream (/dev/input/mice) */
        if (mice_pidx >= 0 && (pfds[mice_pidx].revents & POLLIN)) {
            uint8_t rbuf[256];
            ssize_t n = read(mice_fd, rbuf, sizeof(rbuf));
            if (n > 0 && vt_active) {
                int acc_dx = 0, acc_dy = 0;
                uint8_t prev_btns = mouse_btns;
                for (ssize_t bi = 0; bi < n; bi++) {
                    uint8_t b = rbuf[bi];
                    if (mpkt_have == 0 && !(b & 0x08U)) continue; /* Wait for PS/2 sync bit */
                    mpkt_buf[mpkt_have++] = b;
                    if (mpkt_have == mice_pktsz) {
                        mpkt_have = 0;
                        uint8_t nb = mpkt_buf[0] & 0x07U; /* bit0=L, bit1=R, bit2=M */
                        int dx = (int)(int8_t)mpkt_buf[1];
                        int dy = -(int)(int8_t)mpkt_buf[2]; /* PS/2 Y is up-positive -> screen Y is down-positive */
                        int dz = 0;
                        if (mice_pktsz == 4) {
                            dz = ((int)(int8_t)(mpkt_buf[3] << 4)) >> 4;
                        }
                        if (use_tablet) {
                            cur_x += dx;
                            cur_y += dy;
                            if (cur_x < 0) cur_x = 0; else if (vm_w > 0 && cur_x >= (int)vm_w) cur_x = (int)vm_w - 1;
                            if (cur_y < 0) cur_y = 0; else if (vm_h > 0 && cur_y >= (int)vm_h) cur_y = (int)vm_h - 1;
                            if (nb != mouse_btns || dz != 0) {
                                rfb_send_pointer(vnc_fd, cur_x, cur_y, vm_w, vm_h, nb, dz);
                                acc_dx = 0; acc_dy = 0;
                                mouse_btns = nb;
                                prev_btns  = nb;
                            } else {
                                acc_dx += dx;
                                acc_dy += dy;
                            }
                        } else {
                            if (nb != mouse_btns || dz != 0) {
                                /* Flush accumulated motion + immediate button/wheel edge */
                                qmp_send_mouse_rel(qmp_fd, acc_dx + dx, acc_dy + dy, dz, mouse_btns, nb);
                                acc_dx = 0; acc_dy = 0;
                                mouse_btns = nb;
                                prev_btns  = nb;
                            } else {
                                acc_dx += dx;
                                acc_dy += dy;
                            }
                        }
                    }
                }
                if (acc_dx != 0 || acc_dy != 0 || prev_btns != mouse_btns) {
                    if (use_tablet) {
                        rfb_send_pointer(vnc_fd, cur_x, cur_y, vm_w, vm_h, mouse_btns, 0);
                    } else {
                        qmp_send_mouse_rel(qmp_fd, acc_dx, acc_dy, 0, prev_btns, mouse_btns);
                    }
                }
            }
        }

        /* 3. Handle VNC Server Framebuffer Messages */
        if (pfds[0].revents & (POLLHUP | POLLERR)) break;
        if (pfds[0].revents & POLLIN) {
            uint8_t msg_type = 0;
            if (read_exact(vnc_fd, msg_type ? &msg_type : &msg_type, 1) < 0) break;
            if (msg_type == 0) {
                uint8_t hdr[3];
                if (read_exact(vnc_fd, hdr, 3) < 0) break;
                uint16_t nrects = (uint16_t)((hdr[1] << 8) | hdr[2]);
                int resized = 0;
                for (uint16_t r = 0; r < nrects; r++) {
                    uint8_t rh[12];
                    if (read_exact(vnc_fd, rh, 12) < 0) goto cleanup;
                    uint16_t rx  = (uint16_t)((rh[0] << 8) | rh[1]);
                    uint16_t ry  = (uint16_t)((rh[2] << 8) | rh[3]);
                    uint16_t rw  = (uint16_t)((rh[4] << 8) | rh[5]);
                    uint16_t r_h = (uint16_t)((rh[6] << 8) | rh[7]);
                    int32_t enc = (int32_t)(((uint32_t)rh[8] << 24) | ((uint32_t)rh[9] << 16) |
                                            ((uint32_t)rh[10] << 8) | (uint32_t)rh[11]);
                    if (enc == -223) { /* DesktopSize */
                        if (rw > 0 && r_h > 0) {
                            uint16_t old_w = vm_w, old_h = vm_h;
                            vm_w = rw; vm_h = r_h;
                            cur_x = (old_w > 0) ? ((cur_x * (int)vm_w) / (int)old_w) : ((int)vm_w / 2);
                            cur_y = (old_h > 0) ? ((cur_y * (int)vm_h) / (int)old_h) : ((int)vm_h / 2);
                            free(vm_fb);
                            vm_fb = (uint32_t *)calloc((size_t)vm_w * vm_h, 4);
                            memset(fb_mem, 0, fb_map_len);
                            build_scale_map(&sm, vi.xres, vi.yres, vm_w, vm_h, show_hud);
                            resized = 1;
                        }
                    } else if (enc == 0) { /* Raw */
                        for (uint16_t row = 0; row < r_h; row++) {
                            if ((uint32_t)(ry + row) < vm_h && (uint32_t)rx + rw <= vm_w) {
                                if (read_exact(vnc_fd, vm_fb + (size_t)(ry + row) * vm_w + rx, (size_t)rw * 4U) < 0)
                                    goto cleanup;
                            } else {
                                uint32_t tmp_row[4096];
                                size_t rem = (size_t)rw * 4U;
                                while (rem > 0) {
                                    size_t c = rem > sizeof(tmp_row) ? sizeof(tmp_row) : rem;
                                    if (read_exact(vnc_fd, tmp_row, c) < 0) goto cleanup;
                                    rem -= c;
                                }
                            }
                        }
                    }
                }
                if (vt_active) {
                    blit_vm_to_fb(fb_mem, &vi, fi.line_length, vm_fb, vm_w, vm_h, &sm, show_hud, hud_text);
                }
                waiting_update = 0;
                if (resized && vt_active) {
                    waiting_update = 1;
                    rfb_request_update(vnc_fd, 0, vm_w, vm_h);
                }
            } else if (msg_type == 1) {
                uint8_t chdr[5];
                if (read_exact(vnc_fd, chdr, 5) < 0) break;
                uint16_t ncols = (uint16_t)((chdr[3] << 8) | chdr[4]);
                for (uint16_t c = 0; c < ncols; c++) {
                    uint8_t rgb[6];
                    if (read_exact(vnc_fd, rgb, 6) < 0) goto cleanup;
                }
            } else if (msg_type == 3) {
                uint8_t thdr[7];
                if (read_exact(vnc_fd, thdr, 7) < 0) break;
                uint32_t tlen = ((uint32_t)thdr[3] << 24) | ((uint32_t)thdr[4] << 16) |
                                ((uint32_t)thdr[5] << 8)  | (uint32_t)thdr[6];
                while (tlen > 0) {
                    char buf[256];
                    size_t c = tlen > sizeof(buf) ? sizeof(buf) : tlen;
                    if (read_exact(vnc_fd, buf, c) < 0) goto cleanup;
                    tlen -= (uint32_t)c;
                }
            }
        }

        /* 4. Handle Linux evdev Keyboard Input (plus fallback EV_REL if mice_fd unavailable) */
        int fb_rel_dx = 0, fb_rel_dy = 0, fb_rel_dz = 0;
        uint8_t fb_prev_btns = mouse_btns;
        for (int f = ev_start; f < nfds; f++) {
            int slot = pmap[f];
            if (pfds[f].revents & (POLLHUP | POLLERR | POLLNVAL)) {
                close(ev_slots[slot].fd);
                ev_slots[slot].fd = -1;
                continue;
            }
            if (!(pfds[f].revents & POLLIN)) continue;
            struct input_event ev[32];
            ssize_t rd = read(ev_slots[slot].fd, ev, sizeof(ev));
            if (rd < 0) {
                if (errno != EAGAIN && errno != EINTR) {
                    close(ev_slots[slot].fd);
                    ev_slots[slot].fd = -1;
                }
                continue;
            }
            int nev = (int)(rd / (ssize_t)sizeof(struct input_event));
            for (int e = 0; e < nev; e++) {
                if (ev[e].type == EV_KEY) {
                    int down = (ev[e].value != 0);
                    uint16_t code = ev[e].code;
                    if (code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT) shift_down = down;
                    if (code == KEY_LEFTCTRL  || code == KEY_RIGHTCTRL)  ctrl_down  = down;
                    if (code == KEY_LEFTALT   || code == KEY_RIGHTALT)   alt_down   = down;

                    /* F10 (unmodified) toggles instantly between Windows XP (tty1) and Hypervisor Shell (tty2)! */
                    if (code == KEY_F10 && !shift_down && !ctrl_down && !alt_down && ev[e].value == 1) {
                        if (vt_active) {
                            vt_active = 0;
                            switch_to_vt(tty_fd, vnc_fd, &shift_down, &ctrl_down, &alt_down, 2);
                        } else {
                            switch_to_vt(tty_fd, vnc_fd, &shift_down, &ctrl_down, &alt_down, 1);
                        }
                        continue;
                    }
                    /* Ctrl+Alt+F2 / Ctrl+Alt+F3 switches to tty2 / tty3 hypervisor shell; Ctrl+Alt+F1 returns */
                    if (ctrl_down && alt_down && ev[e].value == 1 &&
                        (code == KEY_F1 || code == KEY_F2 || code == KEY_F3)) {
                        int tgt = (code == KEY_F1) ? 1 : ((code == KEY_F2) ? 2 : 3);
                        if (tgt != 1) vt_active = 0;
                        switch_to_vt(tty_fd, vnc_fd, &shift_down, &ctrl_down, &alt_down, tgt);
                        continue;
                    }

                    /* Ctrl+Alt+M toggles live between USB Tablet (1:1 absolute) and PS/2 (relative) when tablet is attached */
                    if (ctrl_down && alt_down && code == KEY_M && ev[e].value == 1 && tablet_attached) {
                        if (mouse_btns != 0) {
                            if (use_tablet) rfb_send_pointer(vnc_fd, cur_x, cur_y, vm_w, vm_h, 0, 0);
                            else qmp_send_mouse_rel(qmp_fd, 0, 0, 0, mouse_btns, 0);
                            mouse_btns = 0;
                        }
                        use_tablet = !use_tablet;
                        write_mouse_mode_tag(use_tablet);
                        continue;
                    }

                    /* While in hypervisor shell VT, do NOT leak keystrokes into Windows XP! */
                    if (!vt_active) continue;

                    if (code >= BTN_MOUSE && code <= BTN_TASK) {
                        if (mice_fd < 0) {
                            if (code == BTN_LEFT)   { if (down) mouse_btns |= 1U; else mouse_btns &= ~1U; }
                            if (code == BTN_RIGHT)  { if (down) mouse_btns |= 2U; else mouse_btns &= ~2U; }
                            if (code == BTN_MIDDLE) { if (down) mouse_btns |= 4U; else mouse_btns &= ~4U; }
                        }
                        continue;
                    }

                    if (code == KEY_F12 && !ctrl_down && ev[e].value == 1) {
                        show_hud = !show_hud;
                        memset(fb_mem, 0, fb_map_len);
                        build_scale_map(&sm, vi.xres, vi.yres, vm_w, vm_h, show_hud);
                        blit_vm_to_fb(fb_mem, &vi, fi.line_length, vm_fb, vm_w, vm_h, &sm, show_hud, hud_text);
                        continue;
                    }
                    if (code == KEY_F11 && ev[e].value == 1) {
                        if (ctrl_down && alt_down) {
                            qmp_send_simple(qmp_fd, "quit");
                        } else {
                            qmp_send_simple(qmp_fd, "system_powerdown");
                        }
                        continue;
                    }

                    uint32_t ks = evdev_to_keysym(code, shift_down);
                    if (ks != 0) rfb_send_key(vnc_fd, down, ks);
                } else if (ev[e].type == EV_REL && mice_fd < 0 && vt_active) {
                    if (ev[e].code == REL_X) fb_rel_dx += ev[e].value;
                    else if (ev[e].code == REL_Y) fb_rel_dy += ev[e].value;
                    else if (ev[e].code == REL_WHEEL) fb_rel_dz -= ev[e].value;
                }
            }
        }
        if (mice_fd < 0 && (fb_rel_dx != 0 || fb_rel_dy != 0 || fb_rel_dz != 0 || fb_prev_btns != mouse_btns)) {
            if (use_tablet) {
                cur_x += fb_rel_dx;
                cur_y += fb_rel_dy;
                if (cur_x < 0) cur_x = 0; else if (vm_w > 0 && cur_x >= (int)vm_w) cur_x = (int)vm_w - 1;
                if (cur_y < 0) cur_y = 0; else if (vm_h > 0 && cur_y >= (int)vm_h) cur_y = (int)vm_h - 1;
                rfb_send_pointer(vnc_fd, cur_x, cur_y, vm_w, vm_h, mouse_btns, fb_rel_dz);
            } else {
                qmp_send_mouse_rel(qmp_fd, fb_rel_dx, fb_rel_dy, fb_rel_dz, fb_prev_btns, mouse_btns);
            }
        }
    }

cleanup:
    for (int i = 0; i < MAX_EVDEV; i++) {
        if (ev_slots[i].fd >= 0) close(ev_slots[i].fd);
    }
    if (mice_fd >= 0) close(mice_fd);
    if (qmp_fd >= 0) close(qmp_fd);
    if (vnc_fd >= 0) close(vnc_fd);
    free(vm_fb);
    free(sm.x_lut);
    free(sm.y_lut);
    memset(fb_mem, 0, fb_map_len);
    munmap(fb_mem, fb_map_len);
    close(fb_fd);
    if (tty_fd >= 0) {
        (void)ioctl(tty_fd, KDSETMODE, KD_TEXT);
        close(tty_fd);
    }
    return 0;
}
