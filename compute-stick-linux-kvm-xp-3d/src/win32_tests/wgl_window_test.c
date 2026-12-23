/*
 * wgl_window_test.c
 *
 * Self-contained Win32 Windowed/Fullscreen OpenGL (WGL) diagnostic & 3D test
 * targeting Windows XP SP3 32-bit (i686-w64-mingw32-gcc).
 *
 * CLI options (parsed from GetCommandLineA()):
 *   --stress-probe  Run 3-pass WineD3D-style multi-context + VBO + client
 *                   vertex array probe on temporary hidden HWNDs/DCs before
 *                   creating the main rendering window (without unloading
 *                   opengl32.dll).
 *   --ext-test      Safely measure GL_VENDOR / GL_RENDERER / GL_VERSION /
 *                   GL_EXTENSIONS and test bounded fixed-buffer copy.
 *   --frames N      Exit with code 0 automatically after rendering N frames.
 *   --fullscreen    Use 800x600x32 CDS_FULLSCREEN mode instead of 640x480 window.
 *   --log <path>    Write flushed step-by-step log + PASS summary to <path>
 *                   (default: wgl_window_test.log).
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0501
#endif
#ifndef WINVER
#define WINVER 0x0501
#endif
#define __USE_MINGW_ANSI_STDIO 1

#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

/* WGL_ARB_create_context & WGL_ARB_extensions_string constants/typedefs */
#ifndef WGL_CONTEXT_MAJOR_VERSION_ARB
#define WGL_CONTEXT_MAJOR_VERSION_ARB             0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB             0x2092
#define WGL_CONTEXT_LAYER_PLANE_ARB               0x2093
#define WGL_CONTEXT_FLAGS_ARB                     0x2094
#define WGL_CONTEXT_PROFILE_MASK_ARB              0x9126
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB          0x00000001
#define WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB 0x00000002
#endif

typedef HGLRC (WINAPI *PFNWGLCREATECONTEXTATTRIBSARBPROC)(HDC hDC, HGLRC hShareContext, const int *attribList);
typedef const char *(WINAPI *PFNWGLGETEXTENSIONSSTRINGARBPROC)(HDC hdc);

/* OpenGL 1.5 VBO constants/typedefs for --stress-probe */
#ifndef GL_ARRAY_BUFFER
#define GL_ARRAY_BUFFER 0x8892
#endif
#ifndef GL_STATIC_DRAW
#define GL_STATIC_DRAW  0x88E4
#endif
#ifndef GL_DYNAMIC_DRAW
#define GL_DYNAMIC_DRAW 0x88E8
#endif

typedef ptrdiff_t GLsizeiptr_ext;
typedef void (APIENTRY *PFNGLGENBUFFERSPROC_EXT)(GLsizei n, GLuint *buffers);
typedef void (APIENTRY *PFNGLBINDBUFFERPROC_EXT)(GLenum target, GLuint buffer);
typedef void (APIENTRY *PFNGLBUFFERDATAPROC_EXT)(GLenum target, GLsizeiptr_ext size, const void *data, GLenum usage);
typedef void (APIENTRY *PFNGLDELETEBUFFERSPROC_EXT)(GLsizei n, const GLuint *buffers);

#define LOAD_PROC(dst, expr) do { \
    FARPROC _fp = (FARPROC)(expr); \
    memcpy(&(dst), &_fp, sizeof(dst)); \
} while (0)

typedef struct {
    int stress_probe;
    int ext_test;
    int fullscreen;
    unsigned long max_frames;
    char log_path[MAX_PATH];
} AppOptions;

static FILE *g_log = NULL;
static DWORD g_start_tick = 0;
static HWND g_main_hwnd = NULL;
static int g_win_width = 640;
static int g_win_height = 480;
static int g_gl_ready = 0;

#if defined(__GNUC__)
#ifdef __MINGW_PRINTF_FORMAT
__attribute__((__format__(__MINGW_PRINTF_FORMAT, 1, 2)))
#else
__attribute__((__format__(__printf__, 1, 2)))
#endif
#endif
static void log_msg(const char *fmt, ...)
{
    va_list ap;
    DWORD elapsed = GetTickCount() - g_start_tick;
    if (!g_log) {
        return;
    }
    fprintf(g_log, "[%6lu ms] ", (unsigned long)elapsed);
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

static FARPROC safe_wgl_get_proc(const char *name)
{
    PROC p = wglGetProcAddress(name);
    INT_PTR v = (INT_PTR)p;
    if (v == 0 || v == 1 || v == 2 || v == 3 || v == -1) {
        return NULL;
    }
    return (FARPROC)p;
}

static int next_cmd_token(const char **p, char *buf, size_t buf_sz)
{
    const char *s = *p;
    size_t out = 0;
    int in_quotes = 0;

    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
        s++;
    }
    if (*s == '\0') {
        *p = s;
        return 0;
    }
    while (*s != '\0') {
        if (*s == '"') {
            in_quotes = !in_quotes;
            s++;
            continue;
        }
        if (!in_quotes && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')) {
            break;
        }
        if (out + 1 < buf_sz) {
            buf[out++] = *s;
        }
        s++;
    }
    buf[out] = '\0';
    *p = s;
    return 1;
}

static void parse_options(AppOptions *opts)
{
    const char *p = GetCommandLineA();
    char tok[MAX_PATH * 2];

    memset(opts, 0, sizeof(*opts));
    strcpy(opts->log_path, "wgl_window_test.log");

    /* Skip argv[0] executable name */
    if (!next_cmd_token(&p, tok, sizeof(tok))) {
        return;
    }

    while (next_cmd_token(&p, tok, sizeof(tok))) {
        if (strcmp(tok, "--stress-probe") == 0) {
            opts->stress_probe = 1;
        } else if (strcmp(tok, "--ext-test") == 0) {
            opts->ext_test = 1;
        } else if (strcmp(tok, "--fullscreen") == 0) {
            opts->fullscreen = 1;
        } else if (strcmp(tok, "--frames") == 0) {
            if (next_cmd_token(&p, tok, sizeof(tok))) {
                opts->max_frames = strtoul(tok, NULL, 10);
            }
        } else if (strncmp(tok, "--frames=", 9) == 0) {
            opts->max_frames = strtoul(tok + 9, NULL, 10);
        } else if (strcmp(tok, "--log") == 0) {
            if (next_cmd_token(&p, tok, sizeof(tok)) && tok[0] != '\0') {
                snprintf(opts->log_path, sizeof(opts->log_path), "%.*s", (int)sizeof(opts->log_path) - 1, tok);
            }
        } else if (strncmp(tok, "--log=", 6) == 0 && tok[6] != '\0') {
            snprintf(opts->log_path, sizeof(opts->log_path), "%.*s", (int)sizeof(opts->log_path) - 1, tok + 6);
        }
    }
}

static void setup_perspective(int width, int height)
{
    float aspect;
    float fov_rad = 60.0f * 3.14159265f / 180.0f;
    float znear = 0.5f;
    float zfar = 100.0f;
    float top = znear * tanf(fov_rad * 0.5f);
    float right;

    if (width <= 0) width = 1;
    if (height <= 0) height = 1;
    aspect = (float)width / (float)height;
    right = top * aspect;

    glViewport(0, 0, width, height);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-right, right, -top, top, znear, zfar);
    glMatrixMode(GL_MODELVIEW);
}

static LRESULT CALLBACK main_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_SIZE:
        g_win_width = (int)LOWORD(lParam);
        g_win_height = (int)HIWORD(lParam);
        if (g_win_width <= 0) g_win_width = 1;
        if (g_win_height <= 0) g_win_height = 1;
        if (g_gl_ready) {
            setup_perspective(g_win_width, g_win_height);
        }
        return 0;

    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            log_msg("ESC pressed, closing window.");
            DestroyWindow(hwnd);
            return 0;
        }
        break;

    case WM_CLOSE:
        log_msg("WM_CLOSE received.");
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (hwnd == g_main_hwnd) {
            PostQuitMessage(0);
        }
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

static int choose_and_set_pixel_format(HDC hdc, const char *tag)
{
    PIXELFORMATDESCRIPTOR pfd;
    int pf;

    memset(&pfd, 0, sizeof(pfd));
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    pfd.cStencilBits = 8;
    pfd.iLayerType = PFD_MAIN_PLANE;

    pf = ChoosePixelFormat(hdc, &pfd);
    if (pf == 0) {
        log_msg("[%s] ChoosePixelFormat failed (err=%lu)", tag, (unsigned long)GetLastError());
        return 0;
    }
    if (!SetPixelFormat(hdc, pf, &pfd)) {
        log_msg("[%s] SetPixelFormat(%d) failed (err=%lu)", tag, pf, (unsigned long)GetLastError());
        return 0;
    }
    log_msg("[%s] PixelFormat %d selected and set.", tag, pf);
    return pf;
}

static int exercise_vbo_and_client_array(const char *tag)
{
    PFNGLGENBUFFERSPROC_EXT p_glGenBuffers = NULL;
    PFNGLBINDBUFFERPROC_EXT p_glBindBuffer = NULL;
    PFNGLBUFFERDATAPROC_EXT p_glBufferData = NULL;
    PFNGLDELETEBUFFERSPROC_EXT p_glDeleteBuffers = NULL;
    static const float vbo_tri[18] = {
        -0.5f, -0.5f, 0.0f,  0.5f, -0.5f, 0.0f,  0.0f,  0.5f, 0.0f,
        -0.3f, -0.3f, 0.1f,  0.3f, -0.3f, 0.1f,  0.0f,  0.3f, 0.1f
    };
    static const float client_verts[9] = {
        -0.6f, -0.4f, -0.5f,
         0.6f, -0.4f, -0.5f,
         0.0f,  0.6f, -0.5f
    };
    GLenum err;
    int client_ok = 0;

    while (glGetError() != GL_NO_ERROR) {}

    LOAD_PROC(p_glGenBuffers, safe_wgl_get_proc("glGenBuffers"));
    if (!p_glGenBuffers) LOAD_PROC(p_glGenBuffers, safe_wgl_get_proc("glGenBuffersARB"));
    LOAD_PROC(p_glBindBuffer, safe_wgl_get_proc("glBindBuffer"));
    if (!p_glBindBuffer) LOAD_PROC(p_glBindBuffer, safe_wgl_get_proc("glBindBufferARB"));
    LOAD_PROC(p_glBufferData, safe_wgl_get_proc("glBufferData"));
    if (!p_glBufferData) LOAD_PROC(p_glBufferData, safe_wgl_get_proc("glBufferDataARB"));
    LOAD_PROC(p_glDeleteBuffers, safe_wgl_get_proc("glDeleteBuffers"));
    if (!p_glDeleteBuffers) LOAD_PROC(p_glDeleteBuffers, safe_wgl_get_proc("glDeleteBuffersARB"));

    if (p_glGenBuffers && p_glBindBuffer && p_glBufferData && p_glDeleteBuffers) {
        GLuint vbo = 0;
        p_glGenBuffers(1, &vbo);
        p_glBindBuffer(GL_ARRAY_BUFFER, vbo);
        p_glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr_ext)sizeof(vbo_tri), vbo_tri, GL_STATIC_DRAW);
        err = glGetError();
        log_msg("[%s] VBO alloc/upload id=%u bytes=%lu glErr=0x%04X",
                tag, (unsigned int)vbo, (unsigned long)sizeof(vbo_tri), (unsigned int)err);
        /* Unbind VBO so subsequent glVertexPointer uses client memory (mesapt alloc vaddr path) */
        p_glBindBuffer(GL_ARRAY_BUFFER, 0);
        p_glDeleteBuffers(1, &vbo);
    } else {
        log_msg("[%s] VBO entry points unavailable on this context", tag);
    }

    while (glGetError() != GL_NO_ERROR) {}
    glViewport(0, 0, 64, 64);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnableClientState(GL_VERTEX_ARRAY);
    err = glGetError();
    if (err == GL_NO_ERROR) {
        glVertexPointer(3, GL_FLOAT, 0, client_verts);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDisableClientState(GL_VERTEX_ARRAY);
        glFlush();
        err = glGetError();
        client_ok = (err == GL_NO_ERROR);
        log_msg("[%s] Client vertex array glDrawArrays glErr=0x%04X", tag, (unsigned int)err);
    } else {
        log_msg("[%s] glEnableClientState rejected (core profile) glErr=0x%04X", tag, (unsigned int)err);
    }
    return client_ok;
}

static int run_stress_probe(HINSTANCE hInstance)
{
    static const char *DUMMY_CLASS = "Xp3dWglDummyProbeClass";
    WNDCLASSEXA wc;
    int pass;

    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = hInstance;
    wc.lpszClassName = DUMMY_CLASS;
    RegisterClassExA(&wc);

    log_msg("=== STARTING 3-PASS WINED3D MULTI-CONTEXT STRESS PROBE ===");

    for (pass = 1; pass <= 3; pass++) {
        char tag[64];
        HWND hwnd_dummy = NULL;
        HDC hdc = NULL;
        HGLRC ctx_legacy = NULL;
        HGLRC ctx_attribs = NULL;
        PFNWGLCREATECONTEXTATTRIBSARBPROC p_wglCreateContextAttribsARB = NULL;
        int client_drew = 0;

        snprintf(tag, sizeof(tag), "probe-pass-%d", pass);
        log_msg("[%s] Creating hidden dummy window...", tag);

        hwnd_dummy = CreateWindowExA(
            0, DUMMY_CLASS, "Xp3dDummyProbe", WS_POPUP,
            0, 0, 64, 64, NULL, NULL, hInstance, NULL);
        if (!hwnd_dummy) {
            log_msg("[%s] ERROR: CreateWindowExA failed (err=%lu)", tag, (unsigned long)GetLastError());
            UnregisterClassA(DUMMY_CLASS, hInstance);
            return -1;
        }

        hdc = GetDC(hwnd_dummy);
        if (!hdc) {
            log_msg("[%s] ERROR: GetDC failed (err=%lu)", tag, (unsigned long)GetLastError());
            DestroyWindow(hwnd_dummy);
            UnregisterClassA(DUMMY_CLASS, hInstance);
            return -1;
        }

        if (!choose_and_set_pixel_format(hdc, tag)) {
            ReleaseDC(hwnd_dummy, hdc);
            DestroyWindow(hwnd_dummy);
            UnregisterClassA(DUMMY_CLASS, hInstance);
            return -1;
        }

        ctx_legacy = wglCreateContext(hdc);
        if (!ctx_legacy) {
            log_msg("[%s] ERROR: wglCreateContext failed (err=%lu)", tag, (unsigned long)GetLastError());
            ReleaseDC(hwnd_dummy, hdc);
            DestroyWindow(hwnd_dummy);
            UnregisterClassA(DUMMY_CLASS, hInstance);
            return -1;
        }
        if (!wglMakeCurrent(hdc, ctx_legacy)) {
            log_msg("[%s] ERROR: wglMakeCurrent(legacy) failed (err=%lu)", tag, (unsigned long)GetLastError());
            wglDeleteContext(ctx_legacy);
            ReleaseDC(hwnd_dummy, hdc);
            DestroyWindow(hwnd_dummy);
            UnregisterClassA(DUMMY_CLASS, hInstance);
            return -1;
        }
        log_msg("[%s] Legacy HGLRC=%p bound.", tag, (void *)ctx_legacy);

        LOAD_PROC(p_wglCreateContextAttribsARB, safe_wgl_get_proc("wglCreateContextAttribsARB"));
        log_msg("[%s] wglCreateContextAttribsARB=%p", tag, (void *)(INT_PTR)p_wglCreateContextAttribsARB);

        if (p_wglCreateContextAttribsARB) {
            static const int attribs_compat32[] = {
                WGL_CONTEXT_MAJOR_VERSION_ARB, 3,
                WGL_CONTEXT_MINOR_VERSION_ARB, 2,
                WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB,
                0
            };
            static const int attribs_core32[] = {
                WGL_CONTEXT_MAJOR_VERSION_ARB, 3,
                WGL_CONTEXT_MINOR_VERSION_ARB, 2,
                WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
                0
            };
            static const int attribs_plain32[] = {
                WGL_CONTEXT_MAJOR_VERSION_ARB, 3,
                WGL_CONTEXT_MINOR_VERSION_ARB, 2,
                0
            };
            HGLRC share_ctx = NULL;

            if (pass == 3) {
                /* Pass 3: probe Core 3.2 first, fallback to Compat 3.2 */
                ctx_attribs = p_wglCreateContextAttribsARB(hdc, share_ctx, attribs_core32);
                if (ctx_attribs) {
                    log_msg("[%s] Created 3.2 Core context=%p (share=%p)",
                            tag, (void *)ctx_attribs, (void *)share_ctx);
                } else {
                    ctx_attribs = p_wglCreateContextAttribsARB(hdc, share_ctx, attribs_compat32);
                    log_msg("[%s] Fallback 3.2 Compat context=%p (share=%p)",
                            tag, (void *)ctx_attribs, (void *)share_ctx);
                }
            } else {
                /* Pass 1 & Pass 2: mirror WineD3D wglCreateContextAttribsARB(hdc, 0, attribs) */
                ctx_attribs = p_wglCreateContextAttribsARB(hdc, share_ctx, attribs_compat32);
                if (ctx_attribs) {
                    log_msg("[%s] Created 3.2 Compat context=%p (share=%p)",
                            tag, (void *)ctx_attribs, (void *)share_ctx);
                } else {
                    ctx_attribs = p_wglCreateContextAttribsARB(hdc, share_ctx, attribs_core32);
                    if (ctx_attribs) {
                        log_msg("[%s] Created 3.2 Core context=%p (share=%p)",
                                tag, (void *)ctx_attribs, (void *)share_ctx);
                    } else {
                        ctx_attribs = p_wglCreateContextAttribsARB(hdc, share_ctx, attribs_plain32);
                        log_msg("[%s] Fallback 3.2 plain context=%p (share=%p)",
                                tag, (void *)ctx_attribs, (void *)share_ctx);
                    }
                }
            }

            if (ctx_attribs) {
                if (wglMakeCurrent(hdc, ctx_attribs)) {
                    log_msg("[%s] Bound attribs HGLRC=%p", tag, (void *)ctx_attribs);
                    client_drew = exercise_vbo_and_client_array(tag);
                } else {
                    log_msg("[%s] WARN: wglMakeCurrent(attribs) failed (err=%lu)",
                            tag, (unsigned long)GetLastError());
                }
            }
        }

        /* Guarantee client-side vertex array (mesapt alloc vaddr) is exercised every pass */
        if (!client_drew && ctx_attribs != ctx_legacy) {
            wglMakeCurrent(hdc, ctx_legacy);
            log_msg("[%s] Exercising VBO + client vertex array on legacy context...", tag);
            exercise_vbo_and_client_array(tag);
        }

        log_msg("[%s] Tearing down contexts, DC, and dummy HWND...", tag);
        wglMakeCurrent(NULL, NULL);
        if (ctx_attribs && ctx_attribs != ctx_legacy) {
            wglDeleteContext(ctx_attribs);
        }
        wglDeleteContext(ctx_legacy);
        ReleaseDC(hwnd_dummy, hdc);
        DestroyWindow(hwnd_dummy);
        log_msg("[%s] Pass %d/3 complete.", tag, pass);
    }

    UnregisterClassA(DUMMY_CLASS, hInstance);
    log_msg("=== 3-PASS STRESS PROBE SUCCEEDED ===");
    return 0;
}

static void run_extension_diagnostics(HDC hdc, int full_ext_test,
                                      char *vendor_out, size_t vendor_sz,
                                      char *renderer_out, size_t renderer_sz,
                                      char *version_out, size_t version_sz,
                                      unsigned long *ext_len_out)
{
    const char *vendor = (const char *)glGetString(GL_VENDOR);
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    const char *version = (const char *)glGetString(GL_VERSION);
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    size_t ext_len = extensions ? strlen(extensions) : 0;

    snprintf(vendor_out, vendor_sz, "%s", vendor ? vendor : "(null)");
    snprintf(renderer_out, renderer_sz, "%s", renderer ? renderer : "(null)");
    snprintf(version_out, version_sz, "%s", version ? version : "(null)");
    *ext_len_out = (unsigned long)ext_len;

    log_msg("GL_VENDOR     = %s", vendor_out);
    log_msg("GL_RENDERER   = %s", renderer_out);
    log_msg("GL_VERSION    = %s", version_out);
    log_msg("GL_EXTENSIONS = ptr=%p byte_len=%lu", (const void *)extensions, (unsigned long)ext_len);

    if (full_ext_test) {
        struct {
            unsigned char pre_canary[16];
            char fixed_buf[512];
            unsigned char post_canary[16];
        } guard;
        size_t copy_len;
        unsigned long tok_count = 0;
        int canary_ok = 1;
        size_t i;
        PFNWGLGETEXTENSIONSSTRINGARBPROC p_wglGetExtensionsStringARB = NULL;

        memset(guard.pre_canary, 0xA5, sizeof(guard.pre_canary));
        memset(guard.fixed_buf, 0, sizeof(guard.fixed_buf));
        memset(guard.post_canary, 0x5A, sizeof(guard.post_canary));

        if (extensions) {
            const char *p = extensions;
            copy_len = ext_len < (sizeof(guard.fixed_buf) - 1)
                     ? ext_len
                     : (sizeof(guard.fixed_buf) - 1);
            memcpy(guard.fixed_buf, extensions, copy_len);
            guard.fixed_buf[copy_len] = '\0';

            while (*p) {
                while (*p == ' ') p++;
                if (*p == '\0') break;
                tok_count++;
                while (*p && *p != ' ') p++;
            }
        } else {
            copy_len = 0;
        }

        for (i = 0; i < sizeof(guard.pre_canary); i++) {
            if (guard.pre_canary[i] != 0xA5 || guard.post_canary[i] != 0x5A) {
                canary_ok = 0;
            }
        }

        log_msg("[ext-test] Safe fixed-buffer copy: src_len=%lu copied=%lu buf_cap=%lu nul_ok=%d canary_ok=%d ext_count=%lu",
                (unsigned long)ext_len,
                (unsigned long)strlen(guard.fixed_buf),
                (unsigned long)sizeof(guard.fixed_buf),
                (guard.fixed_buf[sizeof(guard.fixed_buf) - 1] == '\0') ? 1 : 0,
                canary_ok,
                tok_count);
        log_msg("[ext-test] GL_EXTENSIONS prefix: %.160s%s",
                guard.fixed_buf, (ext_len > 160) ? "..." : "");

        LOAD_PROC(p_wglGetExtensionsStringARB, safe_wgl_get_proc("wglGetExtensionsStringARB"));
        if (p_wglGetExtensionsStringARB) {
            const char *wgl_exts = p_wglGetExtensionsStringARB(hdc);
            unsigned long wgl_len = wgl_exts ? (unsigned long)strlen(wgl_exts) : 0;
            log_msg("[ext-test] WGL_EXTENSIONS byte_len=%lu: %s",
                    wgl_len, wgl_exts ? wgl_exts : "(null)");
        } else {
            log_msg("[ext-test] wglGetExtensionsStringARB not advertised");
        }
    }
}

static void render_scene(float angle_deg)
{
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    /* Left object: colorful spinning 3D cube */
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(-1.35f, 0.0f, -5.5f);
    glRotatef(angle_deg, 1.0f, 0.0f, 0.0f);
    glRotatef(angle_deg * 1.3f, 0.0f, 1.0f, 0.0f);
    glRotatef(angle_deg * 0.7f, 0.0f, 0.0f, 1.0f);

    glBegin(GL_QUADS);
    /* Front face (+Z) */
    glColor3f(1.0f, 0.2f, 0.2f); glVertex3f(-0.9f, -0.9f,  0.9f);
    glColor3f(1.0f, 0.8f, 0.2f); glVertex3f( 0.9f, -0.9f,  0.9f);
    glColor3f(0.2f, 1.0f, 0.4f); glVertex3f( 0.9f,  0.9f,  0.9f);
    glColor3f(0.2f, 0.6f, 1.0f); glVertex3f(-0.9f,  0.9f,  0.9f);
    /* Back face (-Z) */
    glColor3f(1.0f, 0.2f, 1.0f); glVertex3f( 0.9f, -0.9f, -0.9f);
    glColor3f(0.2f, 1.0f, 1.0f); glVertex3f(-0.9f, -0.9f, -0.9f);
    glColor3f(1.0f, 1.0f, 0.2f); glVertex3f(-0.9f,  0.9f, -0.9f);
    glColor3f(0.4f, 0.2f, 1.0f); glVertex3f( 0.9f,  0.9f, -0.9f);
    /* Top face (+Y) */
    glColor3f(0.2f, 1.0f, 0.3f); glVertex3f(-0.9f,  0.9f,  0.9f);
    glColor3f(0.9f, 1.0f, 0.2f); glVertex3f( 0.9f,  0.9f,  0.9f);
    glColor3f(0.2f, 0.9f, 1.0f); glVertex3f( 0.9f,  0.9f, -0.9f);
    glColor3f(1.0f, 0.4f, 0.8f); glVertex3f(-0.9f,  0.9f, -0.9f);
    /* Bottom face (-Y) */
    glColor3f(1.0f, 0.5f, 0.1f); glVertex3f(-0.9f, -0.9f, -0.9f);
    glColor3f(0.8f, 0.1f, 0.5f); glVertex3f( 0.9f, -0.9f, -0.9f);
    glColor3f(0.2f, 0.5f, 1.0f); glVertex3f( 0.9f, -0.9f,  0.9f);
    glColor3f(0.3f, 1.0f, 0.6f); glVertex3f(-0.9f, -0.9f,  0.9f);
    /* Right face (+X) */
    glColor3f(1.0f, 0.3f, 0.3f); glVertex3f( 0.9f, -0.9f,  0.9f);
    glColor3f(0.3f, 0.3f, 1.0f); glVertex3f( 0.9f, -0.9f, -0.9f);
    glColor3f(0.3f, 1.0f, 0.3f); glVertex3f( 0.9f,  0.9f, -0.9f);
    glColor3f(1.0f, 1.0f, 0.3f); glVertex3f( 0.9f,  0.9f,  0.9f);
    /* Left face (-X) */
    glColor3f(0.2f, 0.8f, 1.0f); glVertex3f(-0.9f, -0.9f, -0.9f);
    glColor3f(1.0f, 0.2f, 0.6f); glVertex3f(-0.9f, -0.9f,  0.9f);
    glColor3f(0.6f, 1.0f, 0.2f); glVertex3f(-0.9f,  0.9f,  0.9f);
    glColor3f(1.0f, 0.7f, 0.2f); glVertex3f(-0.9f,  0.9f, -0.9f);
    glEnd();

    /* Right object: colorful spinning 3D pyramid */
    glLoadIdentity();
    glTranslatef(1.40f, -0.1f, -5.5f);
    glRotatef(-angle_deg * 1.4f, 0.0f, 1.0f, 0.0f);
    glRotatef(20.0f * sinf(angle_deg * 3.14159265f / 90.0f), 1.0f, 0.0f, 0.0f);

    glBegin(GL_TRIANGLES);
    /* Front */
    glColor3f(1.0f, 0.2f, 0.3f); glVertex3f( 0.0f,  1.1f,  0.0f);
    glColor3f(0.2f, 1.0f, 0.4f); glVertex3f(-0.95f, -0.9f,  0.95f);
    glColor3f(0.2f, 0.4f, 1.0f); glVertex3f( 0.95f, -0.9f,  0.95f);
    /* Right */
    glColor3f(1.0f, 0.2f, 0.3f); glVertex3f( 0.0f,  1.1f,  0.0f);
    glColor3f(0.2f, 0.4f, 1.0f); glVertex3f( 0.95f, -0.9f,  0.95f);
    glColor3f(1.0f, 1.0f, 0.2f); glVertex3f( 0.95f, -0.9f, -0.95f);
    /* Back */
    glColor3f(1.0f, 0.2f, 0.3f); glVertex3f( 0.0f,  1.1f,  0.0f);
    glColor3f(1.0f, 1.0f, 0.2f); glVertex3f( 0.95f, -0.9f, -0.95f);
    glColor3f(0.9f, 0.2f, 1.0f); glVertex3f(-0.95f, -0.9f, -0.95f);
    /* Left */
    glColor3f(1.0f, 0.2f, 0.3f); glVertex3f( 0.0f,  1.1f,  0.0f);
    glColor3f(0.9f, 0.2f, 1.0f); glVertex3f(-0.95f, -0.9f, -0.95f);
    glColor3f(0.2f, 1.0f, 0.4f); glVertex3f(-0.95f, -0.9f,  0.95f);
    glEnd();

    /* Pyramid base */
    glBegin(GL_QUADS);
    glColor3f(0.2f, 1.0f, 0.4f); glVertex3f(-0.95f, -0.9f,  0.95f);
    glColor3f(0.9f, 0.2f, 1.0f); glVertex3f(-0.95f, -0.9f, -0.95f);
    glColor3f(1.0f, 1.0f, 0.2f); glVertex3f( 0.95f, -0.9f, -0.95f);
    glColor3f(0.2f, 0.4f, 1.0f); glVertex3f( 0.95f, -0.9f,  0.95f);
    glEnd();
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow)
{
    static const char *MAIN_CLASS = "XpLinux3DWglWindowClass";
    AppOptions opts;
    WNDCLASSEXA wc;
    DWORD style, ex_style;
    RECT rc;
    HDC hdc = NULL;
    HGLRC hglrc = NULL;
    HMODULE h_ogl_mod = NULL;
    char ogl_path[MAX_PATH];
    PFNWGLCREATECONTEXTATTRIBSARBPROC p_wglCreateContextAttribsARB = NULL;
    char vendor[256] = "(unknown)";
    char renderer[256] = "(unknown)";
    char version[256] = "(unknown)";
    unsigned long ext_len = 0;
    unsigned long frames_rendered = 0;
    unsigned long fps_frames = 0;
    DWORD last_fps_tick;
    int fullscreen_active = 0;
    int exit_code = 1;
    int running = 1;

    (void)hPrevInstance;
    (void)lpCmdLine;
    (void)nCmdShow;

    g_start_tick = GetTickCount();
    parse_options(&opts);

    g_log = fopen(opts.log_path, "w");
    log_msg("wgl_window_test starting. cmdline=%s", GetCommandLineA());
    log_msg("Options: stress_probe=%d ext_test=%d fullscreen=%d max_frames=%lu log=%s",
            opts.stress_probe, opts.ext_test, opts.fullscreen, opts.max_frames, opts.log_path);

    h_ogl_mod = GetModuleHandleA("opengl32.dll");
    if (h_ogl_mod && GetModuleFileNameA(h_ogl_mod, ogl_path, sizeof(ogl_path)) > 0) {
        log_msg("Loaded opengl32.dll path: %s (base=%p)", ogl_path, (void *)h_ogl_mod);
    } else {
        log_msg("opengl32.dll module handle=%p (GetModuleFileNameA err=%lu)",
                (void *)h_ogl_mod, (unsigned long)GetLastError());
    }

    if (opts.stress_probe) {
        if (run_stress_probe(hInstance) != 0) {
            log_msg("FAIL: --stress-probe failed.");
            goto cleanup;
        }
    }

    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    wc.lpfnWndProc = main_wnd_proc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = MAIN_CLASS;
    if (!RegisterClassExA(&wc)) {
        log_msg("FAIL: RegisterClassExA failed (err=%lu)", (unsigned long)GetLastError());
        goto cleanup;
    }

    if (opts.fullscreen) {
        DEVMODEA dm;
        LONG cds;
        g_win_width = 800;
        g_win_height = 600;
        memset(&dm, 0, sizeof(dm));
        dm.dmSize = sizeof(dm);
        dm.dmPelsWidth = (DWORD)g_win_width;
        dm.dmPelsHeight = (DWORD)g_win_height;
        dm.dmBitsPerPel = 32;
        dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
        log_msg("Switching display to 800x600x32 via CDS_FULLSCREEN...");
        cds = ChangeDisplaySettingsA(&dm, CDS_FULLSCREEN);
        if (cds != DISP_CHANGE_SUCCESSFUL) {
            log_msg("WARN: ChangeDisplaySettingsA(800x600x32) returned %ld; continuing.", (long)cds);
        } else {
            fullscreen_active = 1;
            log_msg("CDS_FULLSCREEN 800x600x32 active.");
        }
        style = WS_POPUP | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
        ex_style = WS_EX_APPWINDOW;
        rc.left = 0;
        rc.top = 0;
        rc.right = g_win_width;
        rc.bottom = g_win_height;
    } else {
        g_win_width = 640;
        g_win_height = 480;
        style = WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
        ex_style = WS_EX_APPWINDOW;
        rc.left = 0;
        rc.top = 0;
        rc.right = g_win_width;
        rc.bottom = g_win_height;
        AdjustWindowRectEx(&rc, style, FALSE, ex_style);
    }

    log_msg("Creating main window (%dx%d client, fullscreen=%d)...",
            g_win_width, g_win_height, opts.fullscreen);
    g_main_hwnd = CreateWindowExA(
        ex_style, MAIN_CLASS,
        "XpLinux-3D Windowed OpenGL | Initializing...",
        style,
        opts.fullscreen ? 0 : 80,
        opts.fullscreen ? 0 : 60,
        rc.right - rc.left,
        rc.bottom - rc.top,
        NULL, NULL, hInstance, NULL);
    if (!g_main_hwnd) {
        log_msg("FAIL: CreateWindowExA failed (err=%lu)", (unsigned long)GetLastError());
        goto cleanup;
    }
    ShowWindow(g_main_hwnd, SW_SHOW);
    UpdateWindow(g_main_hwnd);

    hdc = GetDC(g_main_hwnd);
    if (!hdc) {
        log_msg("FAIL: GetDC(main) failed (err=%lu)", (unsigned long)GetLastError());
        goto cleanup;
    }

    if (!choose_and_set_pixel_format(hdc, "main")) {
        log_msg("FAIL: Pixel format setup failed on main window.");
        goto cleanup;
    }

    hglrc = wglCreateContext(hdc);
    if (!hglrc) {
        log_msg("FAIL: wglCreateContext(main) failed (err=%lu)", (unsigned long)GetLastError());
        goto cleanup;
    }
    if (!wglMakeCurrent(hdc, hglrc)) {
        log_msg("FAIL: wglMakeCurrent(main) failed (err=%lu)", (unsigned long)GetLastError());
        goto cleanup;
    }
    log_msg("Initial WGL context=%p current.", (void *)hglrc);

    /* Dynamically resolve wglCreateContextAttribsARB via wglGetProcAddress */
    LOAD_PROC(p_wglCreateContextAttribsARB, safe_wgl_get_proc("wglCreateContextAttribsARB"));
    log_msg("Resolved wglCreateContextAttribsARB=%p", (void *)(INT_PTR)p_wglCreateContextAttribsARB);
    if (p_wglCreateContextAttribsARB) {
        static const int compat_attribs[] = {
            WGL_CONTEXT_MAJOR_VERSION_ARB, 3,
            WGL_CONTEXT_MINOR_VERSION_ARB, 2,
            WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB,
            0
        };
        HGLRC hglrc_arb = p_wglCreateContextAttribsARB(hdc, NULL, compat_attribs);
        if (hglrc_arb) {
            if (wglMakeCurrent(hdc, hglrc_arb)) {
                /* Verify fixed-function matrix stack works before retiring legacy context */
                while (glGetError() != GL_NO_ERROR) {}
                glMatrixMode(GL_PROJECTION);
                if (glGetError() == GL_NO_ERROR) {
                    wglDeleteContext(hglrc);
                    hglrc = hglrc_arb;
                    log_msg("Switched main window to 3.2 Compatibility ARB context=%p", (void *)hglrc);
                } else {
                    log_msg("ARB context disabled fixed-function; keeping legacy context=%p", (void *)hglrc);
                    wglMakeCurrent(hdc, hglrc);
                    wglDeleteContext(hglrc_arb);
                }
            } else {
                wglDeleteContext(hglrc_arb);
                wglMakeCurrent(hdc, hglrc);
            }
        } else {
            log_msg("3.2 Compatibility ARB context not offered; using legacy context=%p", (void *)hglrc);
        }
    }

    run_extension_diagnostics(hdc, opts.ext_test,
                              vendor, sizeof(vendor),
                              renderer, sizeof(renderer),
                              version, sizeof(version),
                              &ext_len);

    glClearColor(0.08f, 0.10f, 0.18f, 1.0f);
    glClearDepth(1.0);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glShadeModel(GL_SMOOTH);
    glDisable(GL_CULL_FACE);

    {
        RECT crc;
        if (GetClientRect(g_main_hwnd, &crc)) {
            g_win_width = (crc.right - crc.left > 0) ? (crc.right - crc.left) : g_win_width;
            g_win_height = (crc.bottom - crc.top > 0) ? (crc.bottom - crc.top) : g_win_height;
        }
    }
    setup_perspective(g_win_width, g_win_height);
    g_gl_ready = 1;

    {
        char init_title[512];
        snprintf(init_title, sizeof(init_title),
                 "XpLinux-3D Windowed OpenGL | %s | -- FPS (ESC to exit)", renderer);
        SetWindowTextA(g_main_hwnd, init_title);
    }

    log_msg("Entering render loop (target frames=%lu, 0=interactive)...", opts.max_frames);
    last_fps_tick = GetTickCount();

    while (running) {
        MSG msg;
        DWORD now;
        float angle;

        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = 0;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        if (!running) {
            break;
        }

        now = GetTickCount();
        angle = (float)(now - g_start_tick) * 0.06f;
        render_scene(angle);
        if (!SwapBuffers(hdc)) {
            log_msg("FAIL: SwapBuffers failed at frame %lu (err=%lu)",
                    frames_rendered, (unsigned long)GetLastError());
            goto cleanup;
        }

        frames_rendered++;
        fps_frames++;

        if (now - last_fps_tick >= 500) {
            double fps = (double)fps_frames * 1000.0 / (double)(now - last_fps_tick);
            char title[512];
            snprintf(title, sizeof(title),
                     "XpLinux-3D Windowed OpenGL | %s | %.1f FPS (ESC to exit)",
                     renderer, fps);
            SetWindowTextA(g_main_hwnd, title);
            fps_frames = 0;
            last_fps_tick = now;
        }

        if (opts.max_frames > 0 && frames_rendered >= opts.max_frames) {
            log_msg("Reached requested frame count (%lu).", frames_rendered);
            running = 0;
        }
    }

    log_msg("Render loop finished cleanly after %lu frames.", frames_rendered);
    log_msg("PASS: VENDOR=\"%s\" RENDERER=\"%s\" VERSION=\"%s\" EXT_LEN=%lu FRAMES_RENDERED=%lu",
            vendor, renderer, version, ext_len, frames_rendered);
    exit_code = 0;

cleanup:
    g_gl_ready = 0;
    if (hglrc) {
        wglMakeCurrent(NULL, NULL);
        wglDeleteContext(hglrc);
        hglrc = NULL;
    }
    if (hdc && g_main_hwnd) {
        ReleaseDC(g_main_hwnd, hdc);
        hdc = NULL;
    }
    if (g_main_hwnd) {
        HWND hw = g_main_hwnd;
        g_main_hwnd = NULL;
        if (IsWindow(hw)) {
            DestroyWindow(hw);
        }
    }
    if (fullscreen_active) {
        ChangeDisplaySettingsA(NULL, 0);
        log_msg("Restored desktop display mode.");
    }
    UnregisterClassA(MAIN_CLASS, hInstance);
    log_msg("wgl_window_test exiting with code %d.", exit_code);
    if (g_log) {
        fclose(g_log);
        g_log = NULL;
    }
    return exit_code;
}
