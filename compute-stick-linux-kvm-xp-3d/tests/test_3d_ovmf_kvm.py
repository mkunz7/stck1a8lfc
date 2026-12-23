#!/usr/bin/env python3
r"""
test_3d_ovmf_kvm.py — End-to-End 1 GB RAM Verification Suite for XpLinux-3D & eMMC Installer

Cross-platform test harness (works rootlessly on macOS Apple Silicon/Intel via Homebrew QEMU
and on x86_64 Linux via OVMF + KVM/TCG):

  1. Artifact & 3D Driver Disc Audit:
     - Verifies BOOTX64.EFI, BOOTIA32.EFI, XPLINUX3D.EFI, xplinux3d.sqfs, and xp_3dfx_drivers.iso
     - Inspects xp_3dfx_drivers.iso to confirm 32-bit Windows XP wrappers (opengl32.dll,
       glide.dll, glide2x.dll, glide3x.dll, fxptl.sys, instdrv.exe, wglgears.exe, wglinfo.exe)
       and LGPL WineD3D 1.8.7 DirectX 1-9 DLLs (ddraw.dll, d3d8.dll, d3d9.dll, wined3d.dll)

  2. Live USB Boot + Internal eMMC Installer Test:
     - Stages a FAT32 USB image with XpLinux-3D and attaches a blank virtual eMMC disk (/dev/vdb)
     - Boots 64-bit OVMF UEFI in 1024 MiB RAM (Compute Stick RAM budget), captures boot menu
       screenshot, and runs /usr/bin/install-to-emmc --yes --target-disk /dev/vdb over SSH

  3. Standalone Installed eMMC Boot Test (64-bit X64 UEFI & 32-bit IA32 UEFI):
     - Unplugs the USB image completely and boots the newly provisioned 2-partition (FAT32 ESP +
       exFAT Data) virtual eMMC disk in 64-bit OVMF UEFI
     - Connects via Dropbear SSH to verify:
         * qemu-system-i386 --version reports "featuring qemu-3dfx@"
         * zero missing shared library dependencies on qemu-system-i386, libglide2x.so, crocus_dri.so
         * zram0 + xpswap.bin active, 2-partition eMMC mounted at /mnt/usb & /mnt/esp, VM running
     - Optionally verifies 32-bit IA32 UEFI boot (edk2-i386-code.fd -> BOOTIA32.EFI mixed-mode)
"""
import argparse
import base64
import json
import os
import platform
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
PROJ_DIR = os.path.dirname(SCRIPT_DIR)
BUILD_DIR = os.path.join(PROJ_DIR, "build")


def find_ovmf_x64():
    candidates = [
        "/opt/homebrew/share/qemu/edk2-x86_64-code.fd",
        "/usr/local/share/qemu/edk2-x86_64-code.fd",
        "/usr/share/OVMF/OVMF_CODE_4M.fd",
        "/usr/share/OVMF/OVMF_CODE.fd",
        "/usr/share/edk2/ovmf/OVMF_CODE.fd",
        "/usr/share/edk2-ovmf/x64/OVMF_CODE.4m.fd",
        "/usr/share/edk2-ovmf/x64/OVMF_CODE.fd",
        "/usr/share/qemu/OVMF.fd",
    ]
    return next((p for p in candidates if os.path.isfile(p)), None)


def find_ovmf_ia32():
    candidates = [
        "/opt/homebrew/share/qemu/edk2-i386-code.fd",
        "/usr/local/share/qemu/edk2-i386-code.fd",
        "/usr/share/OVMF/OVMF32_CODE_4M.fd",
        "/usr/share/edk2-ovmf/ia32/OVMF_CODE.fd",
    ]
    return next((p for p in candidates if os.path.isfile(p)), None)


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
    png = (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(bytes(raw_rows), 6))
        + chunk(b"IEND", b"")
    )
    with open(png_path, "wb") as f:
        f.write(png)
    return w, h, rgb


class QmpSession:
    def __init__(self, sock_path, timeout_s=20.0):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        deadline = time.time() + timeout_s
        while time.time() < deadline:
            try:
                self.sock.connect(sock_path)
                break
            except OSError:
                time.sleep(0.25)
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

    def screendump_png(self, png_path):
        w, h, _ = self.screendump_rgb(png_path)
        return w, h

    def screendump_rgb(self, png_path):
        ppm_path = png_path + ".ppm"
        self.call("screendump", {"filename": ppm_path})
        for _ in range(20):
            if os.path.isfile(ppm_path) and os.path.getsize(ppm_path) > 128:
                break
            time.sleep(0.1)
        w, h, rgb = ppm_to_png(ppm_path, png_path)
        os.unlink(ppm_path)
        return w, h, rgb

    def close(self):
        try:
            self.fp.close()
            self.sock.close()
        except OSError:
            pass


def inspect_hud_pixels(w, h, rgb):
    """Counts characteristic 16px HUD background, border, and cyan glyph pixels at y=0..15."""
    def near(px, target, tol=3):
        return (
            abs(px[0] - target[0]) <= tol
            and abs(px[1] - target[1]) <= tol
            and abs(px[2] - target[2]) <= tol
        )

    bg_cnt = 0
    fg_cnt = 0
    border_cnt = 0
    top_green_cnt = 0
    scene_green_cnt = 0

    for y in range(min(15, h)):
        row_off = y * w * 3
        for x in range(w):
            px = (rgb[row_off + x * 3], rgb[row_off + x * 3 + 1], rgb[row_off + x * 3 + 2])
            if near(px, (12, 24, 42)):
                bg_cnt += 1
            elif near(px, (90, 245, 220)):
                fg_cnt += 1
            elif near(px, (30, 120, 50), tol=5):
                top_green_cnt += 1

    if h > 15:
        row_off = 15 * w * 3
        for x in range(w):
            px = (rgb[row_off + x * 3], rgb[row_off + x * 3 + 1], rgb[row_off + x * 3 + 2])
            if near(px, (35, 95, 145)):
                border_cnt += 1

    for y in range(32, min(180, h)):
        row_off = y * w * 3
        for x in range(32, min(320, w)):
            px = (rgb[row_off + x * 3], rgb[row_off + x * 3 + 1], rgb[row_off + x * 3 + 2])
            if near(px, (30, 120, 50), tol=5):
                scene_green_cnt += 1

    return {
        "bg_cnt": bg_cnt,
        "fg_cnt": fg_cnt,
        "border_cnt": border_cnt,
        "top_green_cnt": top_green_cnt,
        "scene_green_cnt": scene_green_cnt,
    }


def build_gl_hud_probe_elf(sqfs_path, out_elf):
    """
    Builds a standalone x86_64 musl ELF64 test binary reproducing qemu-3dfx's
    multi-threaded mesapt lifecycle (main thread SDL_Renderer + SDL_PollEvent
    concurrent with worker Thread(Engine) SDL_GL_CreateContext + SDL_GL_SwapWindow):
      1. Verifies SDL_GL_SwapWindow leaves the 3D framebuffer & GL state 100% untouched.
      2. Verifies SDL_PollEvent emits ZERO synthetic SDL_WINDOWEVENT_EXPOSED events
         while the 3D context is active (even as /run/appliance_status.txt changes).
      3. Verifies /run/xp_target_res changes are deferred during active 3D and apply
         cleanly together with the 2D desktop HUD once the 3D context exits.
    """
    probe_c = r'''
typedef unsigned int Uint32;
typedef unsigned char Uint8;
typedef unsigned char GLboolean;
typedef unsigned int GLenum;
typedef unsigned int GLbitfield;
typedef int GLint;
typedef int GLsizei;
typedef unsigned int GLuint;
typedef float GLfloat;
typedef void SDL_Window;
typedef void SDL_Renderer;
typedef void *SDL_GLContext;
typedef unsigned long pthread_t;

typedef union {
    Uint32 type;
    struct {
        Uint32 type;
        Uint32 timestamp;
        Uint32 windowID;
        Uint8  event;
        Uint8  pad1;
        Uint8  pad2;
        Uint8  pad3;
        int    data1;
        int    data2;
    } window;
    unsigned char pad[64];
} SDL_Event;

extern int printf(const char *, ...);
extern int puts(const char *);
extern int fflush(void *);
extern int usleep(unsigned int);
extern int access(const char *, int);
extern void *fopen(const char *, const char *);
extern int fprintf(void *, const char *, ...);
extern int fclose(void *);
extern int pthread_create(pthread_t *, const void *, void *(*)(void *), void *);
extern int pthread_join(pthread_t, void **);

extern int SDL_Init(Uint32);
extern void SDL_Quit(void);
extern const char *SDL_GetError(void);
extern SDL_Window *SDL_CreateWindow(const char *, int, int, int, int, Uint32);
extern void SDL_DestroyWindow(SDL_Window *);
extern SDL_Renderer *SDL_CreateRenderer(SDL_Window *, int, Uint32);
extern void SDL_DestroyRenderer(SDL_Renderer *);
extern int SDL_SetRenderDrawColor(SDL_Renderer *, Uint8, Uint8, Uint8, Uint8);
extern int SDL_RenderClear(SDL_Renderer *);
extern void SDL_RenderPresent(SDL_Renderer *);
extern int SDL_GetRendererOutputSize(SDL_Renderer *, int *, int *);
extern int SDL_PollEvent(SDL_Event *);
extern int SDL_GL_SetAttribute(int, int);
extern SDL_GLContext SDL_GL_CreateContext(SDL_Window *);
extern int SDL_GL_MakeCurrent(SDL_Window *, SDL_GLContext);
extern void SDL_GL_DeleteContext(SDL_GLContext);
extern void SDL_GL_GetDrawableSize(SDL_Window *, int *, int *);
extern void *SDL_GL_GetProcAddress(const char *);
extern void SDL_GL_SwapWindow(SDL_Window *);

#define F_OK                        0
#define SDL_INIT_VIDEO              0x00000020U
#define SDL_WINDOW_OPENGL           0x00000002U
#define SDL_WINDOW_FULLSCREEN_DESK  0x00001001U
#define SDL_WINDOWEVENT             0x00000200U
#define SDL_WINDOWEVENT_EXPOSED     3U
#define SDL_GL_CONTEXT_MAJOR_VER    17
#define SDL_GL_CONTEXT_MINOR_VER    18

#define GL_COLOR_BUFFER_BIT         0x00004000U
#define GL_SCISSOR_TEST             0x0C11U
#define GL_SCISSOR_BOX              0x0C10U
#define GL_COLOR_WRITEMASK          0x0C23U
#define GL_UNPACK_ROW_LENGTH        0x0CF2U
#define GL_UNPACK_SKIP_ROWS         0x0CF3U
#define GL_UNPACK_SKIP_PIXELS       0x0CF4U
#define GL_UNPACK_ALIGNMENT         0x0CF5U
#define GL_TEXTURE_2D               0x0DE1U
#define GL_TEXTURE_BINDING_2D       0x8069U
#define GL_ACTIVE_TEXTURE           0x84E0U
#define GL_TEXTURE2                 0x84C2U
#define GL_PIXEL_UNPACK_BUFFER      0x88ECU
#define GL_PIXEL_UNPACK_BUFFER_BIND 0x88EFU
#define GL_READ_FRAMEBUFFER         0x8CA8U
#define GL_DRAW_FRAMEBUFFER         0x8CA9U
#define GL_READ_FBO_BINDING         0x8CAAU
#define GL_DRAW_FBO_BINDING         0x8CA6U
#define GL_STATIC_DRAW              0x88E4U

static SDL_Window *g_win = 0;
static volatile int g_ctx_created = 0;
static volatile int g_main_renderer_recreated = 0;
static volatile int g_engine_err = 0;
static volatile int g_engine_done = 0;

static void write_file_str(const char *path, const char *s) {
    void *fp = fopen(path, "w");
    if (fp) {
        fprintf(fp, "%s", s);
        fclose(fp);
    }
}

static void *engine_thread_fn(void *arg) {
    (void)arg;
    SDL_GLContext ctx = SDL_GL_CreateContext(g_win);
    if (!ctx) {
        printf("ERR Engine SDL_GL_CreateContext: %s\n", SDL_GetError());
        g_engine_err = 10;
        g_ctx_created = 1;
        return 0;
    }
    /* Match mglcntx_sdlgl Impl_CreateContext: release EGLSurface before MGLActivateHandler(0, 0) */
    (void)SDL_GL_MakeCurrent(g_win, 0);
    g_ctx_created = 1;

    while (!g_main_renderer_recreated) {
        usleep(10000);
    }
    /* Reclaim current context on Thread(Engine) just like wglMakeCurrent in mesapt */
    if (SDL_GL_MakeCurrent(g_win, ctx) != 0) {
        printf("ERR Engine 2nd SDL_GL_MakeCurrent: %s\n", SDL_GetError());
        g_engine_err = 12;
        return 0;
    }

    GLenum (*glGetError)(void) = SDL_GL_GetProcAddress("glGetError");
    void (*glClearColor)(GLfloat, GLfloat, GLfloat, GLfloat) = SDL_GL_GetProcAddress("glClearColor");
    void (*glClear)(GLbitfield) = SDL_GL_GetProcAddress("glClear");
    void (*glEnable)(GLenum) = SDL_GL_GetProcAddress("glEnable");
    void (*glDisable)(GLenum) = SDL_GL_GetProcAddress("glDisable");
    GLboolean (*glIsEnabled)(GLenum) = SDL_GL_GetProcAddress("glIsEnabled");
    void (*glScissor)(GLint, GLint, GLsizei, GLsizei) = SDL_GL_GetProcAddress("glScissor");
    void (*glColorMask)(GLboolean, GLboolean, GLboolean, GLboolean) = SDL_GL_GetProcAddress("glColorMask");
    void (*glActiveTexture)(GLenum) = SDL_GL_GetProcAddress("glActiveTexture");
    void (*glGenTextures)(GLsizei, GLuint *) = SDL_GL_GetProcAddress("glGenTextures");
    void (*glBindTexture)(GLenum, GLuint) = SDL_GL_GetProcAddress("glBindTexture");
    void (*glGenBuffers)(GLsizei, GLuint *) = SDL_GL_GetProcAddress("glGenBuffers");
    void (*glBindBuffer)(GLenum, GLuint) = SDL_GL_GetProcAddress("glBindBuffer");
    void (*glBufferData)(GLenum, long, const void *, GLenum) = SDL_GL_GetProcAddress("glBufferData");
    void (*glPixelStorei)(GLenum, GLint) = SDL_GL_GetProcAddress("glPixelStorei");
    void (*glGenFramebuffers)(GLsizei, GLuint *) = SDL_GL_GetProcAddress("glGenFramebuffers");
    void (*glBindFramebuffer)(GLenum, GLuint) = SDL_GL_GetProcAddress("glBindFramebuffer");
    void (*glGetIntegerv)(GLenum, GLint *) = SDL_GL_GetProcAddress("glGetIntegerv");
    void (*glGetBooleanv)(GLenum, GLboolean *) = SDL_GL_GetProcAddress("glGetBooleanv");

    GLuint dummy_tex = 0, dummy_pbo = 0, dummy_rfbo = 0;
    glGenTextures(1, &dummy_tex);
    glGenBuffers(1, &dummy_pbo);
    glGenFramebuffers(1, &dummy_rfbo);

    int init_w = 0, init_h = 0;
    SDL_GL_GetDrawableSize(g_win, &init_w, &init_h);

    for (int frame = 0; frame < 6; frame++) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(1, 1, 1, 1);
        glClearColor(30.0f / 255.0f, 120.0f / 255.0f, 50.0f / 255.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, dummy_tex);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, dummy_pbo);
        unsigned char junk[64] = {0};
        glBufferData(GL_PIXEL_UNPACK_BUFFER, sizeof(junk), junk, GL_STATIC_DRAW);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 77);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 5);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 3);
        glEnable(GL_SCISSOR_TEST);
        glScissor(32, 32, 120, 120);
        glColorMask(1, 0, 0, 1);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, dummy_rfbo);

        while (glGetError() != 0) {}

        SDL_GL_SwapWindow(g_win);

        GLenum err = glGetError();
        GLint act_tex = 0, tex2d = 0, pbo = 0, align = 0, rlen = 0, spx = 0, srow = 0;
        GLint sbox[4] = {0}, rfbo = 0, dfbo = -1;
        GLboolean cmask[4] = {0};
        glGetIntegerv(GL_ACTIVE_TEXTURE, &act_tex);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex2d);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BIND, &pbo);
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rlen);
        glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &spx);
        glGetIntegerv(GL_UNPACK_SKIP_ROWS, &srow);
        glGetIntegerv(GL_SCISSOR_BOX, sbox);
        glGetIntegerv(GL_READ_FBO_BINDING, &rfbo);
        glGetIntegerv(GL_DRAW_FBO_BINDING, &dfbo);
        glGetBooleanv(GL_COLOR_WRITEMASK, cmask);

        int cur_w = 0, cur_h = 0;
        SDL_GL_GetDrawableSize(g_win, &cur_w, &cur_h);
        if (cur_w != init_w || cur_h != init_h) {
            printf("ERR MID_3D_MODESET init=%dx%d cur=%dx%d\n", init_w, init_h, cur_w, cur_h);
            g_engine_err = 14;
            break;
        }

        if (err != 0 || act_tex != (GLint)GL_TEXTURE2 || tex2d != (GLint)dummy_tex ||
            pbo != (GLint)dummy_pbo || align != 1 || rlen != 77 || spx != 5 || srow != 3 ||
            !glIsEnabled(GL_SCISSOR_TEST) || sbox[0] != 32 || sbox[1] != 32 ||
            sbox[2] != 120 || sbox[3] != 120 || !cmask[0] || cmask[1] || cmask[2] || !cmask[3] ||
            rfbo != (GLint)dummy_rfbo || dfbo != 0) {
            printf("ERR GL_STATE_MISMATCH err=%u act=0x%x tex=%d pbo=%d align=%d rlen=%d sc=%d/%d/%d/%d rfbo=%d dfbo=%d\n",
                   err, act_tex, tex2d, pbo, align, rlen, sbox[0], sbox[1], sbox[2], sbox[3], rfbo, dfbo);
            g_engine_err = 15;
            break;
        }
        usleep(120000);
    }

    if (g_engine_err == 0) {
        write_file_str("/run/gl_probe_phase", "3D_READY\n");
        puts("GL_3D_UNTOUCHED_READY");
        fflush((void *)0);
        for (int w = 0; w < 120 && access("/run/gl_probe_release_3d", F_OK) != 0; w++) {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(1, 1, 1, 1);
            glClearColor(30.0f / 255.0f, 120.0f / 255.0f, 50.0f / 255.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            SDL_GL_SwapWindow(g_win);
            usleep(100000);
        }
    }

    (void)SDL_GL_MakeCurrent(g_win, 0);
    SDL_GL_DeleteContext(ctx);
    g_engine_done = 1;
    return 0;
}

int main(void) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        printf("ERR SDL_Init: %s\n", SDL_GetError());
        return 2;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VER, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VER, 0);
    g_win = SDL_CreateWindow("glprobe", 0, 0, 1280, 768,
                             SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN_DESK);
    if (!g_win) {
        printf("ERR SDL_CreateWindow: %s\n", SDL_GetError());
        return 3;
    }

    /* Phase 1: 2D SDL_Renderer desktop with HUD visible */
    SDL_Renderer *ren = SDL_CreateRenderer(g_win, -1, 0);
    if (!ren) {
        printf("ERR SDL_CreateRenderer1: %s\n", SDL_GetError());
        return 4;
    }
    SDL_SetRenderDrawColor(ren, 20, 40, 80, 255);
    SDL_RenderClear(ren);
    SDL_RenderPresent(ren);

    /* Phase 2: Emulate mglcntx_sdlgl.c (destroy 2D renderer -> Thread(Engine) creates 3D ctx ->
     * MGLActivateHandler(0, 0) recreates 2D renderer on main thread while Thread(Engine) swaps!) */
    SDL_DestroyRenderer(ren);
    ren = 0;

    pthread_t th;
    if (pthread_create(&th, 0, engine_thread_fn, 0) != 0) {
        puts("ERR pthread_create");
        return 5;
    }
    while (!g_ctx_created) {
        usleep(10000);
    }
    if (g_engine_err != 0) {
        pthread_join(th, 0);
        return g_engine_err;
    }

    ren = SDL_CreateRenderer(g_win, -1, 0);
    if (!ren) {
        printf("ERR SDL_CreateRenderer2: %s\n", SDL_GetError());
        return 6;
    }
    /* Release main thread's GL current context so Thread(Engine) owns g_win exclusively */
    (void)SDL_GL_MakeCurrent(g_win, 0);
    g_main_renderer_recreated = 1;

    /* Hammer SDL_PollEvent on main thread while mutating /run/appliance_status.txt and
     * requesting a mid-game resolution change (/run/xp_target_res = 1024x768) */
    int exposed_during_3d = 0;
    int tick = 0;
    while (!g_engine_done) {
        if (tick == 2) {
            write_file_str("/run/appliance_status.txt", "XpLinux-3D | MID_GAME_STATUS_UPDATE_1 | F12:HUD\n");
            write_file_str("/run/xp_target_res", "1024x768\n");
        } else if (tick == 5) {
            write_file_str("/run/appliance_status.txt", "XpLinux-3D | MID_GAME_STATUS_UPDATE_2 | F12:HUD\n");
        }
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_EXPOSED) {
                exposed_during_3d++;
            }
        }
        usleep(80000);
        tick++;
    }
    pthread_join(th, 0);

    if (g_engine_err != 0) {
        return g_engine_err;
    }
    if (exposed_during_3d != 0) {
        printf("ERR EXPOSED_DURING_3D_BUG count=%d\n", exposed_during_3d);
        return 16;
    }
    puts("NO_EXPOSE_DURING_3D_OK");
    puts("GL_STATE_PRESERVED_OK");
    fflush((void *)0);

    /* Phase 3: Recreate 2D desktop renderer after 3D exit; verify deferred 1024x768
     * mode switch and 2D desktop HUD both resume cleanly! */
    SDL_DestroyRenderer(ren);
    ren = SDL_CreateRenderer(g_win, -1, 0);
    if (!ren) {
        printf("ERR SDL_CreateRenderer3: %s\n", SDL_GetError());
        return 17;
    }
    for (int p = 0; p < 8; p++) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {}
        SDL_SetRenderDrawColor(ren, 40, 25, 70, 255);
        SDL_RenderClear(ren);
        SDL_RenderPresent(ren);
        usleep(80000);
    }
    int post_w = 0, post_h = 0;
    SDL_GetRendererOutputSize(ren, &post_w, &post_h);
    printf("POST_3D_2D_OUT=%dx%d\n", post_w, post_h);
    puts("POST_3D_2D_HUD_READY");
    fflush((void *)0);
    write_file_str("/run/gl_probe_phase", "2D_READY\n");

    for (int w = 0; w < 100 && access("/run/gl_probe_quit", F_OK) != 0; w++) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {}
        SDL_SetRenderDrawColor(ren, 40, 25, 70, 255);
        SDL_RenderClear(ren);
        SDL_RenderPresent(ren);
        usleep(100000);
    }

    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(g_win);
    SDL_Quit();
    return 0;
}
'''
    crt_c = r'''
extern int main(int, char **, char **);
extern int __libc_start_main(int (*)(int, char **, char **), int, char **,
                             void (*)(void), void (*)(void), void (*)(void));
void _start_c(long *p) {
    int argc = (int)p[0];
    char **argv = (char **)(p + 1);
    __libc_start_main(main, argc, argv, 0, 0, 0);
}
__attribute__((naked)) void _start(void) {
    __asm__ volatile(
        "xor %rbp, %rbp\n"
        "mov %rsp, %rdi\n"
        "and $-16, %rsp\n"
        "call _start_c\n"
    );
}
'''
    tmp_b = tempfile.mkdtemp(prefix="xp3d_glprobe_")
    try:
        subprocess.run(
            ["7z", "x", "-y", f"-o{tmp_b}", sqfs_path, "lib/ld-musl-x86_64.so.1", "usr/lib/libSDL2-2.0.so.0"],
            check=True,
            stdout=subprocess.DEVNULL,
        )
        p_src = os.path.join(tmp_b, "probe.c")
        c_src = os.path.join(tmp_b, "crt.c")
        p_obj = os.path.join(tmp_b, "probe.o")
        c_obj = os.path.join(tmp_b, "crt.o")
        with open(p_src, "w") as f:
            f.write(probe_c)
        with open(c_src, "w") as f:
            f.write(crt_c)

        cc = shutil.which("clang") or shutil.which("cc")
        lld = (
            shutil.which("ld.lld")
            or os.path.expanduser("~/.rustup/toolchains/stable-aarch64-apple-darwin/lib/rustlib/aarch64-apple-darwin/bin/rust-lld")
        )
        if platform.system() == "Linux" and platform.machine() == "x86_64" and shutil.which("gcc"):
            subprocess.run(
                [
                    "gcc", "-O2", "-nostdlib", p_src, c_src,
                    "-Wl,--dynamic-linker,/lib/ld-musl-x86_64.so.1",
                    os.path.join(tmp_b, "lib/ld-musl-x86_64.so.1"),
                    os.path.join(tmp_b, "usr/lib/libSDL2-2.0.so.0"),
                    "-o", out_elf,
                ],
                check=True,
            )
        else:
            subprocess.run([cc, "-target", "x86_64-unknown-linux-musl", "-fPIC", "-O2", "-c", p_src, "-o", p_obj], check=True)
            subprocess.run([cc, "-target", "x86_64-unknown-linux-musl", "-fPIC", "-O2", "-c", c_src, "-o", c_obj], check=True)
            link_cmd = [lld]
            if lld.endswith("rust-lld"):
                link_cmd += ["-flavor", "gnu"]
            link_cmd += [
                "-dynamic-linker", "/lib/ld-musl-x86_64.so.1",
                "-o", out_elf, c_obj, p_obj,
                os.path.join(tmp_b, "lib/ld-musl-x86_64.so.1"),
                os.path.join(tmp_b, "usr/lib/libSDL2-2.0.so.0"),
            ]
            subprocess.run(link_cmd, check=True)
    finally:
        shutil.rmtree(tmp_b, ignore_errors=True)


def make_tiny_bootable_guest_disk(dst_path, size_mb=16):
    """Creates a minimal 16 MiB MBR disk with a tiny 16-bit x86 real-mode boot banner for fast VM boot tests."""
    with open(dst_path, "wb") as f:
        f.truncate(size_mb * 1024 * 1024)
        # Simple 16-bit BIOS boot sector printing "XpLinux-3D Test Guest Ready" via INT 10h and HLT loop
        msg = b"XpLinux-3D Guest Test Disk Booted OK!\r\n"
        code = bytearray(
            b"\x31\xc0\x8e\xd8\x8e\xc0\xbe\x1e\x7c"  # xor ax,ax; mov ds,ax; mov es,ax; mov si,0x7c1e
            b"\xac\x08\xc0\x74\x09\xb4\x0e\xbb\x07\x00\xcd\x10\xeb\xf2"  # lodsb; test al,al; jz hlt; int 10h; jmp
            b"\xf4\xeb\xfd"  # hlt; jmp $-1
        )
        assert len(code) <= 0x1E
        code.extend(b"\x90" * (0x1E - len(code)))
        code.extend(msg + b"\x00")
        code.extend(b"\x00" * (510 - len(code)))
        code.extend(b"\x55\xaa")
        f.seek(0)
        f.write(code)


def verify_driver_iso(iso_path):
    print(f"[*] Auditing Windows XP 3D Driver ISO: {iso_path} ({os.path.getsize(iso_path)//1024} KiB)")
    listing = ""
    if shutil.which("7z"):
        listing = subprocess.check_output(["7z", "l", iso_path], text=True)
    elif shutil.which("bsdtar"):
        listing = subprocess.check_output(["bsdtar", "-tf", iso_path], text=True)
    else:
        raise RuntimeError("Need 7z or bsdtar to inspect xp_3dfx_drivers.iso")

    low = listing.lower()
    expected = [
        "opengl/opengl32.dll",
        "glide/glide.dll",
        "glide/glide2x.dll",
        "glide/glide3x.dll",
        "glide/fxptl.sys",
        "glide/instdrv.exe",
        "wined3d_dx/wined3d.dll",
        "wined3d_dx/d3d8.dll",
        "wined3d_dx/d3d9.dll",
        "wined3d_dx/ddraw.dll",
        "demo/wglgears.exe",
        "demo/wglinfo.exe",
        "install_3d_drivers.bat",
        "test_3d_gears.bat",
    ]
    for item in expected:
        norm = item.replace("/", os.sep).lower()
        if item not in low and norm not in low:
            raise AssertionError(f"Missing expected file '{item}' inside xp_3dfx_drivers.iso!\n{listing}")

    # Verify PE32 Import Directory links Windows XP's built-in msvcrt.dll (zero UCRT api-ms-win-crt-* or libgcc DLLs!)
    tmp_iso = tempfile.mkdtemp(prefix="xp3d_iso_audit_")
    try:
        if shutil.which("7z"):
            subprocess.run(["7z", "x", "-y", f"-o{tmp_iso}", iso_path], check=True, stdout=subprocess.DEVNULL)
        else:
            subprocess.run(["bsdtar", "-xf", iso_path, "-C", tmp_iso], check=True)
        for root, _, files in os.walk(tmp_iso):
            for fn in files:
                if not fn.lower().endswith((".dll", ".exe", ".sys")):
                    continue
                b = open(os.path.join(root, fn), "rb").read()
                pe_off = struct.unpack_from("<I", b, 0x3C)[0]
                opt_off = pe_off + 24
                magic, = struct.unpack_from("<H", b, opt_off)
                num_sec, = struct.unpack_from("<H", b, pe_off + 6)
                opt_sz, = struct.unpack_from("<H", b, pe_off + 20)
                sec_off = opt_off + opt_sz
                secs = [struct.unpack_from("<IIII", b, sec_off + i * 40 + 8) for i in range(num_sec)]
                def r2o(rva):
                    for vsz, srva, rsz, ptr in secs:
                        if srva <= rva < srva + max(vsz, rsz):
                            return ptr + (rva - srva)
                    return None
                imp_rva, _ = struct.unpack_from("<II", b, opt_off + (96 if magic == 0x10B else 112) + 8)
                ioff = r2o(imp_rva) if imp_rva else None
                while ioff is not None:
                    ilt, _, _, name_rva, iat = struct.unpack_from("<IIIII", b, ioff)
                    if not (ilt or name_rva or iat):
                        break
                    noff = r2o(name_rva)
                    dlow = b[noff : b.index(b"\x00", noff)].decode("ascii", "replace").lower()
                    if dlow.startswith(("api-ms-win-", "libgcc_s_")) or "ucrt" in dlow:
                        raise AssertionError(f"{fn} imports non-Windows-XP DLL {dlow}!")
                    ioff += 20
    finally:
        shutil.rmtree(tmp_iso, ignore_errors=True)
    print("    [OK] Verified all 14 OpenGL, 3Dfx Glide, WineD3D DX8/9, and 3D Gears PE32 files target Windows XP msvcrt.dll!")


def build_fat32_usb_image(usb_raw, files_map, total_mb=380):
    """Creates a bootable MBR FAT32 USB disk image rootlessly on macOS (hdiutil) or Linux (mtools)."""
    if platform.system() == "Darwin":
        dmg_tmp = usb_raw + ".dmg"
        if os.path.exists(dmg_tmp):
            os.unlink(dmg_tmp)
        subprocess.run(
            ["hdiutil", "create", "-size", f"{total_mb}m", "-fs", "MS-DOS FAT32", "-volname", "XP3DUSB", "-layout", "MBRSPUD", dmg_tmp],
            stdout=subprocess.DEVNULL,
            check=True,
        )
        mnt_out = subprocess.check_output(["hdiutil", "attach", "-nobrowse", dmg_tmp], text=True)
        dev_node = mnt_out.splitlines()[0].split()[0]
        vol_path = None
        for line in mnt_out.splitlines():
            if "/Volumes/" in line:
                vol_path = line[line.index("/Volumes/") :].strip()
                break
        assert vol_path, f"Could not parse mounted volume from hdiutil:\n{mnt_out}"
        try:
            for rel_dst, src_file in files_map.items():
                full_dst = os.path.join(vol_path, *rel_dst.split("/"))
                os.makedirs(os.path.dirname(full_dst), exist_ok=True)
                shutil.copyfile(src_file, full_dst)
            subprocess.run(["dot_clean", "-m", vol_path], stderr=subprocess.DEVNULL, check=False)
            subprocess.run(["sync"], check=True)
        finally:
            subprocess.run(["hdiutil", "detach", dev_node, "-force"], stdout=subprocess.DEVNULL, check=True)
        shutil.move(dmg_tmp, usb_raw)
    else:
        part_offset = 1048576
        with open(usb_raw, "wb") as f:
            f.truncate(total_mb * 1024 * 1024)
        sfdisk = shutil.which("sfdisk") or "/sbin/sfdisk"
        subprocess.run(
            [sfdisk, usb_raw],
            input=b"label: dos\nstart=2048, type=c, bootable\n",
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=True,
        )
        total_sectors = ((total_mb * 1024 * 1024) - part_offset) // 512
        mkfs_vfat = shutil.which("mkfs.vfat") or "/sbin/mkfs.vfat"
        subprocess.run(
            [mkfs_vfat, "-F", "32", "-n", "XP3DUSB", "--offset=2048", usb_raw, str(total_sectors // 2)],
            stdout=subprocess.DEVNULL,
            check=True,
        )
        img_part = f"{usb_raw}@@{part_offset}"
        made_dirs = set()
        for rel_dst, src_file in files_map.items():
            parts = rel_dst.split("/")[:-1]
            cur = ""
            for p in parts:
                cur = f"{cur}/{p}"
                if cur not in made_dirs:
                    subprocess.run(["mmd", "-i", img_part, f"::{cur}"], check=True)
                    made_dirs.add(cur)
            subprocess.run(["mcopy", "-i", img_part, src_file, f"::/{rel_dst}"], check=True)


def build_two_part_mbr_usb_image(usb_raw, guest_img, wifi_cfg, marker_txt, total_mb=460):
    """
    Creates a realistic 2-partition MBR USB disk image (Partition 1 = FAT32 ESP,
    Partition 2 = exFAT Data) and stages it via ./copy_to_usb.sh.
    Uses unique volume names (XP3DTSTEFI / XP3DTSTDAT) so it never collides with mounted USBs.
    """
    if platform.system() == "Darwin":
        if os.path.exists(usb_raw):
            os.unlink(usb_raw)
        with open(usb_raw, "wb") as f:
            f.truncate(total_mb * 1024 * 1024)
        att_out = subprocess.check_output(
            ["hdiutil", "attach", "-imagekey", "diskimage-class=CRawDiskImage", "-nomount", usb_raw],
            text=True,
        )
        whole_dev = att_out.strip().splitlines()[0].split()[0]
        try:
            subprocess.run(
                [
                    "diskutil", "partitionDisk", whole_dev,
                    "MBR",
                    "FAT32", "XP3DTSTEFI", "96M",
                    "ExFAT", "XP3DTSTDAT", "R",
                ],
                stdout=subprocess.DEVNULL,
                check=True,
            )
            esp_vol = "/Volumes/XP3DTSTEFI"
            dat_vol = "/Volumes/XP3DTSTDAT"
            assert os.path.ismount(esp_vol) and os.path.ismount(dat_vol), (
                f"Expected test volumes mounted at {esp_vol} and {dat_vol}"
            )
            shutil.copyfile(guest_img, os.path.join(dat_vol, "winxp.img"))
            shutil.copyfile(wifi_cfg, os.path.join(esp_vol, "wifi.txt"))
            with open(os.path.join(dat_vol, "source_marker.txt"), "w") as mf:
                mf.write(marker_txt + "\n")
            subprocess.run(
                [os.path.join(PROJ_DIR, "copy_to_usb.sh"), esp_vol, dat_vol],
                check=True,
            )
            subprocess.run(["dot_clean", "-m", esp_vol], stderr=subprocess.DEVNULL, check=False)
            subprocess.run(["dot_clean", "-m", dat_vol], stderr=subprocess.DEVNULL, check=False)
            subprocess.run(["sync"], check=True)
        finally:
            subprocess.run(["hdiutil", "detach", whole_dev, "-force"], stdout=subprocess.DEVNULL, check=True)
    else:
        marker_file = usb_raw + ".marker"
        grub_cfg = usb_raw + ".grub.cfg"
        with open(marker_file, "w") as mf:
            mf.write(marker_txt + "\n")
        with open(grub_cfg, "w") as gf:
            gf.write(
                "set default=0\nset timeout=1\n"
                "insmod part_gpt\ninsmod part_msdos\ninsmod fat\ninsmod exfat\ninsmod probe\n"
                "set xp_esp_uuid=\"\"\nset xp_esp_partuuid=\"\"\n"
                "probe --set=xp_esp_uuid --fs-uuid $root\n"
                "probe --set=xp_esp_partuuid --part-uuid $root\n"
                "menuentry 'XpLinux-3D IA32' {\n"
                "  linux /EFI/LINUX3D/vmlinuz console=tty0 quiet loglevel=3 xplinux_esp_uuid=$xp_esp_uuid xplinux_esp_partuuid=$xp_esp_partuuid\n"
                "  initrd /EFI/LINUX3D/initrd.img\n}\n"
            )
        fmap = {
            "EFI/BOOT/BOOTX64.EFI": os.path.join(BUILD_DIR, "BOOTX64.EFI"),
            "EFI/LINUX3D/XPLINUX3D.EFI": os.path.join(BUILD_DIR, "XPLINUX3D.EFI"),
            "EFI/LINUX3D/xplinux3d.sqfs": os.path.join(BUILD_DIR, "xplinux3d.sqfs"),
            "xp_3dfx_drivers.iso": os.path.join(BUILD_DIR, "xp_3dfx_drivers.iso"),
            "wifi.txt": wifi_cfg,
            "winxp.img": guest_img,
            "source_marker.txt": marker_file,
        }
        for fn, dst in [
            ("BOOTIA32.EFI", "EFI/BOOT/BOOTIA32.EFI"),
            ("vmlinuz", "EFI/LINUX3D/vmlinuz"),
            ("initrd.img", "EFI/LINUX3D/initrd.img"),
        ]:
            p = os.path.join(BUILD_DIR, fn)
            if os.path.isfile(p):
                fmap[dst] = p
        if "EFI/BOOT/BOOTIA32.EFI" in fmap:
            fmap["EFI/BOOT/grub.cfg"] = grub_cfg
        build_fat32_usb_image(usb_raw, fmap, total_mb=total_mb)


def run_ssh_cmd(port, cmd_str, ssh_pass="xp", timeout_s=90.0):
    deadline = time.time() + timeout_s
    last_out = ""
    while time.time() < deadline:
        pid, fd = pty.fork()
        if pid == 0:
            os.execvp(
                "ssh",
                [
                    "ssh",
                    "-o", "StrictHostKeyChecking=no",
                    "-o", "UserKnownHostsFile=/dev/null",
                    "-o", "ConnectTimeout=3",
                    "-p", str(port),
                    "root@127.0.0.1",
                    cmd_str + '; printf "__SSH_RC_%s=%d\\n" "VAL" "$?"',
                ],
            )
        outb = b""
        sent_pw = False
        t0 = time.time()
        while time.time() - t0 < max(5.0, deadline - time.time()):
            r, _, _ = select.select([fd], [], [], 0.25)
            if r:
                try:
                    chunk = os.read(fd, 4096)
                except OSError:
                    break
                if not chunk:
                    break
                outb += chunk
                low = outb.lower()
                if not sent_pw and b"password:" in low:
                    os.write(fd, (ssh_pass + "\n").encode())
                    sent_pw = True
                if b"__SSH_RC_VAL=" in outb:
                    break
        try:
            os.close(fd)
        except OSError:
            pass
        try:
            os.waitpid(pid, 0)
        except ChildProcessError:
            pass

        txt = outb.decode("utf-8", errors="replace")
        last_out = txt
        if "__SSH_RC_VAL=" in txt:
            rc_str = txt.split("__SSH_RC_VAL=")[-1].strip().splitlines()[0].strip()
            return int(rc_str), txt
        time.sleep(1.5)
    raise RuntimeError(f"SSH command timed out on port {port}. Last output:\n{last_out}")


def get_qemu_accel():
    if platform.system() == "Linux" and platform.machine() == "x86_64" and os.access("/dev/kvm", os.R_OK | os.W_OK):
        return ["-enable-kvm", "-cpu", "host"]
    return ["-accel", "tcg,thread=multi", "-cpu", "qemu64,+ssse3,+sse4.1,+sse4.2"]


def main():
    ap = argparse.ArgumentParser(description="XpLinux-3D + 8 GB eMMC Installer End-to-End OVMF Verification")
    ap.add_argument("--screenshots-dir", default=os.path.join(PROJ_DIR, "build"), help="Directory to save PNG screenshots")
    ap.add_argument("--skip-ia32", action="store_true", help="Skip 32-bit IA32 UEFI eMMC boot check")
    args = ap.parse_args()

    req_files = {
        "BOOTX64.EFI": os.path.join(BUILD_DIR, "BOOTX64.EFI"),
        "XPLINUX3D.EFI": os.path.join(BUILD_DIR, "XPLINUX3D.EFI"),
        "xplinux3d.sqfs": os.path.join(BUILD_DIR, "xplinux3d.sqfs"),
        "xp_3dfx_drivers.iso": os.path.join(BUILD_DIR, "xp_3dfx_drivers.iso"),
    }
    for name, path in req_files.items():
        if not os.path.isfile(path):
            sys.exit(f"ERROR: Missing build/{name} ({path}). Run ./build_all.sh first.")

    verify_driver_iso(req_files["xp_3dfx_drivers.iso"])

    ovmf_x64 = find_ovmf_x64()
    if not ovmf_x64:
        sys.exit("ERROR: Could not find 64-bit OVMF firmware (edk2-x86_64-code.fd / OVMF_CODE.fd).")

    os.makedirs(args.screenshots_dir, exist_ok=True)
    tmp_dir = tempfile.mkdtemp(prefix="xp3d_test_")
    try:
        guest_img = os.path.join(tmp_dir, "winxp.img")
        make_tiny_bootable_guest_disk(guest_img, size_mb=16)

        wifi_cfg = os.path.join(tmp_dir, "wifi.txt")
        with open(wifi_cfg, "w") as f:
            f.write("SSID=\nPSK=\nRAM_MB=256\nMOUSE=tablet\nSAFE_VIDEO=0\nSSH_PASS=xp\n")

        bootia32 = os.path.join(BUILD_DIR, "BOOTIA32.EFI")
        usb_raw = os.path.join(tmp_dir, "usb_boot_2part_mbr.raw")
        emmc_raw = os.path.join(tmp_dir, "virtual_emmc_gpt.raw")

        print("[*] Building 2-partition MBR USB test image (FAT32 ESP + exFAT Data) via copy_to_usb.sh...")
        build_two_part_mbr_usb_image(usb_raw, guest_img, wifi_cfg, "FRESH_USB_V2", total_mb=460)

        # Create blank 1024 MiB virtual internal eMMC target disk (/dev/mmcblk0 via sdhci-pci)
        with open(emmc_raw, "wb") as f:
            f.truncate(1024 * 1024 * 1024)

        accel = get_qemu_accel()
        boot_wait_s = 130.0 if accel[0] == "-accel" else 45.0

        def boot_and_inspect(label, ovmf_fd, drive_args, ssh_cmd, screenshot_name=None, cmd_timeout_s=None):
            print(f"\n=== {label} ===")
            ssh_port = pick_free_tcp_port()
            qmp_sock = os.path.join(tmp_dir, f"qmp_{ssh_port}.sock")
            cmd = [
                "qemu-system-x86_64",
                "-machine", "q35",
                *accel,
                "-smp", "4",
                "-m", "1024M",
                "-drive", f"if=pflash,format=raw,readonly=on,file={ovmf_fd}",
                *drive_args,
                "-netdev", f"user,id=n0,hostfwd=tcp:127.0.0.1:{ssh_port}-:22",
                "-device", "virtio-net-pci,netdev=n0",
                "-vga", "std",
                "-display", "none",
                "-qmp", f"unix:{qmp_sock},server=on,wait=off",
            ]
            proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            qmp = QmpSession(qmp_sock)
            try:
                if screenshot_name == "xp3d_ovmf_boot_menu.png":
                    time.sleep(2.5)
                    menu_png = os.path.join(args.screenshots_dir, screenshot_name)
                    qmp.screendump_png(menu_png)
                    print(f"    [+] Captured UEFI Boot Selector screenshot: {menu_png}")

                rc, out = run_ssh_cmd(ssh_port, ssh_cmd, timeout_s=(cmd_timeout_s or boot_wait_s))
                print(out)
                if screenshot_name and screenshot_name != "xp3d_ovmf_boot_menu.png":
                    time.sleep(2.0)
                    png_p = os.path.join(args.screenshots_dir, screenshot_name)
                    qmp.screendump_png(png_p)
                    print(f"    [+] Captured screenshot: {png_p}")
                return rc, out
            finally:
                qmp.call("quit")
                qmp.close()
                proc.wait(timeout=15)

        # ======================================================================
        # TEST 1: Boot 2-Part MBR USB (usb-storage /dev/sda) + Install to eMMC image
        # ======================================================================
        rc1, out1 = boot_and_inspect(
            "[TEST 1/6] Booting 2-Part MBR USB (/dev/sda) & Provisioning eMMC Image",
            ovmf_x64,
            [
                "-drive", f"if=none,id=emmc0,file={emmc_raw},format=raw",
                "-device", "virtio-blk-pci,drive=emmc0",
                "-device", "qemu-xhci,id=xhci0",
                "-drive", f"if=none,id=usb0,file={usb_raw},format=raw",
                "-device", "usb-storage,bus=xhci0.0,drive=usb0,bootindex=1",
            ],
            (
                "cat /run/boot_disk /run/boot_esp_dev /run/boot_data_dev && "
                "/usr/bin/qemu-system-i386 --version && "
                "/lib/ld-musl-x86_64.so.1 --list /usr/bin/qemu-system-i386 && "
                "/lib/ld-musl-x86_64.so.1 --list /usr/lib/libglide2x.so && "
                "/lib/ld-musl-x86_64.so.1 --list /usr/lib/dri/crocus_dri.so && "
                "/usr/bin/install-to-emmc --yes --target-disk /dev/vda --swap-mb 128 && "
                "mkdir -p /run/t_esp /run/t_dat && "
                "mount /dev/vda1 /run/t_esp && mount /dev/vda2 /run/t_dat && "
                "echo STALE_EMMC_V1 > /run/t_dat/source_marker.txt && "
                "printf 'SSID=\\nPSK=\\nRAM_MB=320\\nMOUSE=tablet\\nSAFE_VIDEO=0\\nSSH_PASS=xp\\n' > /run/t_esp/wifi.txt && "
                "sync && umount /run/t_esp /run/t_dat"
            ),
            screenshot_name="xp3d_ovmf_boot_menu.png",
            cmd_timeout_s=180.0,
        )
        assert rc1 == 0, f"TEST 1 failed with rc={rc1}"
        assert "/dev/sda" in out1, "Expected USB boot disk /dev/sda!"
        assert "featuring qemu-3dfx@" in out1, "Patched qemu-system-i386 missing qemu-3dfx signature!"
        assert "Error loading shared library" not in out1 and "not found" not in out1
        assert "[SUCCESS] XpLinux-3D + Windows XP SP3 is installed on /dev/vda!" in out1
        print("    [OK] Installed GPT eMMC image and stamped STALE_EMMC_V1 / RAM_MB=320 onto eMMC!")

        # ======================================================================
        # TEST 2: Hardware Race (X64 UEFI) — Boot USB (/dev/sda) with Stale eMMC (/dev/mmcblk0) Attached!
        # ======================================================================
        rc2, out2 = boot_and_inspect(
            "[TEST 2/6] X64 UEFI Hardware Race: Boot USB (/dev/sda) while Stale Internal eMMC (/dev/mmcblk0) Enumerates First",
            ovmf_x64,
            [
                "-device", "sdhci-pci,id=sdhci0",
                "-drive", f"if=none,id=emmc0,file={emmc_raw},format=raw",
                "-device", "sd-card,drive=emmc0",
                "-device", "qemu-xhci,id=xhci0",
                "-drive", f"if=none,id=usb0,file={usb_raw},format=raw",
                "-device", "usb-storage,bus=xhci0.0,drive=usb0,bootindex=1",
            ],
            (
                "echo BOOT_DISK=$(cat /run/boot_disk) && "
                "echo BOOT_ESP=$(cat /run/boot_esp_dev) && "
                "echo BOOT_DATA=$(cat /run/boot_data_dev) && "
                "echo MARKER=$(cat /mnt/usb/source_marker.txt) && "
                "echo RAM_MB=$(cat /run/xp_ram_mb) && "
                "ls -l /dev/mmcblk0p1 /dev/mmcblk0p2 && "
                "mkdir -p /run/chk_dat && mount -o ro /dev/mmcblk0p2 /run/chk_dat && "
                "echo EMMC_MARKER_ON_MMCBLK0=$(cat /run/chk_dat/source_marker.txt) && "
                "umount /run/chk_dat"
            ),
        )
        assert rc2 == 0, f"TEST 2 failed with rc={rc2}"
        assert "BOOT_DISK=/dev/sda" in out2, f"Expected BOOT_DISK=/dev/sda, got:\n{out2}"
        assert "MARKER=FRESH_USB_V2" in out2, f"USB boot wrongly mounted stale eMMC!\n{out2}"
        assert "EMMC_MARKER_ON_MMCBLK0=STALE_EMMC_V1" in out2
        assert "RAM_MB=256" in out2, f"USB boot wrongly loaded eMMC wifi.txt (320) instead of USB wifi.txt (256)!\n{out2}"
        print("    [OK] X64 UEFI USB boot cleanly ignored stale /dev/mmcblk0!")

        # ======================================================================
        # TEST 3: Dual-Disk Boot Order A (X64 UEFI) — Both Disks Bootable (USB bootindex=1, eMMC bootindex=2)
        #         Also verifies install-to-emmc --update sources from booted USB (/dev/sda) and updates eMMC!
        # ======================================================================
        rc3, out3 = boot_and_inspect(
            "[TEST 3/6] X64 UEFI Dual-Bootable Order A: USB (bootindex=1) + Stale eMMC (bootindex=2) + Update eMMC from USB",
            ovmf_x64,
            [
                "-drive", f"if=none,id=emmc0,file={emmc_raw},format=raw",
                "-device", "virtio-blk-pci,drive=emmc0,bootindex=2",
                "-device", "qemu-xhci,id=xhci0",
                "-drive", f"if=none,id=usb0,file={usb_raw},format=raw",
                "-device", "usb-storage,bus=xhci0.0,drive=usb0,bootindex=1",
            ],
            (
                "echo BOOT_DISK=$(cat /run/boot_disk) && "
                "echo MARKER=$(cat /mnt/usb/source_marker.txt) && "
                "echo RAM_MB=$(cat /run/xp_ram_mb) && "
                "/usr/bin/install-to-emmc --update --keep-image --yes --target-disk /dev/vda && "
                "mkdir -p /run/chk_esp /run/chk_dat && mount /dev/vda1 /run/chk_esp && mount /dev/vda2 /run/chk_dat && "
                "echo EMMC_WIFI_RAM=$(grep '^RAM_MB=' /run/chk_esp/wifi.txt) && "
                "echo STALE_EMMC_V1 > /run/chk_dat/source_marker.txt && sync && "
                "umount /run/chk_esp /run/chk_dat"
            ),
            cmd_timeout_s=180.0,
        )
        assert rc3 == 0, f"TEST 3 failed with rc={rc3}"
        assert "BOOT_DISK=/dev/sda" in out3 and "MARKER=FRESH_USB_V2" in out3 and "RAM_MB=256" in out3
        assert "EMMC_WIFI_RAM=RAM_MB=320" in out3, "Expected install-to-emmc --update to preserve eMMC wifi.txt!"
        assert "[SUCCESS] Update complete." in out3
        print("    [OK] X64 UEFI Boot Order A (USB first) mounted /dev/sda AND updated eMMC from USB!")

        # ======================================================================
        # TEST 4: Dual-Disk Boot Order B (X64 UEFI) — Swap Boot Order (eMMC bootindex=1, USB bootindex=2)
        # ======================================================================
        rc4, out4 = boot_and_inspect(
            "[TEST 4/6] X64 UEFI Dual-Bootable Order B: eMMC (bootindex=1) + Attached USB (bootindex=2)",
            ovmf_x64,
            [
                "-drive", f"if=none,id=emmc0,file={emmc_raw},format=raw",
                "-device", "virtio-blk-pci,drive=emmc0,bootindex=1",
                "-device", "qemu-xhci,id=xhci0",
                "-drive", f"if=none,id=usb0,file={usb_raw},format=raw",
                "-device", "usb-storage,bus=xhci0.0,drive=usb0,bootindex=2",
            ],
            (
                "echo BOOT_DISK=$(cat /run/boot_disk) && "
                "echo BOOT_ESP=$(cat /run/boot_esp_dev) && "
                "echo BOOT_DATA=$(cat /run/boot_data_dev) && "
                "echo MARKER=$(cat /mnt/usb/source_marker.txt) && "
                "echo RAM_MB=$(cat /run/xp_ram_mb) && "
                "test -x /usr/bin/clean-emmc && test -L /usr/bin/wipe-emmc && "
                "if /usr/bin/clean-emmc --yes --target-disk /dev/vda >/run/refuse.log 2>&1; then echo REFUSE_BUG; exit 1; fi && "
                "grep -q 'SAFETY REFUSAL' /run/refuse.log && echo REFUSAL_ACTIVE_BOOT_OK && "
                "if /usr/bin/clean-emmc --yes --target-disk /dev/vda1 >/run/part_refuse.log 2>&1; then echo PART_REFUSE_BUG; exit 1; fi && "
                "grep -q 'not a whole disk' /run/part_refuse.log && echo REFUSAL_PARTITION_OK && "
                "ls -l /dev/vda1 /dev/vda2 && "
                "cat /proc/swaps && ps | grep qemu-system-i386"
            ),
            screenshot_name="xp3d_emmc_standalone_boot.png",
        )
        assert rc4 == 0, f"TEST 4 failed with rc={rc4}"
        assert "BOOT_DISK=/dev/vda" in out4, f"Expected BOOT_DISK=/dev/vda, got:\n{out4}"
        assert "MARKER=STALE_EMMC_V1" in out4, f"eMMC boot wrongly mounted attached USB!\n{out4}"
        assert "RAM_MB=320" in out4, f"eMMC boot wrongly loaded USB wifi.txt instead of eMMC wifi.txt!\n{out4}"
        assert "REFUSAL_ACTIVE_BOOT_OK" in out4 and "REFUSAL_PARTITION_OK" in out4, (
            f"Expected clean-emmc safety refusal when booted from target disk!\n{out4}"
        )
        assert "zram0" in out4
        print("    [OK] X64 UEFI Boot Order B mounted eMMC AND verified clean-emmc safety refusal on active boot disk!")

        # ======================================================================
        # TEST 5 & 6: 32-bit IA32 UEFI Dual-Disk in BOTH Boot Orders!
        # ======================================================================
        ovmf_ia32 = find_ovmf_ia32()
        if not args.skip_ia32 and ovmf_ia32 and os.path.isfile(bootia32):
            rc5, out5 = boot_and_inspect(
                "[TEST 5/6] IA32 32-bit UEFI Order A: Boot USB (/dev/sda, bootindex=1) + Stale eMMC (/dev/mmcblk0 + /dev/vda)",
                ovmf_ia32,
                [
                    "-drive", f"if=none,id=emmc0,file={emmc_raw},format=raw",
                    "-device", "virtio-blk-pci,drive=emmc0,bootindex=2",
                    "-device", "qemu-xhci,id=xhci0",
                    "-drive", f"if=none,id=usb0,file={usb_raw},format=raw",
                    "-device", "usb-storage,bus=xhci0.0,drive=usb0,bootindex=1",
                ],
                (
                    "uname -m && "
                    "echo BOOT_DISK=$(cat /run/boot_disk) && "
                    "echo MARKER=$(cat /mnt/usb/source_marker.txt) && "
                    "echo RAM_MB=$(cat /run/xp_ram_mb) && "
                    "cat /proc/cmdline"
                ),
            )
            assert rc5 == 0 and "x86_64" in out5
            assert "BOOT_DISK=/dev/sda" in out5 and "MARKER=FRESH_USB_V2" in out5 and "RAM_MB=256" in out5
            print("    [OK] IA32 32-bit UEFI Boot Order A (USB first) mounted USB (/dev/sda, FRESH_USB_V2)!")

            rc6, out6 = boot_and_inspect(
                "[TEST 6/6] IA32 32-bit UEFI Order B: Boot eMMC (bootindex=1) + Attached USB (bootindex=2)",
                ovmf_ia32,
                [
                    "-drive", f"if=none,id=emmc0,file={emmc_raw},format=raw",
                    "-device", "virtio-blk-pci,drive=emmc0,bootindex=1",
                    "-device", "qemu-xhci,id=xhci0",
                    "-drive", f"if=none,id=usb0,file={usb_raw},format=raw",
                    "-device", "usb-storage,bus=xhci0.0,drive=usb0,bootindex=2",
                ],
                (
                    "uname -m && "
                    "echo BOOT_DISK=$(cat /run/boot_disk) && "
                    "echo MARKER=$(cat /mnt/usb/source_marker.txt) && "
                    "echo RAM_MB=$(cat /run/xp_ram_mb) && "
                    "cat /proc/cmdline"
                ),
            )
            assert rc6 == 0 and "x86_64" in out6
            assert "BOOT_DISK=/dev/vda" in out6 and "MARKER=STALE_EMMC_V1" in out6 and "RAM_MB=320" in out6
            print("    [OK] IA32 32-bit UEFI Boot Order B (eMMC first with USB attached) mounted eMMC (/dev/vda, STALE_EMMC_V1)!")

        # ======================================================================
        # TEST 7: Live 3D SDL2 KMSDRM Top HUD Bar (2D SDL_RenderPresent + F12 Toggle
        #         + Ctrl+Alt+F12 VT4 Menu + 3D OpenGL SDL_GL_SwapWindow State Torture)
        # ======================================================================
        print("\n=== [TEST 7/7] Live 3D SDL2 KMSDRM Top Status HUD Bar (2D + 3D OpenGL + F12 Toggle) ===")
        gl_probe_elf = os.path.join(tmp_dir, "gl_hud_probe")
        build_gl_hud_probe_elf(req_files["xplinux3d.sqfs"], gl_probe_elf)
        gl_probe_b64 = base64.b64encode(open(gl_probe_elf, "rb").read()).decode("ascii")

        ssh_port7 = pick_free_tcp_port()
        qmp_sock7 = os.path.join(tmp_dir, f"qmp_{ssh_port7}.sock")
        cmd7 = [
            "qemu-system-x86_64",
            "-machine", "q35",
            *accel,
            "-smp", "4",
            "-m", "1024M",
            "-drive", f"if=pflash,format=raw,readonly=on,file={ovmf_x64}",
            "-drive", f"if=none,id=emmc0,file={emmc_raw},format=raw",
            "-device", "virtio-blk-pci,drive=emmc0,bootindex=1",
            "-netdev", f"user,id=n0,hostfwd=tcp:127.0.0.1:{ssh_port7}-:22",
            "-device", "virtio-net-pci,netdev=n0",
            "-device", "virtio-vga,xres=1920,yres=1080",
            "-device", "virtio-keyboard-pci",
            "-display", "none",
            "-qmp", f"unix:{qmp_sock7},server=on,wait=off",
        ]
        proc7 = subprocess.Popen(cmd7, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        qmp7 = QmpSession(qmp_sock7)
        try:
            rc7a, out7a = run_ssh_cmd(
                ssh_port7,
                (
                    "for i in $(seq 1 30); do "
                    "  [ -f /run/xp_active_res ] && [ -f /run/xp_video_mode ] && [ -f /run/appliance_status.txt ] && pidof qemu-system-i386 >/dev/null && break; "
                    "  sleep 1; "
                    "done && "
                    "echo ACTIVE_RES=$(cat /run/xp_active_res) && "
                    "echo VIDEO_MODE=$(cat /run/xp_video_mode) && "
                    "echo SHOW_HUD=$(cat /run/xp_show_hud) && "
                    "echo STATUS_LINE=$(cat /run/appliance_status.txt) && "
                    "grep -m1 libxp3d_kms_fix.so /proc/$(pidof qemu-system-i386)/maps"
                ),
                timeout_s=boot_wait_s,
            )
            print(out7a)
            assert rc7a == 0, f"TEST 7A SSH failed with rc={rc7a}"
            assert "ACTIVE_RES=1920x1080" in out7a and ":1920x1080)" in out7a, (
                f"Expected 3D:KMSDRM(...:1920x1080) video mode, got:\n{out7a}"
            )
            assert "F12:HUD" in out7a and "Ctrl+Alt+F12:Menu" in out7a
            assert "libxp3d_kms_fix.so" in out7a

            # Wait for nested QEMU guest BIOS/boot sector to present its first 2D frame with HUD on
            hud_on_png = os.path.join(args.screenshots_dir, "xp3d_kmsdrm_2d_hud_on.png")
            stats_on = None
            for _ in range(25):
                w7, h7, rgb7 = qmp7.screendump_rgb(hud_on_png)
                stats_on = inspect_hud_pixels(w7, h7, rgb7)
                if stats_on["border_cnt"] >= w7 // 2 and stats_on["fg_cnt"] >= 80:
                    break
                time.sleep(1.0)
            print(f"    [+] 2D KMSDRM HUD ON ({w7}x{h7}): {stats_on} -> {hud_on_png}")
            assert (w7, h7) == (1920, 1080), f"Expected native auto EDID 1920x1080 at boot, got {w7}x{h7}"
            assert stats_on["border_cnt"] >= int(w7 * 0.9), f"Missing HUD 1px border at y=15: {stats_on}"
            assert stats_on["bg_cnt"] >= w7 * 8, f"Missing HUD dark background at y=0..14: {stats_on}"
            assert stats_on["fg_cnt"] >= 80, f"Missing HUD cyan 8x16 glyph pixels: {stats_on}"

            # Press bare F12 once -> HUD must hide (no double-toggle, stay on tty1)
            qmp7.call("send-key", {"keys": [{"type": "qcode", "data": "f12"}], "hold-time": 60})
            time.sleep(1.5)
            rc7b, out7b = run_ssh_cmd(
                ssh_port7,
                "echo SHOW_AFTER_F12_1=$(cat /run/xp_show_hud) && echo ACTIVE_VT=$(cat /sys/class/tty/tty0/active)",
                timeout_s=30.0,
            )
            print(out7b)
            assert rc7b == 0 and "SHOW_AFTER_F12_1=0" in out7b and "ACTIVE_VT=tty1" in out7b

            hud_off_png = os.path.join(args.screenshots_dir, "xp3d_kmsdrm_2d_hud_off.png")
            stats_off = None
            for _ in range(10):
                w7, h7, rgb7 = qmp7.screendump_rgb(hud_off_png)
                stats_off = inspect_hud_pixels(w7, h7, rgb7)
                if stats_off["border_cnt"] == 0 and stats_off["fg_cnt"] == 0:
                    break
                time.sleep(0.5)
            print(f"    [+] 2D KMSDRM HUD OFF after F12 ({w7}x{h7}): {stats_off} -> {hud_off_png}")
            assert stats_off["border_cnt"] == 0 and stats_off["fg_cnt"] == 0, (
                f"HUD bar still visible after bare F12 hide: {stats_off}"
            )

            # Press bare F12 again -> HUD must re-appear immediately even on idle guest screen
            qmp7.call("send-key", {"keys": [{"type": "qcode", "data": "f12"}], "hold-time": 60})
            time.sleep(1.5)
            rc7c, out7c = run_ssh_cmd(
                ssh_port7,
                "echo SHOW_AFTER_F12_2=$(cat /run/xp_show_hud) && echo ACTIVE_VT=$(cat /sys/class/tty/tty0/active)",
                timeout_s=30.0,
            )
            print(out7c)
            assert rc7c == 0 and "SHOW_AFTER_F12_2=1" in out7c and "ACTIVE_VT=tty1" in out7c

            hud_re_png = os.path.join(args.screenshots_dir, "xp3d_kmsdrm_2d_hud_toggled_on.png")
            stats_re = None
            for _ in range(10):
                w7, h7, rgb7 = qmp7.screendump_rgb(hud_re_png)
                stats_re = inspect_hud_pixels(w7, h7, rgb7)
                if stats_re["border_cnt"] >= int(w7 * 0.9) and stats_re["fg_cnt"] >= 80:
                    break
                time.sleep(0.5)
            print(f"    [+] 2D KMSDRM HUD RE-SHOWN after 2nd F12 ({w7}x{h7}): {stats_re} -> {hud_re_png}")
            assert stats_re["border_cnt"] >= int(w7 * 0.9) and stats_re["fg_cnt"] >= 80

            # Wait briefly for QEMU's main thread to finish the 1080p llvmpipe redraw under TCG,
            # then press Ctrl+Alt+F12 -> must switch to tty4 interactive menu WITHOUT toggling /run/xp_show_hud!
            run_ssh_cmd(
                ssh_port7,
                "QP=$(pidof qemu-system-i386); for i in $(seq 1 15); do [ \"$(cat /proc/$QP/wchan 2>/dev/null)\" != \"futex_do_wait\" ] && break; usleep 300000; done",
                timeout_s=15.0,
            )
            qmp7.call(
                "send-key",
                {
                    "keys": [
                        {"type": "qcode", "data": "ctrl"},
                        {"type": "qcode", "data": "alt"},
                        {"type": "qcode", "data": "f12"},
                    ],
                    "hold-time": 120,
                },
            )
            out7d = ""
            rc7d = 1
            for _ in range(15):
                time.sleep(0.5)
                rc7d, out7d = run_ssh_cmd(
                    ssh_port7,
                    "echo SHOW_ON_TTY4=$(cat /run/xp_show_hud) && echo ACTIVE_VT=$(cat /sys/class/tty/tty0/active)",
                    timeout_s=30.0,
                )
                if rc7d == 0 and "ACTIVE_VT=tty4" in out7d:
                    break
            print(out7d)
            assert rc7d == 0 and "SHOW_ON_TTY4=1" in out7d and "ACTIVE_VT=tty4" in out7d

            # Verify xp_hud.sh --list-modes enumerates connected DRM modes dynamically
            rc_modes, out_modes = run_ssh_cmd(ssh_port7, "/usr/bin/xp_hud.sh --list-modes", timeout_s=20.0)
            mode_lines = [ln.strip() for ln in out_modes.splitlines() if ln.strip() and not ln.startswith("Warning:")]
            print("    [+] DRM modes from xp_hud.sh:", ", ".join(mode_lines))
            assert rc_modes == 0
            for exp_m in ("auto", "1920x1080", "1280x768", "1024x768", "800x600"):
                assert exp_m in mode_lines, f"Expected mode {exp_m} in xp_hud.sh --list-modes:\n{out_modes}"

            # Drive interactive [R] Display resolution menu on tty4 via real keyboard input:
            # press 'r' -> pick the numbered menu item for '1280x768' + Enter -> 'x' + Enter to return to tty1!
            def send_qcodes(seq, delay_s=0.08):
                for qc in seq:
                    qmp7.call("send-key", {"keys": [{"type": "qcode", "data": qc}], "hold-time": 50})
                    time.sleep(delay_s)

            time.sleep(1.0)
            send_qcodes(["r"])
            menu_idx_str = ""
            for _ in range(12):
                time.sleep(0.4)
                rc_rm, out_rm = run_ssh_cmd(
                    ssh_port7,
                    "test -s /run/drm_modes_menu.txt && awk '$0==\"1280x768\"{print \"MENU_IDX=\" NR}' /run/drm_modes_menu.txt",
                    timeout_s=15.0,
                )
                if rc_rm == 0 and "MENU_IDX=" in out_rm:
                    for ln in out_rm.splitlines():
                        if ln.startswith("MENU_IDX="):
                            menu_idx_str = ln.split("=", 1)[1].strip()
                    if menu_idx_str:
                        break
            assert menu_idx_str.isdigit(), f"Interactive [R] menu did not list 1280x768 on tty4! out:\n{out_rm}"

            send_qcodes([c for c in menu_idx_str] + ["ret"])
            time.sleep(0.8)
            send_qcodes(["x", "ret"])

            out7d_back = ""
            rc7d_back = 1
            for _ in range(12):
                time.sleep(0.5)
                rc7d_back, out7d_back = run_ssh_cmd(
                    ssh_port7,
                    (
                        "echo ACTIVE_VT_BACK=$(cat /sys/class/tty/tty0/active) && "
                        "echo TARGET_RES=$(cat /run/xp_target_res 2>/dev/null) && "
                        "echo ACTIVE_RES=$(cat /run/xp_active_res 2>/dev/null) && "
                        "echo VIDEO_MODE=$(cat /run/xp_video_mode 2>/dev/null) && "
                        "grep '^VIDEO_MODE=' /mnt/esp/wifi.txt /mnt/usb/wifi.txt 2>/dev/null || true"
                    ),
                    timeout_s=30.0,
                )
                if rc7d_back == 0 and "ACTIVE_VT_BACK=tty1" in out7d_back and "ACTIVE_RES=1280x768" in out7d_back:
                    break
            print(out7d_back)
            assert rc7d_back == 0 and "ACTIVE_VT_BACK=tty1" in out7d_back
            assert "TARGET_RES=1280x768" in out7d_back and "VIDEO_MODE=1280x768" in out7d_back
            assert ":1280x768)" in out7d_back, f"Expected /run/xp_video_mode to report 1280x768:\n{out7d_back}"

            res_1280_png = os.path.join(args.screenshots_dir, "xp3d_kmsdrm_live_1280x768.png")
            w_1280, h_1280 = 0, 0
            stats_1280 = None
            for _ in range(12):
                w_1280, h_1280, rgb_1280 = qmp7.screendump_rgb(res_1280_png)
                stats_1280 = inspect_hud_pixels(w_1280, h_1280, rgb_1280)
                if (w_1280, h_1280) == (1280, 768) and stats_1280["border_cnt"] >= int(1280 * 0.9) and stats_1280["fg_cnt"] >= 80:
                    break
                time.sleep(0.5)
            print(f"    [+] Live KMSDRM switched 1920x1080 -> {w_1280}x{h_1280} from tty4 [R] menu (#{menu_idx_str}): {stats_1280} -> {res_1280_png}")
            assert (w_1280, h_1280) == (1280, 768), f"Expected KMS scanout 1280x768, got {w_1280}x{h_1280}"
            assert stats_1280["border_cnt"] >= int(1280 * 0.9) and stats_1280["fg_cnt"] >= 80

            # Also verify live KMSDRM switch while ALREADY on tty1 (idle 2D guest: 1280x768 -> 1024x768 -> auto(1920x1080) -> 1280x768)
            rc_sw2, out_sw2 = run_ssh_cmd(ssh_port7, "/usr/bin/xp_hud.sh --set-resolution 1024x768", timeout_s=20.0)
            assert rc_sw2 == 0 and "VIDEO_MODE=1024x768" in out_sw2
            res_1024_png = os.path.join(args.screenshots_dir, "xp3d_kmsdrm_live_1024x768.png")
            w_1024, h_1024 = 0, 0
            stats_1024 = None
            for _ in range(14):
                time.sleep(0.4)
                w_1024, h_1024, rgb_1024 = qmp7.screendump_rgb(res_1024_png)
                stats_1024 = inspect_hud_pixels(w_1024, h_1024, rgb_1024)
                if (w_1024, h_1024) == (1024, 768) and stats_1024["border_cnt"] >= int(1024 * 0.9) and stats_1024["fg_cnt"] >= 80:
                    break
            print(f"    [+] Live on-tty1 KMSDRM switch 1280x768 -> {w_1024}x{h_1024}: {stats_1024} -> {res_1024_png}")
            assert (w_1024, h_1024) == (1024, 768), f"Expected live KMS scanout 1024x768, got {w_1024}x{h_1024}"
            assert stats_1024["border_cnt"] >= int(1024 * 0.9) and stats_1024["fg_cnt"] >= 80

            rc_auto, out_auto = run_ssh_cmd(ssh_port7, "/usr/bin/xp_hud.sh --set-resolution auto", timeout_s=20.0)
            assert rc_auto == 0 and "VIDEO_MODE=auto" in out_auto
            w_auto, h_auto = 0, 0
            for _ in range(14):
                time.sleep(0.4)
                w_auto, h_auto, _ = qmp7.screendump_rgb(hud_on_png)
                if (w_auto, h_auto) == (1920, 1080):
                    break
            print(f"    [+] Live on-tty1 KMSDRM switch 1024x768 -> auto ({w_auto}x{h_auto}) OK!")
            assert (w_auto, h_auto) == (1920, 1080), f"Expected auto to restore 1920x1080, got {w_auto}x{h_auto}"

            # Set to 1280x768 so TEST 7E (3D OpenGL) & TEST 8 (cold boot persistence) verify non-native mode!
            rc_sw3, out_sw3 = run_ssh_cmd(ssh_port7, "/usr/bin/xp_hud.sh --set-resolution 1280x768 && sync", timeout_s=20.0)
            assert rc_sw3 == 0 and "VIDEO_MODE=1280x768" in out_sw3
            for _ in range(12):
                time.sleep(0.4)
                w_chk, h_chk, _ = qmp7.screendump_rgb(res_1280_png)
                if (w_chk, h_chk) == (1280, 768):
                    break
            assert (w_chk, h_chk) == (1280, 768)

            # Verify multi-threaded 3D OpenGL (Thread(Engine) SDL_GL_CreateContext + SDL_GL_SwapWindow
            # concurrent with main-thread SDL_Renderer + SDL_PollEvent):
            #   1. 3D framebuffer (including y=0..15) and GL state remain 100% untouched,
            #   2. Zero synthetic SDL_WINDOWEVENT_EXPOSED events fire during active 3D,
            #   3. Mid-game /run/xp_target_res (1024x768) is deferred during 3D and applies cleanly
            #      together with the 2D desktop HUD once the 3D context closes!
            run_ssh_cmd(ssh_port7, "rm -f /run/gl_probe.b64 /run/gl_probe_phase /run/gl_probe_release_3d /run/gl_probe_quit", timeout_s=20.0)
            for off in range(0, len(gl_probe_b64), 3000):
                chunk = gl_probe_b64[off : off + 3000]
                rc_u, _ = run_ssh_cmd(ssh_port7, f"printf '%s' '{chunk}' >> /run/gl_probe.b64", timeout_s=20.0)
                assert rc_u == 0
            rc7e, out7e = run_ssh_cmd(
                ssh_port7,
                (
                    "base64 -d /run/gl_probe.b64 > /run/gl_hud_probe && "
                    "chmod +x /run/gl_hud_probe && "
                    "echo '1 0' > /run/xp_show_hud && "
                    "touch /run/emmc_install_hold && "
                    "KMS_IDX=$(sed -n 's/.*card\\([0-9]*\\).*/\\1/p' /run/xp_video_mode) && "
                    "kill $(pidof xp_status_updater.sh) $(pidof net_manager.sh) 2>/dev/null || true; "
                    "kill $(pidof qemu-system-i386) 2>/dev/null || true; "
                    "for i in 1 2 3 4 5; do pidof qemu-system-i386 >/dev/null || break; sleep 1; done && "
                    "chvt 1 && "
                    "setsid sh -c 'exec </dev/tty1 >/run/gl_probe.log 2>&1; "
                    "exec env SDL_VIDEODRIVER=kmsdrm SDL_RENDER_DRIVER=opengl SDL_KMSDRM_DEVICE_INDEX=\"'\"$KMS_IDX\"'\" "
                    "LD_PRELOAD=/usr/lib/libxp3d_kms_fix.so /run/gl_hud_probe' </dev/null >/dev/null 2>&1 & "
                    "for i in $(seq 1 35); do grep -qE 'GL_3D_UNTOUCHED_READY|ERR' /run/gl_probe.log 2>/dev/null && break; sleep 0.5; done; "
                    "cat /run/gl_probe.log"
                ),
                timeout_s=45.0,
            )
            print(out7e)
            assert rc7e == 0 and "GL_3D_UNTOUCHED_READY" in out7e and "ERR" not in out7e, (
                f"Multi-threaded 3D OpenGL Thread(Engine) check failed!\n{out7e}"
            )

            gl_hud_png = os.path.join(args.screenshots_dir, "xp3d_kmsdrm_3d_gl_untouched.png")
            w_gl, h_gl, rgb_gl = qmp7.screendump_rgb(gl_hud_png)
            stats_gl = inspect_hud_pixels(w_gl, h_gl, rgb_gl)
            print(f"    [+] 3D OpenGL Thread(Engine) Untouched Swap ({w_gl}x{h_gl}): {stats_gl} -> {gl_hud_png}")
            assert (w_gl, h_gl) == (1280, 768), f"Expected mid-3D scanout to remain 1280x768 (deferring 1024x768), got {w_gl}x{h_gl}"
            assert stats_gl["border_cnt"] == 0 and stats_gl["fg_cnt"] == 0, (
                f"Expected 3D SDL_GL_SwapWindow to leave top 16px untouched (no HUD overlay), got: {stats_gl}"
            )
            assert stats_gl["top_green_cnt"] >= w_gl * 12, f"Expected pure 3D scene green in top 16px: {stats_gl}"
            assert stats_gl["scene_green_cnt"] >= 10000, f"Missing 3D OpenGL green rendered scene: {stats_gl}"

            # Now close the 3D context and verify 2D desktop HUD + deferred 1024x768 resolution apply cleanly!
            rc7f, out7f = run_ssh_cmd(
                ssh_port7,
                (
                    "touch /run/gl_probe_release_3d && "
                    "for i in $(seq 1 30); do grep -qE 'POST_3D_2D_HUD_READY|ERR' /run/gl_probe.log 2>/dev/null && break; sleep 0.4; done; "
                    "cat /run/gl_probe.log"
                ),
                timeout_s=30.0,
            )
            print(out7f)
            assert rc7f == 0 and "NO_EXPOSE_DURING_3D_OK" in out7f and "GL_STATE_PRESERVED_OK" in out7f, (
                f"Expected zero synthetic EXPOSED events during 3D and preserved GL state!\n{out7f}"
            )
            assert "POST_3D_2D_OUT=1024x768" in out7f and "POST_3D_2D_HUD_READY" in out7f, (
                f"Expected deferred 1024x768 switch + 2D HUD recovery after 3D exit!\n{out7f}"
            )

            post3d_png = os.path.join(args.screenshots_dir, "xp3d_kmsdrm_post3d_2d_hud.png")
            w_p2d, h_p2d, rgb_p2d = qmp7.screendump_rgb(post3d_png)
            stats_p2d = inspect_hud_pixels(w_p2d, h_p2d, rgb_p2d)
            print(f"    [+] Post-3D 2D Desktop HUD + Deferred Mode ({w_p2d}x{h_p2d}): {stats_p2d} -> {post3d_png}")
            assert (w_p2d, h_p2d) == (1024, 768), f"Expected post-3D KMS scanout 1024x768, got {w_p2d}x{h_p2d}"
            assert stats_p2d["border_cnt"] >= int(1024 * 0.9) and stats_p2d["fg_cnt"] >= 80, (
                f"Expected 2D desktop HUD bar to resume cleanly after 3D exit: {stats_p2d}"
            )

            # Persist VIDEO_MODE=1280x768 in wifi.txt for TEST 8 cold-boot persistence check
            rc_sw4, out_sw4 = run_ssh_cmd(
                ssh_port7,
                "touch /run/gl_probe_quit && /usr/bin/xp_hud.sh --set-resolution 1280x768 && sync",
                timeout_s=20.0,
            )
            assert rc_sw4 == 0 and "VIDEO_MODE=1280x768" in out_sw4
            print("    [OK] Verified untouched multi-threaded 3D swaps, zero mid-3D EXPOSED races, and clean 2D HUD + deferred resolution recovery!")
        finally:
            qmp7.call("quit")
            qmp7.close()
            proc7.wait(timeout=15)

        # ======================================================================
        # TEST 8: Cold-Boot KMSDRM Resolution Persistence + Bare F10 Shell + [M] Mouse + [O] Poweroff
        # ======================================================================
        print("\n=== [TEST 8/9] Cold-Boot KMSDRM 1280x768 + Bare F10 Shell + [M] Mouse Mode + [O] Menu Shutdown ===")
        ssh_port8 = pick_free_tcp_port()
        qmp_sock8 = os.path.join(tmp_dir, f"qmp_{ssh_port8}.sock")
        cmd8 = [
            "qemu-system-x86_64",
            "-machine", "q35",
            *accel,
            "-smp", "4",
            "-m", "1024M",
            "-drive", f"if=pflash,format=raw,readonly=on,file={ovmf_x64}",
            "-drive", f"if=none,id=emmc0,file={emmc_raw},format=raw",
            "-device", "virtio-blk-pci,drive=emmc0,bootindex=1",
            "-netdev", f"user,id=n0,hostfwd=tcp:127.0.0.1:{ssh_port8}-:22",
            "-device", "virtio-net-pci,netdev=n0",
            "-device", "virtio-vga,xres=1920,yres=1080",
            "-device", "virtio-keyboard-pci",
            "-display", "none",
            "-qmp", f"unix:{qmp_sock8},server=on,wait=off",
        ]
        proc8 = subprocess.Popen(cmd8, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        qmp8 = QmpSession(qmp_sock8)
        try:
            rc8, out8 = run_ssh_cmd(
                ssh_port8,
                (
                    "for i in $(seq 1 30); do "
                    "  [ -f /run/xp_active_res ] && [ -S /run/qmp.sock ] && pidof qemu-system-i386 >/dev/null && break; "
                    "  sleep 1; "
                    "done && "
                    "echo TARGET_RES=$(cat /run/xp_target_res 2>/dev/null) && "
                    "echo ACTIVE_RES=$(cat /run/xp_active_res 2>/dev/null) && "
                    "echo VIDEO_MODE=$(cat /run/xp_video_mode 2>/dev/null) && "
                    "echo INIT_VT=$(cat /sys/class/tty/tty0/active 2>/dev/null)"
                ),
                timeout_s=boot_wait_s,
            )
            print(out8)
            assert rc8 == 0
            assert "TARGET_RES=1280x768" in out8 and "ACTIVE_RES=1280x768" in out8 and ":1280x768)" in out8

            boot_1280_png = os.path.join(args.screenshots_dir, "xp3d_kmsdrm_coldboot_1280x768.png")
            w8, h8 = 0, 0
            stats8 = None
            for _ in range(20):
                w8, h8, rgb8 = qmp8.screendump_rgb(boot_1280_png)
                stats8 = inspect_hud_pixels(w8, h8, rgb8)
                if (w8, h8) == (1280, 768) and stats8["border_cnt"] >= int(1280 * 0.9) and stats8["fg_cnt"] >= 80:
                    break
                time.sleep(0.5)
            print(f"    [+] Cold-boot KMSDRM started directly at {w8}x{h8} (overriding 1920x1080 native EDID): {stats8} -> {boot_1280_png}")
            assert (w8, h8) == (1280, 768), f"Expected cold-boot 1280x768, got {w8}x{h8}"
            assert stats8["border_cnt"] >= int(1280 * 0.9) and stats8["fg_cnt"] >= 80
            print("    [OK] Verified VIDEO_MODE=1280x768 persists in wifi.txt and boots directly into 1280x768 KMS scanout!")

            def send_qcodes8(seq, delay_s=0.08):
                for qc in seq:
                    qmp8.call("send-key", {"keys": [{"type": "qcode", "data": qc}], "hold-time": 60})
                    time.sleep(delay_s)

            # 8B. Bare F10 on tty1 -> opens interactive tty2 Hypervisor Root Shell; 2nd bare F10 -> returns to tty1!
            qmp8.call("send-key", {"keys": [{"type": "qcode", "data": "f10"}], "hold-time": 80})
            out_f10_shell = ""
            for _ in range(15):
                time.sleep(0.4)
                rc_f10, out_f10_shell = run_ssh_cmd(
                    ssh_port8,
                    "echo ACTIVE_VT=$(cat /sys/class/tty/tty0/active)",
                    timeout_s=20.0,
                )
                if rc_f10 == 0 and "ACTIVE_VT=tty2" in out_f10_shell:
                    break
            assert "ACTIVE_VT=tty2" in out_f10_shell, (
                f"Bare F10 failed to switch to tty2 root shell!\n{out_f10_shell}"
            )
            # Prove the tty2 root shell is live & interactive by typing 'touch /run/f10' + Enter via real keyboard!
            time.sleep(0.3)
            send_qcodes8(["t", "o", "u", "c", "h", "spc", "slash", "r", "u", "n", "slash", "f", "1", "0", "ret"], delay_s=0.05)
            out_f10_cmd = ""
            for _ in range(10):
                time.sleep(0.3)
                rc_fc, out_f10_cmd = run_ssh_cmd(ssh_port8, "test -f /run/f10 && echo TTY2_SHELL_EXEC_OK", timeout_s=15.0)
                if rc_fc == 0 and "TTY2_SHELL_EXEC_OK" in out_f10_cmd:
                    break
            print("    [+] Bare F10 -> interactive tty2 root shell check:", out_f10_cmd.strip())
            assert "TTY2_SHELL_EXEC_OK" in out_f10_cmd, f"tty2 root shell did not execute typed command!\n{out_f10_cmd}"

            time.sleep(0.4)
            qmp8.call("send-key", {"keys": [{"type": "qcode", "data": "f10"}], "hold-time": 80})
            out_f10_back = ""
            for _ in range(15):
                time.sleep(0.4)
                rc_fb, out_f10_back = run_ssh_cmd(
                    ssh_port8,
                    "echo ACTIVE_VT=$(cat /sys/class/tty/tty0/active)",
                    timeout_s=20.0,
                )
                if rc_fb == 0 and "ACTIVE_VT=tty1" in out_f10_back:
                    break
            assert "ACTIVE_VT=tty1" in out_f10_back, f"2nd bare F10 failed to return to tty1!\n{out_f10_back}"
            print("    [OK] Verified bare F10 toggles cleanly tty1 (XP) <-> tty2 (Hypervisor Root Shell)!")

            # 8C. Interactive [M] mouse switcher on tty4 + QMP query-mice + Ctrl+Alt+M sync!
            rc_m0, out_m0 = run_ssh_cmd(
                ssh_port8,
                (
                    "echo MODE0=$(cat /run/xp_mouse_mode) && "
                    "/usr/bin/xp3d_hotkeyd --qmp-cmd '{\"execute\":\"query-mice\"}' /run/qmp.sock"
                ),
                timeout_s=20.0,
            )
            assert rc_m0 == 0 and "MODE0=tablet" in out_m0 and "QEMU HID Tablet" in out_m0, (
                f"Expected initial USB HID Tablet in QMP query-mice:\n{out_m0}"
            )

            qmp8.call(
                "send-key",
                {
                    "keys": [
                        {"type": "qcode", "data": "ctrl"},
                        {"type": "qcode", "data": "alt"},
                        {"type": "qcode", "data": "f12"},
                    ],
                    "hold-time": 120,
                },
            )
            for _ in range(15):
                time.sleep(0.4)
                rc_vt4, out_vt4 = run_ssh_cmd(ssh_port8, "cat /sys/class/tty/tty0/active", timeout_s=15.0)
                if rc_vt4 == 0 and "tty4" in out_vt4:
                    break
            assert "tty4" in out_vt4, f"Expected tty4 after Ctrl+Alt+F12, got: {out_vt4}"

            time.sleep(1.0)
            send_qcodes8(["m"])
            time.sleep(0.6)
            send_qcodes8(["2", "ret"])
            time.sleep(0.8)
            send_qcodes8(["x", "ret"])

            out_mps2 = ""
            for _ in range(15):
                time.sleep(0.5)
                rc_m1, out_mps2 = run_ssh_cmd(
                    ssh_port8,
                    (
                        "echo VT=$(cat /sys/class/tty/tty0/active) && "
                        "echo MODE1=$(cat /run/xp_mouse_mode) && "
                        "echo CFG1=$(grep '^MOUSE=' /mnt/esp/wifi.txt) && "
                        "echo STAT1=$(cat /run/appliance_status.txt) && "
                        "/usr/bin/xp3d_hotkeyd --qmp-cmd '{\"execute\":\"query-mice\"}' /run/qmp.sock"
                    ),
                    timeout_s=20.0,
                )
                if rc_m1 == 0 and "VT=tty1" in out_mps2 and "MODE1=ps2" in out_mps2 and "M:PS2" in out_mps2:
                    break
            print("    [+] After [M] -> 2 (PS/2):\n" + out_mps2.strip())
            assert "VT=tty1" in out_mps2 and "MODE1=ps2" in out_mps2 and "CFG1=MOUSE=ps2" in out_mps2
            assert "QEMU HID Tablet" not in out_mps2, f"Expected xp_tablet0 deleted via QMP:\n{out_mps2}"
            assert "M:PS2" in out_mps2

            # Now press Ctrl+Alt+M on tty1 -> must read /run/xp_mouse_mode (ps2) and toggle back to tablet!
            qmp8.call(
                "send-key",
                {
                    "keys": [
                        {"type": "qcode", "data": "ctrl"},
                        {"type": "qcode", "data": "alt"},
                        {"type": "qcode", "data": "m"},
                    ],
                    "hold-time": 120,
                },
            )
            out_mtab = ""
            for _ in range(15):
                time.sleep(0.4)
                rc_m2, out_mtab = run_ssh_cmd(
                    ssh_port8,
                    (
                        "echo MODE2=$(cat /run/xp_mouse_mode) && "
                        "/usr/bin/xp3d_hotkeyd --qmp-cmd '{\"execute\":\"query-mice\"}' /run/qmp.sock"
                    ),
                    timeout_s=20.0,
                )
                if rc_m2 == 0 and "MODE2=tablet" in out_mtab and "QEMU HID Tablet" in out_mtab:
                    break
            print("    [+] After Ctrl+Alt+M sync toggle back to tablet:\n" + out_mtab.strip())
            assert "MODE2=tablet" in out_mtab and "QEMU HID Tablet" in out_mtab
            print("    [OK] Verified [M] menu live QMP mouse switch (Tablet <-> PS/2), wifi.txt persistence, and Ctrl+Alt+M sync!")

            # 8D0. Verify unexpected QEMU crash (SIGSEGV -> rc=139) does NOT force poweroff -f,
            # logs diagnostics to /mnt/usb/xplinux3d_qemu.log, restores tty1, and relaunches cleanly!
            rc_cr, out_cr = run_ssh_cmd(
                ssh_port8,
                (
                    "touch /run/xp_crash_hold && "
                    "OLD_QP=$(pidof qemu-system-i386) && "
                    "kill -SEGV $OLD_QP && "
                    "for i in $(seq 1 15); do [ -f /run/xp_last_crash_rc ] && break; sleep 0.4; done && "
                    "echo LAST_CRASH_RC=$(cat /run/xp_last_crash_rc 2>/dev/null) && "
                    "/usr/bin/xp3d_hotkeyd --restore-tty /dev/tty1 && echo RESTORE_TTY_OK && "
                    "grep -q 'UNEXPECTED QEMU EXIT (code=139)' /mnt/usb/xplinux3d_qemu.log && echo CRASH_LOGGED_OK && "
                    "rm -f /run/xp_crash_hold && "
                    "for i in $(seq 1 25); do "
                    "  NEW_QP=$(pidof qemu-system-i386 2>/dev/null || true); "
                    "  [ -n \"$NEW_QP\" ] && [ \"$NEW_QP\" != \"$OLD_QP\" ] && [ -S /run/qmp.sock ] && break; "
                    "  sleep 0.5; "
                    "done && "
                    "echo RELAUNCHED_PID=$(pidof qemu-system-i386)"
                ),
                timeout_s=45.0,
            )
            print("    [+] Crash recovery guard check:\n" + out_cr.strip())
            assert rc_cr == 0 and proc8.poll() is None, f"Appliance VM unexpectedly powered off on QEMU SIGSEGV!\n{out_cr}"
            assert "LAST_CRASH_RC=139" in out_cr and "RESTORE_TTY_OK" in out_cr and "CRASH_LOGGED_OK" in out_cr
            assert "RELAUNCHED_PID=" in out_cr and not out_cr.strip().endswith("RELAUNCHED_PID=")
            print("    [OK] Verified unexpected QEMU SIGSEGV (139) prevents forced power-off, logs diagnostics, restores tty1, and relaunches XP!")

            # 8D. Verify QMP system_powerdown helper & [O] Menu Shutdown + Power Off!
            rc_pd, out_pd = run_ssh_cmd(
                ssh_port8,
                "/usr/bin/xp3d_hotkeyd --qmp-powerdown /run/qmp.sock && sync",
                timeout_s=20.0,
            )
            assert rc_pd == 0 and '"return"' in out_pd, f"xp3d_hotkeyd --qmp-powerdown failed!\n{out_pd}"
            print("    [+] xp3d_hotkeyd --qmp-powerdown succeeded over AF_UNIX QMP:", out_pd.strip())

            # Switch to tty4 and trigger [O] -> 'y' + Enter to power off the stick end-to-end!
            qmp8.call(
                "send-key",
                {
                    "keys": [
                        {"type": "qcode", "data": "ctrl"},
                        {"type": "qcode", "data": "alt"},
                        {"type": "qcode", "data": "f12"},
                    ],
                    "hold-time": 120,
                },
            )
            for _ in range(15):
                time.sleep(0.4)
                rc_vt4b, out_vt4b = run_ssh_cmd(ssh_port8, "cat /sys/class/tty/tty0/active", timeout_s=15.0)
                if rc_vt4b == 0 and "tty4" in out_vt4b:
                    break
            assert "tty4" in out_vt4b

            time.sleep(1.0)
            send_qcodes8(["o"])
            time.sleep(0.6)
            send_qcodes8(["y", "ret"])

            print("    [*] Waiting for [O] menu shutdown to close QEMU and power off VM cleanly...")
            exit_rc8 = proc8.wait(timeout=45)
            assert exit_rc8 == 0, f"Expected clean VM poweroff (rc=0) from [O] menu, got rc={exit_rc8}"
            print("    [OK] Verified [O] menu shutdown cleanly stopped QEMU and powered off the stick (rc=0)!")
        finally:
            if proc8.poll() is None:
                try:
                    qmp8.call("quit")
                except Exception:
                    pass
                proc8.wait(timeout=15)
            try:
                qmp8.close()
            except Exception:
                pass

        # ======================================================================
        # TEST 9: Boot from USB & Clean / Wipe Populated Internal eMMC (clean-emmc & wipe-emmc --zero)
        # ======================================================================
        ztest_raw = os.path.join(tmp_dir, "virtual_emmc_zero_test.raw")
        with open(ztest_raw, "wb") as f:
            f.truncate(32 * 1024 * 1024)

        rc9, out9 = boot_and_inspect(
            "[TEST 9/9] Boot USB (/dev/sda) & Wipe Populated Internal eMMC (/dev/vda) via clean-emmc + wipe-emmc --zero",
            ovmf_x64,
            [
                "-drive", f"if=none,id=emmc0,file={emmc_raw},format=raw",
                "-device", "virtio-blk-pci,drive=emmc0,bootindex=2",
                "-drive", f"if=none,id=z0,file={ztest_raw},format=raw",
                "-device", "virtio-blk-pci,drive=z0",
                "-device", "qemu-xhci,id=xhci0",
                "-drive", f"if=none,id=usb0,file={usb_raw},format=raw",
                "-device", "usb-storage,bus=xhci0.0,drive=usb0,bootindex=1",
            ],
            (
                "echo BOOT_DISK=$(cat /run/boot_disk) && "
                "ls -l /dev/vda1 /dev/vda2 && "
                "echo PRE_BLKID=$(blkid /dev/vda /dev/vda1 /dev/vda2 | tr '\\n' ';') && "
                "# Mount /dev/vda2 beforehand to prove clean-emmc cleanly unmounts active target partitions too! \n"
                "mkdir -p /run/mnt_vda2 && mount /dev/vda2 /run/mnt_vda2 && "
                "/usr/bin/clean-emmc --yes --target-disk /dev/vda && "
                "if [ -e /dev/vda1 ] || [ -e /dev/vda2 ] || [ -d /sys/block/vda/vda1 ]; then echo RESIDUAL_PART_BUG; exit 1; fi && "
                "POST_BLK=$(blkid /dev/vda /dev/vda1 /dev/vda2 2>/dev/null || true) && "
                "echo POST_BLKID=\"$POST_BLK\" && "
                "[ -z \"$POST_BLK\" ] && "
                "# Also verify wipe-emmc --zero on /dev/vdb (32 MiB GPT + FAT32 disk) \n"
                "sgdisk -n 1:2048:0 -t 1:EF00 /dev/vdb >/dev/null && mdev -s && "
                "mkfs.vfat -F 16 -n ZTEST /dev/vdb1 >/dev/null && "
                "/usr/bin/wipe-emmc --yes --zero --target-disk /dev/vdb && "
                "if [ -e /dev/vdb1 ] || [ -d /sys/block/vdb/vdb1 ]; then echo RESIDUAL_VDB1_BUG; exit 1; fi && "
                "Z_BLK=$(blkid /dev/vdb /dev/vdb1 2>/dev/null || true) && [ -z \"$Z_BLK\" ] && "
                "# Confirm booted USB (/dev/sda) is untouched \n"
                "test -f /mnt/usb/winxp.img && test -f /mnt/esp/wifi.txt && "
                "echo CLEAN_EMMC_VERIFIED_OK"
            ),
            cmd_timeout_s=180.0,
        )
        assert rc9 == 0 and "CLEAN_EMMC_VERIFIED_OK" in out9, f"TEST 9 failed (rc={rc9}):\n{out9}"
        assert "XP3D_EFI" in out9 and "XP3D_DATA" in out9
        assert "[SUCCESS] Internal eMMC (/dev/vda," in out9
        with open(ztest_raw, "rb") as zf:
            assert any(zf.read()) is False, "Expected wipe-emmc --zero to leave 32 MiB disk 100% zeroed!"
        print("    [OK] Verified clean-emmc + wipe-emmc --zero wiped all GPT/FAT32/exFAT data (and zero-filled 100%) while preserving USB!")

        print("\n============================================================================")
        print("  ALL XpLinux-3D + KMSDRM HUD + Resolution Switch + 8 GB eMMC TESTS PASSED!")
        print("============================================================================")
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)


if __name__ == "__main__":
    main()
