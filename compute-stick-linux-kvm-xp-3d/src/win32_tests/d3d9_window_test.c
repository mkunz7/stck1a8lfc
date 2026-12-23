/*
 * d3d9_window_test.c
 *
 * Self-contained Win32 Windowed/Fullscreen Direct3D 9 diagnostic & 3D test
 * targeting Windows XP SP3 32-bit (i686-w64-mingw32-gcc).
 *
 * Dynamically loads d3d9.dll via LoadLibraryA("d3d9.dll") + GetProcAddress
 * and records the exact loaded DLL path via GetModuleFileNameA so local
 * WineD3D d3d9.dll vs system32\d3d9.dll is proven unambiguously in the log.
 *
 * CLI options (parsed from GetCommandLineA()):
 *   --frames N      Exit with code 0 automatically after rendering N frames.
 *   --fullscreen    Use 800x600 D3DFMT_X8R8G8B8 fullscreen instead of 640x480 window.
 *   --log <path>    Write flushed step-by-step log + PASS summary to <path>
 *                   (default: d3d9_window_test.log).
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
#define CINTERFACE
#define COBJMACROS
#define __USE_MINGW_ANSI_STDIO 1

#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>

typedef IDirect3D9 *(WINAPI *PFN_Direct3DCreate9)(UINT SDKVersion);

#define LOAD_PROC(dst, expr) do { \
    FARPROC _fp = (FARPROC)(expr); \
    memcpy(&(dst), &_fp, sizeof(dst)); \
} while (0)

#define TEST_FVF (D3DFVF_XYZ | D3DFVF_DIFFUSE)

typedef struct {
    float x, y, z;
    DWORD color;
} ColorVertex;

typedef struct {
    int fullscreen;
    unsigned long max_frames;
    char log_path[MAX_PATH];
} AppOptions;

static FILE *g_log = NULL;
static DWORD g_start_tick = 0;
static HWND g_main_hwnd = NULL;
static int g_client_w = 640;
static int g_client_h = 480;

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
    strcpy(opts->log_path, "d3d9_window_test.log");

    if (!next_cmd_token(&p, tok, sizeof(tok))) {
        return;
    }

    while (next_cmd_token(&p, tok, sizeof(tok))) {
        if (strcmp(tok, "--fullscreen") == 0) {
            opts->fullscreen = 1;
        } else if (strcmp(tok, "--frames") == 0) {
            if (next_cmd_token(&p, tok, sizeof(tok))) {
                opts->max_frames = strtoul(tok, NULL, 10);
            }
        } else if (strncmp(tok, "--frames=", 9) == 0) {
            opts->max_frames = strtoul(tok + 9, NULL, 10);
        } else if (strcmp(tok, "--log") == 0) {
            if (next_cmd_token(&p, tok, sizeof(tok)) && tok[0] != '\0') {
                snprintf(opts->log_path, sizeof(opts->log_path), "%.259s", tok);
            }
        } else if (strncmp(tok, "--log=", 6) == 0 && tok[6] != '\0') {
            snprintf(opts->log_path, sizeof(opts->log_path), "%.259s", tok + 6);
        }
    }
}

static void mat_identity(D3DMATRIX *m)
{
    memset(m, 0, sizeof(*m));
    m->_11 = 1.0f;
    m->_22 = 1.0f;
    m->_33 = 1.0f;
    m->_44 = 1.0f;
}

static void mat_mul(D3DMATRIX *out, const D3DMATRIX *a, const D3DMATRIX *b)
{
    D3DMATRIX r;
    const float *pa = &a->_11;
    const float *pb = &b->_11;
    float *pr = &r._11;
    int i, j, k;

    for (i = 0; i < 4; i++) {
        for (j = 0; j < 4; j++) {
            float sum = 0.0f;
            for (k = 0; k < 4; k++) {
                sum += pa[i * 4 + k] * pb[k * 4 + j];
            }
            pr[i * 4 + j] = sum;
        }
    }
    *out = r;
}

static void mat_world_rot_trans(D3DMATRIX *out, float rx, float ry, float rz,
                                float tx, float ty, float tz)
{
    D3DMATRIX mx, my, mz, t, tmp;
    float cx = cosf(rx), sx = sinf(rx);
    float cy = cosf(ry), sy = sinf(ry);
    float cz = cosf(rz), sz = sinf(rz);

    mat_identity(&mx);
    mx._22 =  cx; mx._23 = sx;
    mx._32 = -sx; mx._33 = cx;

    mat_identity(&my);
    my._11 = cy; my._13 = -sy;
    my._31 = sy; my._33 =  cy;

    mat_identity(&mz);
    mz._11 =  cz; mz._12 = sz;
    mz._21 = -sz; mz._22 = cz;

    mat_identity(&t);
    t._41 = tx;
    t._42 = ty;
    t._43 = tz;

    mat_mul(&tmp, &mx, &my);
    mat_mul(&mx, &tmp, &mz);
    mat_mul(out, &mx, &t);
}

static void mat_look_at_lh(D3DMATRIX *out,
                           float ex, float ey, float ez,
                           float ax, float ay, float az,
                           float ux, float uy, float uz)
{
    float zx = ax - ex, zy = ay - ey, zz = az - ez;
    float zlen = sqrtf(zx * zx + zy * zy + zz * zz);
    float xx, xy, xz, xlen;
    float yx, yy, yz;

    if (zlen > 1e-6f) {
        zx /= zlen; zy /= zlen; zz /= zlen;
    }
    /* x = normalize(cross(up, z)) */
    xx = uy * zz - uz * zy;
    xy = uz * zx - ux * zz;
    xz = ux * zy - uy * zx;
    xlen = sqrtf(xx * xx + xy * xy + xz * xz);
    if (xlen > 1e-6f) {
        xx /= xlen; xy /= xlen; xz /= xlen;
    }
    /* y = cross(z, x) */
    yx = zy * xz - zz * xy;
    yy = zz * xx - zx * xz;
    yz = zx * xy - zy * xx;

    memset(out, 0, sizeof(*out));
    out->_11 = xx; out->_12 = yx; out->_13 = zx;
    out->_21 = xy; out->_22 = yy; out->_23 = zy;
    out->_31 = xz; out->_32 = yz; out->_33 = zz;
    out->_41 = -(xx * ex + xy * ey + xz * ez);
    out->_42 = -(yx * ex + yy * ey + yz * ez);
    out->_43 = -(zx * ex + zy * ey + zz * ez);
    out->_44 = 1.0f;
}

static void mat_perspective_fov_lh(D3DMATRIX *out, float fovy_rad, float aspect,
                                   float zn, float zf)
{
    float ys = 1.0f / tanf(fovy_rad * 0.5f);
    float xs = ys / (aspect > 0.001f ? aspect : 1.0f);

    memset(out, 0, sizeof(*out));
    out->_11 = xs;
    out->_22 = ys;
    out->_33 = zf / (zf - zn);
    out->_34 = 1.0f;
    out->_43 = (-zn * zf) / (zf - zn);
}

static LRESULT CALLBACK main_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_SIZE:
        g_client_w = (int)LOWORD(lParam);
        g_client_h = (int)HIWORD(lParam);
        if (g_client_w <= 0) g_client_w = 1;
        if (g_client_h <= 0) g_client_h = 1;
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

/* 36 vertices for a 3D colored cube (12 triangles) + 3 vertices for a spinning 3D colored triangle = 39 vertices */
static void build_scene_vertices(ColorVertex *v)
{
    static const ColorVertex src[39] = {
        /* Cube Front (z = -0.9) */
        { -0.9f, -0.9f, -0.9f, D3DCOLOR_XRGB(255,  60,  60) },
        { -0.9f,  0.9f, -0.9f, D3DCOLOR_XRGB( 60, 180, 255) },
        {  0.9f,  0.9f, -0.9f, D3DCOLOR_XRGB( 60, 255, 120) },
        { -0.9f, -0.9f, -0.9f, D3DCOLOR_XRGB(255,  60,  60) },
        {  0.9f,  0.9f, -0.9f, D3DCOLOR_XRGB( 60, 255, 120) },
        {  0.9f, -0.9f, -0.9f, D3DCOLOR_XRGB(255, 220,  60) },

        /* Cube Back (z = +0.9) */
        {  0.9f, -0.9f,  0.9f, D3DCOLOR_XRGB(255,  60, 255) },
        {  0.9f,  0.9f,  0.9f, D3DCOLOR_XRGB(110,  60, 255) },
        { -0.9f,  0.9f,  0.9f, D3DCOLOR_XRGB(255, 255,  60) },
        {  0.9f, -0.9f,  0.9f, D3DCOLOR_XRGB(255,  60, 255) },
        { -0.9f,  0.9f,  0.9f, D3DCOLOR_XRGB(255, 255,  60) },
        { -0.9f, -0.9f,  0.9f, D3DCOLOR_XRGB( 60, 255, 255) },

        /* Cube Top (y = +0.9) */
        { -0.9f,  0.9f, -0.9f, D3DCOLOR_XRGB( 60, 255,  90) },
        { -0.9f,  0.9f,  0.9f, D3DCOLOR_XRGB(255, 110, 200) },
        {  0.9f,  0.9f,  0.9f, D3DCOLOR_XRGB( 60, 230, 255) },
        { -0.9f,  0.9f, -0.9f, D3DCOLOR_XRGB( 60, 255,  90) },
        {  0.9f,  0.9f,  0.9f, D3DCOLOR_XRGB( 60, 230, 255) },
        {  0.9f,  0.9f, -0.9f, D3DCOLOR_XRGB(240, 255,  60) },

        /* Cube Bottom (y = -0.9) */
        { -0.9f, -0.9f,  0.9f, D3DCOLOR_XRGB(255, 140,  40) },
        { -0.9f, -0.9f, -0.9f, D3DCOLOR_XRGB( 80, 255, 160) },
        {  0.9f, -0.9f, -0.9f, D3DCOLOR_XRGB( 60, 140, 255) },
        { -0.9f, -0.9f,  0.9f, D3DCOLOR_XRGB(255, 140,  40) },
        {  0.9f, -0.9f, -0.9f, D3DCOLOR_XRGB( 60, 140, 255) },
        {  0.9f, -0.9f,  0.9f, D3DCOLOR_XRGB(220,  40, 140) },

        /* Cube Right (x = +0.9) */
        {  0.9f, -0.9f, -0.9f, D3DCOLOR_XRGB(255,  80,  80) },
        {  0.9f,  0.9f, -0.9f, D3DCOLOR_XRGB(255, 255,  80) },
        {  0.9f,  0.9f,  0.9f, D3DCOLOR_XRGB( 80, 255,  80) },
        {  0.9f, -0.9f, -0.9f, D3DCOLOR_XRGB(255,  80,  80) },
        {  0.9f,  0.9f,  0.9f, D3DCOLOR_XRGB( 80, 255,  80) },
        {  0.9f, -0.9f,  0.9f, D3DCOLOR_XRGB( 80,  80, 255) },

        /* Cube Left (x = -0.9) */
        { -0.9f, -0.9f,  0.9f, D3DCOLOR_XRGB( 60, 210, 255) },
        { -0.9f,  0.9f,  0.9f, D3DCOLOR_XRGB(255, 180,  60) },
        { -0.9f,  0.9f, -0.9f, D3DCOLOR_XRGB(160, 255,  60) },
        { -0.9f, -0.9f,  0.9f, D3DCOLOR_XRGB( 60, 210, 255) },
        { -0.9f,  0.9f, -0.9f, D3DCOLOR_XRGB(160, 255,  60) },
        { -0.9f, -0.9f, -0.9f, D3DCOLOR_XRGB(255,  60, 160) },

        /* Spinning 3D RGB Triangle (indices 36..38) */
        {  0.0f,  1.15f, 0.0f, D3DCOLOR_XRGB(255,  50,  70) },
        {  1.05f, -0.95f, 0.0f, D3DCOLOR_XRGB( 50, 255,  90) },
        { -1.05f, -0.95f, 0.0f, D3DCOLOR_XRGB( 60, 120, 255) }
    };
    memcpy(v, src, sizeof(src));
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow)
{
    static const char *MAIN_CLASS = "XpLinux3DD3D9WindowClass";
    static const D3DFORMAT depth_candidates[] = {
        D3DFMT_D16, D3DFMT_D24S8, D3DFMT_D24X8, D3DFMT_D32
    };
    AppOptions opts;
    WNDCLASSEXA wc;
    DWORD style, ex_style;
    RECT rc;
    HMODULE h_d3d9_dll = NULL;
    char d3d9_dll_path[MAX_PATH] = "(unloaded)";
    PFN_Direct3DCreate9 p_Direct3DCreate9 = NULL;
    IDirect3D9 *d3d9 = NULL;
    IDirect3DDevice9 *dev = NULL;
    IDirect3DVertexBuffer9 *vb = NULL;
    D3DADAPTER_IDENTIFIER9 ident;
    D3DDISPLAYMODE d3ddm;
    D3DPRESENT_PARAMETERS d3dpp;
    const char *vp_mode_str = "UNKNOWN";
    HRESULT hr;
    unsigned long frames_rendered = 0;
    unsigned long fps_frames = 0;
    DWORD last_fps_tick;
    int exit_code = 1;
    int running = 1;
    size_t df_idx;

    (void)hPrevInstance;
    (void)lpCmdLine;
    (void)nCmdShow;

    g_start_tick = GetTickCount();
    parse_options(&opts);

    g_log = fopen(opts.log_path, "w");
    log_msg("d3d9_window_test starting. cmdline=%s", GetCommandLineA());
    log_msg("Options: fullscreen=%d max_frames=%lu log=%s",
            opts.fullscreen, opts.max_frames, opts.log_path);

    /* Step 1: Explicitly load d3d9.dll and log exact module path */
    log_msg("Step 1: Calling LoadLibraryA(\"d3d9.dll\")...");
    h_d3d9_dll = LoadLibraryA("d3d9.dll");
    if (!h_d3d9_dll) {
        log_msg("FAIL: LoadLibraryA(\"d3d9.dll\") failed (err=%lu)", (unsigned long)GetLastError());
        goto cleanup;
    }
    if (GetModuleFileNameA(h_d3d9_dll, d3d9_dll_path, sizeof(d3d9_dll_path)) == 0) {
        snprintf(d3d9_dll_path, sizeof(d3d9_dll_path), "(GetModuleFileNameA err=%lu)",
                 (unsigned long)GetLastError());
    }
    log_msg("Loaded d3d9.dll: path=\"%s\" base=%p", d3d9_dll_path, (void *)h_d3d9_dll);

    LOAD_PROC(p_Direct3DCreate9, GetProcAddress(h_d3d9_dll, "Direct3DCreate9"));
    if (!p_Direct3DCreate9) {
        log_msg("FAIL: GetProcAddress(\"Direct3DCreate9\") failed (err=%lu)",
                (unsigned long)GetLastError());
        goto cleanup;
    }
    log_msg("Resolved Direct3DCreate9=%p", (void *)(INT_PTR)p_Direct3DCreate9);

    /* Step 2: Create IDirect3D9 */
    log_msg("Step 2: Calling Direct3DCreate9(D3D_SDK_VERSION=%u)...", (unsigned int)D3D_SDK_VERSION);
    d3d9 = p_Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d9) {
        log_msg("FAIL: Direct3DCreate9 returned NULL.");
        goto cleanup;
    }
    log_msg("IDirect3D9 created: %p", (void *)d3d9);

    /* Step 3: Query Adapter Identifier & Display Mode */
    memset(&ident, 0, sizeof(ident));
    hr = IDirect3D9_GetAdapterIdentifier(d3d9, D3DADAPTER_DEFAULT, 0, &ident);
    if (FAILED(hr)) {
        log_msg("WARN: GetAdapterIdentifier failed hr=0x%08lX", (unsigned long)hr);
        strcpy(ident.Description, "Unknown D3D9 Adapter");
    } else {
        log_msg("Adapter Driver      = \"%s\"", ident.Driver);
        log_msg("Adapter Description = \"%s\"", ident.Description);
        log_msg("Adapter DeviceName  = \"%s\"", ident.DeviceName);
        log_msg("Adapter PCI IDs     = Vendor=0x%04lX Device=0x%04lX SubSys=0x%08lX Rev=0x%02lX",
                (unsigned long)ident.VendorId, (unsigned long)ident.DeviceId,
                (unsigned long)ident.SubSysId, (unsigned long)ident.Revision);
    }

    memset(&d3ddm, 0, sizeof(d3ddm));
    hr = IDirect3D9_GetAdapterDisplayMode(d3d9, D3DADAPTER_DEFAULT, &d3ddm);
    if (FAILED(hr)) {
        log_msg("WARN: GetAdapterDisplayMode failed hr=0x%08lX; defaulting format to X8R8G8B8.",
                (unsigned long)hr);
        d3ddm.Format = D3DFMT_X8R8G8B8;
    } else {
        log_msg("Desktop DisplayMode = %ux%u @ %uHz fmt=%u",
                d3ddm.Width, d3ddm.Height, d3ddm.RefreshRate, (unsigned int)d3ddm.Format);
    }

    /* Step 4: Create Win32 Window */
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = main_wnd_proc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = MAIN_CLASS;
    if (!RegisterClassExA(&wc)) {
        log_msg("FAIL: RegisterClassExA failed (err=%lu)", (unsigned long)GetLastError());
        goto cleanup;
    }

    if (opts.fullscreen) {
        g_client_w = 800;
        g_client_h = 600;
        style = WS_POPUP | WS_VISIBLE;
        ex_style = WS_EX_APPWINDOW;
        rc.left = 0;
        rc.top = 0;
        rc.right = g_client_w;
        rc.bottom = g_client_h;
    } else {
        g_client_w = 640;
        g_client_h = 480;
        style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
        ex_style = WS_EX_APPWINDOW;
        rc.left = 0;
        rc.top = 0;
        rc.right = g_client_w;
        rc.bottom = g_client_h;
        AdjustWindowRectEx(&rc, style, FALSE, ex_style);
    }

    log_msg("Step 4: Creating window (%dx%d, fullscreen=%d)...",
            g_client_w, g_client_h, opts.fullscreen);
    g_main_hwnd = CreateWindowExA(
        ex_style, MAIN_CLASS,
        "XpLinux-3D Windowed D3D9 | Initializing...",
        style,
        opts.fullscreen ? 0 : 90,
        opts.fullscreen ? 0 : 70,
        rc.right - rc.left,
        rc.bottom - rc.top,
        NULL, NULL, hInstance, NULL);
    if (!g_main_hwnd) {
        log_msg("FAIL: CreateWindowExA failed (err=%lu)", (unsigned long)GetLastError());
        goto cleanup;
    }
    ShowWindow(g_main_hwnd, SW_SHOW);
    UpdateWindow(g_main_hwnd);

    /* Step 5: Create IDirect3DDevice9 (HW VP -> SW VP fallback, D16 -> D24 fallback) */
    log_msg("Step 5: Creating IDirect3DDevice9...");
    for (df_idx = 0; df_idx < sizeof(depth_candidates) / sizeof(depth_candidates[0]) && !dev; df_idx++) {
        D3DFORMAT zfmt = depth_candidates[df_idx];
        D3DFORMAT bbfmt = opts.fullscreen ? D3DFMT_X8R8G8B8 : d3ddm.Format;

        memset(&d3dpp, 0, sizeof(d3dpp));
        d3dpp.Windowed = opts.fullscreen ? FALSE : TRUE;
        d3dpp.SwapEffect = D3DSWAPEFFECT_DISCARD;
        d3dpp.BackBufferWidth = (UINT)g_client_w;
        d3dpp.BackBufferHeight = (UINT)g_client_h;
        d3dpp.BackBufferFormat = bbfmt;
        d3dpp.BackBufferCount = 1;
        d3dpp.hDeviceWindow = g_main_hwnd;
        d3dpp.EnableAutoDepthStencil = TRUE;
        d3dpp.AutoDepthStencilFormat = zfmt;
        d3dpp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;

        hr = IDirect3D9_CreateDevice(
            d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, g_main_hwnd,
            D3DCREATE_HARDWARE_VERTEXPROCESSING, &d3dpp, &dev);
        log_msg("CreateDevice(HAL, HW_VP, zfmt=%u, IMM) -> hr=0x%08lX",
                (unsigned int)zfmt, (unsigned long)hr);
        if (SUCCEEDED(hr) && dev) {
            vp_mode_str = "HW_VP";
            break;
        }

        hr = IDirect3D9_CreateDevice(
            d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, g_main_hwnd,
            D3DCREATE_SOFTWARE_VERTEXPROCESSING, &d3dpp, &dev);
        log_msg("CreateDevice(HAL, SW_VP, zfmt=%u, IMM) -> hr=0x%08lX",
                (unsigned int)zfmt, (unsigned long)hr);
        if (SUCCEEDED(hr) && dev) {
            vp_mode_str = "SW_VP";
            break;
        }

        /* Retry with DEFAULT presentation interval in case driver rejects IMMEDIATE */
        d3dpp.PresentationInterval = D3DPRESENT_INTERVAL_DEFAULT;
        hr = IDirect3D9_CreateDevice(
            d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, g_main_hwnd,
            D3DCREATE_SOFTWARE_VERTEXPROCESSING, &d3dpp, &dev);
        log_msg("CreateDevice(HAL, SW_VP, zfmt=%u, DEFAULT_INTERVAL) -> hr=0x%08lX",
                (unsigned int)zfmt, (unsigned long)hr);
        if (SUCCEEDED(hr) && dev) {
            vp_mode_str = "SW_VP";
            break;
        }
    }

    if (!dev) {
        log_msg("FAIL: Could not create IDirect3DDevice9 with any depth/VP combination.");
        goto cleanup;
    }
    log_msg("IDirect3DDevice9 created: %p (%s, AutoDepthStencilFormat=%u)",
            (void *)dev, vp_mode_str, (unsigned int)d3dpp.AutoDepthStencilFormat);

    /* Step 6: Create & fill Vertex Buffer */
    log_msg("Step 6: Creating VertexBuffer (39 vertices, %lu bytes)...",
            (unsigned long)(39 * sizeof(ColorVertex)));
    hr = IDirect3DDevice9_CreateVertexBuffer(
        dev, 39 * sizeof(ColorVertex), 0, TEST_FVF, D3DPOOL_MANAGED, &vb, NULL);
    if (FAILED(hr) || !vb) {
        log_msg("CreateVertexBuffer(MANAGED) hr=0x%08lX; retrying D3DPOOL_DEFAULT...",
                (unsigned long)hr);
        hr = IDirect3DDevice9_CreateVertexBuffer(
            dev, 39 * sizeof(ColorVertex), D3DUSAGE_WRITEONLY, TEST_FVF, D3DPOOL_DEFAULT, &vb, NULL);
        if (FAILED(hr) || !vb) {
            log_msg("FAIL: CreateVertexBuffer failed hr=0x%08lX", (unsigned long)hr);
            goto cleanup;
        }
    }

    {
        void *vb_ptr = NULL;
        ColorVertex verts[39];
        build_scene_vertices(verts);
        hr = IDirect3DVertexBuffer9_Lock(vb, 0, sizeof(verts), &vb_ptr, 0);
        if (FAILED(hr) || !vb_ptr) {
            log_msg("FAIL: VertexBuffer Lock failed hr=0x%08lX", (unsigned long)hr);
            goto cleanup;
        }
        memcpy(vb_ptr, verts, sizeof(verts));
        IDirect3DVertexBuffer9_Unlock(vb);
        log_msg("VertexBuffer filled and unlocked successfully.");
    }

    /* Configure fixed-function render states & view matrix */
    IDirect3DDevice9_SetRenderState(dev, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, D3DZB_TRUE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SHADEMODE, D3DSHADE_GOURAUD);

    {
        D3DMATRIX mat_view;
        mat_look_at_lh(&mat_view,
                       0.0f, 0.7f, -5.8f,
                       0.0f, 0.0f,  0.0f,
                       0.0f, 1.0f,  0.0f);
        IDirect3DDevice9_SetTransform(dev, D3DTS_VIEW, &mat_view);
    }

    {
        char init_title[512];
        snprintf(init_title, sizeof(init_title),
                 "XpLinux-3D Windowed D3D9 | %s (%s) | -- FPS (ESC to exit)",
                 ident.Description, vp_mode_str);
        SetWindowTextA(g_main_hwnd, init_title);
    }

    /* Step 7: Render loop */
    log_msg("Step 7: Entering render loop (target frames=%lu, 0=interactive)...", opts.max_frames);
    last_fps_tick = GetTickCount();

    while (running) {
        MSG msg;
        DWORD now;
        float t;
        D3DMATRIX mat_proj, mat_world;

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
        t = (float)(now - g_start_tick) * 0.0012f;

        mat_perspective_fov_lh(&mat_proj,
                               60.0f * 3.14159265f / 180.0f,
                               (float)g_client_w / (float)g_client_h,
                               0.5f, 100.0f);
        IDirect3DDevice9_SetTransform(dev, D3DTS_PROJECTION, &mat_proj);

        hr = IDirect3DDevice9_Clear(
            dev, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER,
            D3DCOLOR_XRGB(20, 26, 46), 1.0f, 0);
        if (FAILED(hr)) {
            log_msg("FAIL: Clear failed at frame %lu hr=0x%08lX",
                    frames_rendered, (unsigned long)hr);
            goto cleanup;
        }

        hr = IDirect3DDevice9_BeginScene(dev);
        if (SUCCEEDED(hr)) {
            IDirect3DDevice9_SetStreamSource(dev, 0, vb, 0, sizeof(ColorVertex));
            IDirect3DDevice9_SetFVF(dev, TEST_FVF);

            /* Left object: spinning 3D colored cube (12 triangles, start vertex 0) */
            mat_world_rot_trans(&mat_world, t, t * 1.3f, t * 0.7f, -1.35f, 0.0f, 0.0f);
            IDirect3DDevice9_SetTransform(dev, D3DTS_WORLD, &mat_world);
            IDirect3DDevice9_DrawPrimitive(dev, D3DPT_TRIANGLELIST, 0, 12);

            /* Right object: spinning 3D colored triangle (1 triangle, start vertex 36) */
            mat_world_rot_trans(&mat_world, 0.25f * sinf(t * 2.0f), -t * 1.6f, 0.15f * cosf(t),
                                1.40f, 0.0f, 0.0f);
            IDirect3DDevice9_SetTransform(dev, D3DTS_WORLD, &mat_world);
            IDirect3DDevice9_DrawPrimitive(dev, D3DPT_TRIANGLELIST, 36, 1);

            IDirect3DDevice9_EndScene(dev);
        } else {
            log_msg("FAIL: BeginScene failed at frame %lu hr=0x%08lX",
                    frames_rendered, (unsigned long)hr);
            goto cleanup;
        }

        hr = IDirect3DDevice9_Present(dev, NULL, NULL, NULL, NULL);
        if (hr == D3DERR_DEVICELOST) {
            log_msg("WARN: Present returned D3DERR_DEVICELOST at frame %lu", frames_rendered);
            Sleep(50);
            continue;
        } else if (FAILED(hr)) {
            log_msg("FAIL: Present failed at frame %lu hr=0x%08lX",
                    frames_rendered, (unsigned long)hr);
            goto cleanup;
        }

        frames_rendered++;
        fps_frames++;

        if (now - last_fps_tick >= 500) {
            double fps = (double)fps_frames * 1000.0 / (double)(now - last_fps_tick);
            char title[512];
            snprintf(title, sizeof(title),
                     "XpLinux-3D Windowed D3D9 | %s (%s) | %.1f FPS (ESC to exit)",
                     ident.Description, vp_mode_str, fps);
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
    log_msg("PASS: DLL_PATH=\"%s\" ADAPTER=\"%s\" VERTEX_PROC=%s FRAMES_RENDERED=%lu",
            d3d9_dll_path, ident.Description, vp_mode_str, frames_rendered);
    exit_code = 0;

cleanup:
    log_msg("Releasing D3D9 resources...");
    if (vb) {
        IDirect3DVertexBuffer9_Release(vb);
        vb = NULL;
        log_msg("Released IDirect3DVertexBuffer9.");
    }
    if (dev) {
        IDirect3DDevice9_Release(dev);
        dev = NULL;
        log_msg("Released IDirect3DDevice9.");
    }
    if (d3d9) {
        IDirect3D9_Release(d3d9);
        d3d9 = NULL;
        log_msg("Released IDirect3D9.");
    }
    if (g_main_hwnd) {
        HWND hw = g_main_hwnd;
        g_main_hwnd = NULL;
        if (IsWindow(hw)) {
            DestroyWindow(hw);
        }
    }
    UnregisterClassA(MAIN_CLASS, hInstance);
    if (h_d3d9_dll) {
        FreeLibrary(h_d3d9_dll);
        h_d3d9_dll = NULL;
        log_msg("Unloaded d3d9.dll.");
    }
    log_msg("d3d9_window_test exiting with code %d.", exit_code);
    if (g_log) {
        fclose(g_log);
        g_log = NULL;
    }
    return exit_code;
}
