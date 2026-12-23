/*
 * openglide_sdl2_qemu.cpp
 *
 * Pure SDL2 + EGL/KMSDRM host window & context bridge for OpenGLide (libglide2x.so)
 * paired with kjliew/qemu-3dfx's glidept device (zero X11 / zero GLX dependency).
 *
 * Implements the 'SDL2' (0x324c4453) magic handshake expected by qemu-3dfx's
 * conf_glide2x() / cwnd_glide2x() so QEMU passes its active SDL_Window* directly
 * into grSstWinOpen() on /dev/dri/card0 (Mesa crocus KMSDRM).
 */

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#define C_USE_SDL 1
#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h>

#include "GlOgl.h"
#include "platform/openglext.h"
#include "platform/window.h"

#define WRAPPER_FLAG_WINDOWED         0x01U
#define WRAPPER_FLAG_MIPMAPS          0x02U
#define WRAPPER_FLAG_FRAMEBUFFER_SRGB 0x20U
#define WRAPPER_FLAG_VSYNCOFF         0x40U
#define WRAPPER_FLAG_QEMU             0x80U
#define QEMU_SDL2_MAGIC               0x324c4453U /* 'SDL2' */

static SDL_Window   *g_sdl_win   = NULL;
static SDL_GLContext g_sdl_ctx   = NULL;
static bool          g_own_ctx   = false;
static uint32_t      g_qfx_flags = 0;
static int           g_qfx_res_w = 0;

static struct {
    Uint16 red[256];
    Uint16 green[256];
    Uint16 blue[256];
} g_old_ramp;
static bool g_ramp_stored = false;

namespace {
class SafeGlideInit {
public:
    SafeGlideInit() {
        /* Do NOT exit(0) if CWD is read-only when OpenGLid.log cannot be opened */
        (void)ClearAndGenerateLogFile();
        InitMainVariables();
    }
    ~SafeGlideInit() {
        CloseLogFile();
    }
};
static SafeGlideInit g_safe_glide_init;
} // namespace

extern "C" {

void setConfig(const uint32_t flags, void *magic) {
    g_qfx_flags = flags;
    if (magic) {
        *(uint32_t *)magic = QEMU_SDL2_MAGIC;
    }
}

void setConfigRes(const int res, void *swap12) {
    (void)swap12;
    g_qfx_res_w = res;
}

} // extern "C"

ExtFn OGLGetProcAddress(const char *x) {
    return (ExtFn)SDL_GL_GetProcAddress(x);
}

bool InitialiseOpenGLWindow(FxU wnd, int x, int y, int width, int height) {
    (void)x;
    (void)y;

    g_sdl_win = (SDL_Window *)(uintptr_t)wnd;
    if (!g_sdl_win) {
        fprintf(stderr, "[openglide-sdl2] ERROR: NULL SDL_Window passed to InitialiseOpenGLWindow\n");
        return false;
    }

    g_sdl_ctx = SDL_GL_GetCurrentContext();
    g_own_ctx = false;
    if (!g_sdl_ctx) {
        g_sdl_ctx = SDL_GL_CreateContext(g_sdl_win);
        if (!g_sdl_ctx) {
            fprintf(stderr, "[openglide-sdl2] SDL_GL_CreateContext failed: %s\n", SDL_GetError());
            return false;
        }
        g_own_ctx = true;
    }

    if (SDL_GL_MakeCurrent(g_sdl_win, g_sdl_ctx) != 0) {
        fprintf(stderr, "[openglide-sdl2] SDL_GL_MakeCurrent failed: %s\n", SDL_GetError());
        return false;
    }

    (void)SDL_GL_SetSwapInterval((g_qfx_flags & WRAPPER_FLAG_VSYNCOFF) ? 0 : 1);

    if (g_qfx_flags & WRAPPER_FLAG_MIPMAPS) {
        UserConfig.EnableMipMaps = true;
        UserConfig.BuildMipMaps = true;
    }

    int draw_w = width;
    int draw_h = height;
    SDL_GL_GetDrawableSize(g_sdl_win, &draw_w, &draw_h);
    if (draw_w > 0 && draw_h > 0) {
        OpenGL.WindowWidth  = draw_w;
        OpenGL.WindowHeight = draw_h;
    } else {
        OpenGL.WindowWidth  = width;
        OpenGL.WindowHeight = height;
    }

    int depth_bits = 24;
    if (SDL_GL_GetAttribute(SDL_GL_DEPTH_SIZE, &depth_bits) == 0 && depth_bits > 16) {
        UserConfig.PrecisionFix = false;
    }

    if (SDL_GetWindowGammaRamp(g_sdl_win, g_old_ramp.red, g_old_ramp.green, g_old_ramp.blue) == 0) {
        g_ramp_stored = true;
    }

    return true;
}

void FinaliseOpenGLWindow(void) {
    if (g_sdl_win && g_ramp_stored) {
        (void)SDL_SetWindowGammaRamp(g_sdl_win, g_old_ramp.red, g_old_ramp.green, g_old_ramp.blue);
        g_ramp_stored = false;
    }
    if (g_sdl_win && g_own_ctx && g_sdl_ctx) {
        SDL_GL_MakeCurrent(g_sdl_win, NULL);
        SDL_GL_DeleteContext(g_sdl_ctx);
    }
    g_sdl_ctx = NULL;
    g_own_ctx = false;
    g_sdl_win = NULL;
}

void SetGamma(float value) {
    if (!g_sdl_win || value <= 0.05f) return;
    Uint16 ramp[256];
    SDL_CalculateGammaRamp(value, ramp);
    (void)SDL_SetWindowGammaRamp(g_sdl_win, ramp, ramp, ramp);
}

void RestoreGamma() {
    if (g_sdl_win && g_ramp_stored) {
        (void)SDL_SetWindowGammaRamp(g_sdl_win, g_old_ramp.red, g_old_ramp.green, g_old_ramp.blue);
    }
}

bool SetScreenMode(int &xsize, int &ysize) {
    if (g_sdl_win) {
        int dw = 0, dh = 0;
        SDL_GL_GetDrawableSize(g_sdl_win, &dw, &dh);
        if (dw > 0 && dh > 0) {
            xsize = dw;
            ysize = dh;
        }
    }
    return true;
}

void ResetScreenMode() {
}

void SwapBuffers() {
    if (g_sdl_win) {
        SDL_GL_SwapWindow(g_sdl_win);
    }
}
