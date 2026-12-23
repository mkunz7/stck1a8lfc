/*
 * d3d7_window_test.c
 *
 * Self-contained Win32 Windowed/Fullscreen DirectDraw 7 + Direct3D 7
 * diagnostic & 3D test targeting Windows XP SP3 32-bit (i686-w64-mingw32-gcc),
 * matching 1999 Unreal Engine 1 (Nerf ArenaBlast D3DDrv.dll) DDraw7/D3D7 usage.
 *
 * Tests all three DirectDraw7 instantiation paths:
 *   (default)   LoadLibraryA("ddraw.dll") -> GetProcAddress("DirectDrawCreateEx")
 *               -> DirectDrawCreateEx(NULL, &dd7, &IID_IDirectDraw7, NULL)
 *   --com       CoInitialize(NULL) -> CoCreateInstance(&CLSID_DirectDraw, NULL,
 *               CLSCTX_ALL, &IID_IDirectDraw7, &dd7) -> IDirectDraw7_Initialize(dd7, NULL)
 *               (exact UE1 D3DDrv.dll COM path; logs exact DLL owning dd7->lpVtbl!)
 *   --hook-com  Loads local ddraw.dll, queries DllGetClassObject(&CLSID_DirectDraw,
 *               &IID_IClassFactory), registers via CoRegisterClassObject so
 *               CoCreateInstance(&CLSID_DirectDraw) resolves to local ddraw.dll
 *               (with direct IClassFactory::CreateInstance fallback), then calls
 *               IDirectDraw7_Initialize(dd7, NULL).
 *
 * Additional CLI options (parsed from GetCommandLineA()):
 *   --frames N      Exit with code 0 automatically after rendering N frames.
 *   --fullscreen    Use 800x600x32 exclusive fullscreen instead of 640x480 window.
 *   --log <path>    Write flushed step-by-step log + PASS summary to <path>
 *                   (default: d3d7_window_test.log).
 */

#define INITGUID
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
#define DIRECTDRAW_VERSION 0x0700
#define DIRECT3D_VERSION   0x0700
#define __USE_MINGW_ANSI_STDIO 1

#include <windows.h>
#include <objbase.h>
#include <ddraw.h>
#include <d3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>

typedef HRESULT (WINAPI *PFN_DirectDrawCreateEx)(GUID *lpGuid, LPVOID *lplpDD, REFIID iid, IUnknown *pUnkOuter);
typedef HRESULT (STDAPICALLTYPE *PFN_DllGetClassObject)(REFCLSID rclsid, REFIID riid, LPVOID *ppv);

#define LOAD_PROC(dst, expr) do { \
    FARPROC _fp = (FARPROC)(expr); \
    memcpy(&(dst), &_fp, sizeof(dst)); \
} while (0)

#define MAKE_ARGB(a, r, g, b) \
    ((DWORD)((((DWORD)(a) & 0xFFu) << 24) | \
             (((DWORD)(r) & 0xFFu) << 16) | \
             (((DWORD)(g) & 0xFFu) << 8)  | \
              ((DWORD)(b) & 0xFFu)))

typedef struct {
    int use_com;
    int hook_com;
    int fullscreen;
    unsigned long max_frames;
    char log_path[MAX_PATH];
} AppOptions;

typedef struct {
    int found;
    int best_rank;
    int is_hardware;
    GUID guid;
    char name[128];
    char desc[256];
} D3D7DeviceChoice;

typedef struct {
    int found;
    int best_score;
    DDPIXELFORMAT pf;
} ZBufChoice;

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

static void format_guid(const GUID *g, char *buf, size_t buf_sz)
{
    if (!g) {
        snprintf(buf, buf_sz, "(null)");
        return;
    }
    snprintf(buf, buf_sz,
             "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
             (unsigned long)g->Data1,
             (unsigned int)g->Data2,
             (unsigned int)g->Data3,
             (unsigned int)g->Data4[0], (unsigned int)g->Data4[1],
             (unsigned int)g->Data4[2], (unsigned int)g->Data4[3],
             (unsigned int)g->Data4[4], (unsigned int)g->Data4[5],
             (unsigned int)g->Data4[6], (unsigned int)g->Data4[7]);
}

static void query_vtable_module_path(const void *com_obj, char *out_path, size_t out_sz)
{
    const void * const *vtbl_ptr;
    MEMORY_BASIC_INFORMATION mbi;

    snprintf(out_path, out_sz, "(unknown)");
    if (!com_obj) {
        return;
    }
    vtbl_ptr = (const void * const *)com_obj;
    if (!*vtbl_ptr) {
        return;
    }
    memset(&mbi, 0, sizeof(mbi));
    if (VirtualQuery(*vtbl_ptr, &mbi, sizeof(mbi)) > 0 && mbi.AllocationBase) {
        if (GetModuleFileNameA((HMODULE)mbi.AllocationBase, out_path, (DWORD)out_sz) > 0) {
            return;
        }
    }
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
    strcpy(opts->log_path, "d3d7_window_test.log");

    if (!next_cmd_token(&p, tok, sizeof(tok))) {
        return;
    }

    while (next_cmd_token(&p, tok, sizeof(tok))) {
        if (strcmp(tok, "--com") == 0) {
            opts->use_com = 1;
        } else if (strcmp(tok, "--hook-com") == 0) {
            opts->hook_com = 1;
            opts->use_com = 1;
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
    xx = uy * zz - uz * zy;
    xy = uz * zx - ux * zz;
    xz = ux * zy - uy * zx;
    xlen = sqrtf(xx * xx + xy * xy + xz * xz);
    if (xlen > 1e-6f) {
        xx /= xlen; xy /= xlen; xz /= xlen;
    }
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

static HRESULT CALLBACK enum_d3d7_devices_cb(LPSTR lpDeviceDescription,
                                             LPSTR lpDeviceName,
                                             LPD3DDEVICEDESC7 lpD3DDeviceDesc,
                                             LPVOID lpContext)
{
    D3D7DeviceChoice *choice = (D3D7DeviceChoice *)lpContext;
    char guid_str[64];
    int rank = 1;
    int is_hw = 0;

    if (!lpD3DDeviceDesc) {
        return D3DENUMRET_OK;
    }

    format_guid(&lpD3DDeviceDesc->deviceGUID, guid_str, sizeof(guid_str));
    is_hw = (lpD3DDeviceDesc->dwDevCaps & D3DDEVCAPS_HWRASTERIZATION) ? 1 : 0;

    if (IsEqualGUID(&lpD3DDeviceDesc->deviceGUID, &IID_IDirect3DTnLHalDevice)) {
        rank = 100;
    } else if (IsEqualGUID(&lpD3DDeviceDesc->deviceGUID, &IID_IDirect3DHALDevice)) {
        rank = 90;
    } else if (is_hw) {
        rank = 80;
    } else if (IsEqualGUID(&lpD3DDeviceDesc->deviceGUID, &IID_IDirect3DMMXDevice)) {
        rank = 40;
    } else if (IsEqualGUID(&lpD3DDeviceDesc->deviceGUID, &IID_IDirect3DRGBDevice)) {
        rank = 30;
    } else if (IsEqualGUID(&lpD3DDeviceDesc->deviceGUID, &IID_IDirect3DRefDevice)) {
        rank = 10;
    }

    log_msg("  [EnumDevices] name=\"%s\" desc=\"%s\" guid=%s devCaps=0x%08lX hw=%d rank=%d",
            lpDeviceName ? lpDeviceName : "(null)",
            lpDeviceDescription ? lpDeviceDescription : "(null)",
            guid_str,
            (unsigned long)lpD3DDeviceDesc->dwDevCaps,
            is_hw,
            rank);

    if (!choice->found || rank > choice->best_rank) {
        choice->found = 1;
        choice->best_rank = rank;
        choice->is_hardware = is_hw;
        choice->guid = lpD3DDeviceDesc->deviceGUID;
        snprintf(choice->name, sizeof(choice->name), "%s", lpDeviceName ? lpDeviceName : "D3D7Device");
        snprintf(choice->desc, sizeof(choice->desc), "%s", lpDeviceDescription ? lpDeviceDescription : "");
    }

    return D3DENUMRET_OK;
}

static HRESULT CALLBACK enum_zbuf_formats_cb(LPDDPIXELFORMAT lpDDPixFmt, LPVOID lpContext)
{
    ZBufChoice *zb = (ZBufChoice *)lpContext;
    int score = 0;

    if (!lpDDPixFmt) {
        return D3DENUMRET_OK;
    }

    log_msg("  [EnumZBuffer] flags=0x%08lX zBits=%lu stencilBits=%lu zMask=0x%08lX",
            (unsigned long)lpDDPixFmt->dwFlags,
            (unsigned long)lpDDPixFmt->dwZBufferBitDepth,
            (unsigned long)lpDDPixFmt->dwStencilBitDepth,
            (unsigned long)lpDDPixFmt->dwZBitMask);

    if (lpDDPixFmt->dwFlags & DDPF_ZBUFFER) {
        /* Prefer pure 16-bit Z-buffer as requested, with fallback to 16+stencil, 24, or 32 */
        if (lpDDPixFmt->dwZBufferBitDepth == 16 && !(lpDDPixFmt->dwFlags & DDPF_STENCILBUFFER)) {
            score = 100;
        } else if (lpDDPixFmt->dwZBufferBitDepth == 16) {
            score = 90;
        } else if (lpDDPixFmt->dwZBufferBitDepth == 24) {
            score = 70;
        } else if (lpDDPixFmt->dwZBufferBitDepth == 32) {
            score = 60;
        } else {
            score = 20;
        }

        if (!zb->found || score > zb->best_score) {
            zb->found = 1;
            zb->best_score = score;
            zb->pf = *lpDDPixFmt;
        }
    }

    return D3DENUMRET_OK;
}

static void set_lvertex(D3DLVERTEX *v, float x, float y, float z, DWORD color)
{
    v->x = x;
    v->y = y;
    v->z = z;
    v->dwReserved = 0;
    v->color = color;
    v->specular = MAKE_ARGB(255, 0, 0, 0);
    v->tu = 0.0f;
    v->tv = 0.0f;
}

static void build_cube_lvertices(D3DLVERTEX *v)
{
    /* Front (z = -0.9) */
    set_lvertex(&v[ 0], -0.9f, -0.9f, -0.9f, MAKE_ARGB(255, 255,  60,  60));
    set_lvertex(&v[ 1], -0.9f,  0.9f, -0.9f, MAKE_ARGB(255,  60, 180, 255));
    set_lvertex(&v[ 2],  0.9f,  0.9f, -0.9f, MAKE_ARGB(255,  60, 255, 120));
    set_lvertex(&v[ 3], -0.9f, -0.9f, -0.9f, MAKE_ARGB(255, 255,  60,  60));
    set_lvertex(&v[ 4],  0.9f,  0.9f, -0.9f, MAKE_ARGB(255,  60, 255, 120));
    set_lvertex(&v[ 5],  0.9f, -0.9f, -0.9f, MAKE_ARGB(255, 255, 220,  60));

    /* Back (z = +0.9) */
    set_lvertex(&v[ 6],  0.9f, -0.9f,  0.9f, MAKE_ARGB(255, 255,  60, 255));
    set_lvertex(&v[ 7],  0.9f,  0.9f,  0.9f, MAKE_ARGB(255, 110,  60, 255));
    set_lvertex(&v[ 8], -0.9f,  0.9f,  0.9f, MAKE_ARGB(255, 255, 255,  60));
    set_lvertex(&v[ 9],  0.9f, -0.9f,  0.9f, MAKE_ARGB(255, 255,  60, 255));
    set_lvertex(&v[10], -0.9f,  0.9f,  0.9f, MAKE_ARGB(255, 255, 255,  60));
    set_lvertex(&v[11], -0.9f, -0.9f,  0.9f, MAKE_ARGB(255,  60, 255, 255));

    /* Top (y = +0.9) */
    set_lvertex(&v[12], -0.9f,  0.9f, -0.9f, MAKE_ARGB(255,  60, 255,  90));
    set_lvertex(&v[13], -0.9f,  0.9f,  0.9f, MAKE_ARGB(255, 255, 110, 200));
    set_lvertex(&v[14],  0.9f,  0.9f,  0.9f, MAKE_ARGB(255,  60, 230, 255));
    set_lvertex(&v[15], -0.9f,  0.9f, -0.9f, MAKE_ARGB(255,  60, 255,  90));
    set_lvertex(&v[16],  0.9f,  0.9f,  0.9f, MAKE_ARGB(255,  60, 230, 255));
    set_lvertex(&v[17],  0.9f,  0.9f, -0.9f, MAKE_ARGB(255, 240, 255,  60));

    /* Bottom (y = -0.9) */
    set_lvertex(&v[18], -0.9f, -0.9f,  0.9f, MAKE_ARGB(255, 255, 140,  40));
    set_lvertex(&v[19], -0.9f, -0.9f, -0.9f, MAKE_ARGB(255,  80, 255, 160));
    set_lvertex(&v[20],  0.9f, -0.9f, -0.9f, MAKE_ARGB(255,  60, 140, 255));
    set_lvertex(&v[21], -0.9f, -0.9f,  0.9f, MAKE_ARGB(255, 255, 140,  40));
    set_lvertex(&v[22],  0.9f, -0.9f, -0.9f, MAKE_ARGB(255,  60, 140, 255));
    set_lvertex(&v[23],  0.9f, -0.9f,  0.9f, MAKE_ARGB(255, 220,  40, 140));

    /* Right (x = +0.9) */
    set_lvertex(&v[24],  0.9f, -0.9f, -0.9f, MAKE_ARGB(255, 255,  80,  80));
    set_lvertex(&v[25],  0.9f,  0.9f, -0.9f, MAKE_ARGB(255, 255, 255,  80));
    set_lvertex(&v[26],  0.9f,  0.9f,  0.9f, MAKE_ARGB(255,  80, 255,  80));
    set_lvertex(&v[27],  0.9f, -0.9f, -0.9f, MAKE_ARGB(255, 255,  80,  80));
    set_lvertex(&v[28],  0.9f,  0.9f,  0.9f, MAKE_ARGB(255,  80, 255,  80));
    set_lvertex(&v[29],  0.9f, -0.9f,  0.9f, MAKE_ARGB(255,  80,  80, 255));

    /* Left (x = -0.9) */
    set_lvertex(&v[30], -0.9f, -0.9f,  0.9f, MAKE_ARGB(255,  60, 210, 255));
    set_lvertex(&v[31], -0.9f,  0.9f,  0.9f, MAKE_ARGB(255, 255, 180,  60));
    set_lvertex(&v[32], -0.9f,  0.9f, -0.9f, MAKE_ARGB(255, 160, 255,  60));
    set_lvertex(&v[33], -0.9f, -0.9f,  0.9f, MAKE_ARGB(255,  60, 210, 255));
    set_lvertex(&v[34], -0.9f,  0.9f, -0.9f, MAKE_ARGB(255, 160, 255,  60));
    set_lvertex(&v[35], -0.9f, -0.9f, -0.9f, MAKE_ARGB(255, 255,  60, 160));
}

static void build_pyramid_lvertices(D3DLVERTEX *v)
{
    /* 4 side faces + 2 base triangles = 18 vertices */
    /* Front */
    set_lvertex(&v[ 0],  0.0f,  1.15f,  0.0f, MAKE_ARGB(255, 255,  50,  80));
    set_lvertex(&v[ 1],  0.95f, -0.9f, -0.95f, MAKE_ARGB(255,  50, 120, 255));
    set_lvertex(&v[ 2], -0.95f, -0.9f, -0.95f, MAKE_ARGB(255,  50, 255, 110));
    /* Right */
    set_lvertex(&v[ 3],  0.0f,  1.15f,  0.0f, MAKE_ARGB(255, 255,  50,  80));
    set_lvertex(&v[ 4],  0.95f, -0.9f,  0.95f, MAKE_ARGB(255, 255, 240,  50));
    set_lvertex(&v[ 5],  0.95f, -0.9f, -0.95f, MAKE_ARGB(255,  50, 120, 255));
    /* Back */
    set_lvertex(&v[ 6],  0.0f,  1.15f,  0.0f, MAKE_ARGB(255, 255,  50,  80));
    set_lvertex(&v[ 7], -0.95f, -0.9f,  0.95f, MAKE_ARGB(255, 230,  50, 255));
    set_lvertex(&v[ 8],  0.95f, -0.9f,  0.95f, MAKE_ARGB(255, 255, 240,  50));
    /* Left */
    set_lvertex(&v[ 9],  0.0f,  1.15f,  0.0f, MAKE_ARGB(255, 255,  50,  80));
    set_lvertex(&v[10], -0.95f, -0.9f, -0.95f, MAKE_ARGB(255,  50, 255, 110));
    set_lvertex(&v[11], -0.95f, -0.9f,  0.95f, MAKE_ARGB(255, 230,  50, 255));
    /* Base (2 triangles) */
    set_lvertex(&v[12], -0.95f, -0.9f, -0.95f, MAKE_ARGB(255,  50, 255, 110));
    set_lvertex(&v[13],  0.95f, -0.9f, -0.95f, MAKE_ARGB(255,  50, 120, 255));
    set_lvertex(&v[14],  0.95f, -0.9f,  0.95f, MAKE_ARGB(255, 255, 240,  50));
    set_lvertex(&v[15], -0.95f, -0.9f, -0.95f, MAKE_ARGB(255,  50, 255, 110));
    set_lvertex(&v[16],  0.95f, -0.9f,  0.95f, MAKE_ARGB(255, 255, 240,  50));
    set_lvertex(&v[17], -0.95f, -0.9f,  0.95f, MAKE_ARGB(255, 230,  50, 255));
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

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow)
{
    static const char *MAIN_CLASS = "XpLinux3DD3D7WindowClass";
    AppOptions opts;
    WNDCLASSEXA wc;
    DWORD style, ex_style;
    RECT rc;
    int com_initialized = 0;
    DWORD com_reg_cookie = 0;
    int com_reg_active = 0;
    DWORD com_reg_cookie7 = 0;
    int com_reg_active7 = 0;
    IClassFactory *hook_cf = NULL;
    IClassFactory *hook_cf7 = NULL;
    HMODULE h_ddraw_dll = NULL;
    char ddraw_dll_path[MAX_PATH] = "(none)";
    char vtbl_dll_path[MAX_PATH] = "(unknown)";
    const char *load_mode_str = "DirectDrawCreateEx";
    IDirectDraw7 *dd7 = NULL;
    IDirect3D7 *d3d7 = NULL;
    IDirectDrawSurface7 *dds_primary = NULL;
    IDirectDrawSurface7 *dds_rt = NULL;
    IDirectDrawSurface7 *dds_zbuf = NULL;
    IDirectDrawClipper *clipper = NULL;
    IDirect3DDevice7 *d3ddev7 = NULL;
    DDDEVICEIDENTIFIER2 ddi2;
    D3D7DeviceChoice dev_choice;
    ZBufChoice zbuf_choice;
    DWORD rt_width = 640;
    DWORD rt_height = 480;
    int using_flip_chain = 0;
    D3DLVERTEX cube_verts[36];
    D3DLVERTEX pyr_verts[18];
    HRESULT hr;
    unsigned long frames_rendered = 0;
    unsigned long fps_frames = 0;
    DWORD last_fps_tick;
    int exit_code = 1;
    int running = 1;

    (void)hPrevInstance;
    (void)lpCmdLine;
    (void)nCmdShow;

    g_start_tick = GetTickCount();
    parse_options(&opts);

    if (opts.hook_com) {
        load_mode_str = "COM+HookLocalDllGetClassObject";
    } else if (opts.use_com) {
        load_mode_str = "COM(CoCreateInstance)";
    }

    g_log = fopen(opts.log_path, "w");
    log_msg("d3d7_window_test starting. cmdline=%s", GetCommandLineA());
    log_msg("Options: mode=%s fullscreen=%d max_frames=%lu log=%s",
            load_mode_str, opts.fullscreen, opts.max_frames, opts.log_path);

    /* Step 1: Create Win32 Window */
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = main_wnd_proc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = MAIN_CLASS;
    if (!RegisterClassExA(&wc)) {
        log_msg("FAIL: RegisterClassExA failed (err=%lu)", (unsigned long)GetLastError());
        goto cleanup;
    }

    if (opts.fullscreen) {
        g_client_w = 800;
        g_client_h = 600;
        rt_width = 800;
        rt_height = 600;
        style = WS_POPUP | WS_VISIBLE;
        ex_style = WS_EX_APPWINDOW;
        rc.left = 0;
        rc.top = 0;
        rc.right = g_client_w;
        rc.bottom = g_client_h;
    } else {
        g_client_w = 640;
        g_client_h = 480;
        rt_width = 640;
        rt_height = 480;
        style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
        ex_style = WS_EX_APPWINDOW;
        rc.left = 0;
        rc.top = 0;
        rc.right = g_client_w;
        rc.bottom = g_client_h;
        AdjustWindowRectEx(&rc, style, FALSE, ex_style);
    }

    log_msg("Step 1: Creating window (%dx%d, fullscreen=%d)...",
            g_client_w, g_client_h, opts.fullscreen);
    g_main_hwnd = CreateWindowExA(
        ex_style, MAIN_CLASS,
        "XpLinux-3D Windowed D3D7 | Initializing...",
        style,
        opts.fullscreen ? 0 : 100,
        opts.fullscreen ? 0 : 80,
        rc.right - rc.left,
        rc.bottom - rc.top,
        NULL, NULL, hInstance, NULL);
    if (!g_main_hwnd) {
        log_msg("FAIL: CreateWindowExA failed (err=%lu)", (unsigned long)GetLastError());
        goto cleanup;
    }
    ShowWindow(g_main_hwnd, SW_SHOW);
    UpdateWindow(g_main_hwnd);

    /* Step 2: Instantiate IDirectDraw7 via DirectDrawCreateEx, --com, or --hook-com */
    if (opts.use_com) {
        log_msg("Step 2: Calling CoInitialize(NULL)...");
        hr = CoInitialize(NULL);
        log_msg("CoInitialize(NULL) -> hr=0x%08lX", (unsigned long)hr);
        if (FAILED(hr)) {
            log_msg("FAIL: CoInitialize failed hr=0x%08lX", (unsigned long)hr);
            goto cleanup;
        }
        com_initialized = 1;

        if (opts.hook_com) {
            PFN_DllGetClassObject p_DllGetClassObject = NULL;
            log_msg("[hook-com] Calling LoadLibraryA(\"ddraw.dll\") to bind local ddraw.dll...");
            h_ddraw_dll = LoadLibraryA("ddraw.dll");
            if (!h_ddraw_dll) {
                log_msg("FAIL: [hook-com] LoadLibraryA(\"ddraw.dll\") failed (err=%lu)",
                        (unsigned long)GetLastError());
                goto cleanup;
            }
            if (GetModuleFileNameA(h_ddraw_dll, ddraw_dll_path, sizeof(ddraw_dll_path)) == 0) {
                strcpy(ddraw_dll_path, "(GetModuleFileNameA failed)");
            }
            log_msg("[hook-com] Loaded ddraw.dll path=\"%s\" base=%p",
                    ddraw_dll_path, (void *)h_ddraw_dll);

            LOAD_PROC(p_DllGetClassObject, GetProcAddress(h_ddraw_dll, "DllGetClassObject"));
            log_msg("[hook-com] DllGetClassObject=%p", (void *)(INT_PTR)p_DllGetClassObject);
            if (!p_DllGetClassObject) {
                log_msg("FAIL: [hook-com] ddraw.dll does not export DllGetClassObject");
                goto cleanup;
            }

            hr = p_DllGetClassObject(&CLSID_DirectDraw, &IID_IClassFactory, (void **)&hook_cf);
            log_msg("[hook-com] DllGetClassObject(CLSID_DirectDraw, IID_IClassFactory) -> hr=0x%08lX cf=%p",
                    (unsigned long)hr, (void *)hook_cf);
            if (SUCCEEDED(hr) && hook_cf) {
                hr = CoRegisterClassObject(&CLSID_DirectDraw, (IUnknown *)hook_cf,
                                           CLSCTX_INPROC_SERVER, REGCLS_MULTIPLEUSE, &com_reg_cookie);
                log_msg("[hook-com] CoRegisterClassObject(CLSID_DirectDraw) -> hr=0x%08lX cookie=%lu",
                        (unsigned long)hr, (unsigned long)com_reg_cookie);
                if (SUCCEEDED(hr)) {
                    com_reg_active = 1;
                }
            }

            hr = p_DllGetClassObject(&CLSID_DirectDraw7, &IID_IClassFactory, (void **)&hook_cf7);
            log_msg("[hook-com] DllGetClassObject(CLSID_DirectDraw7, IID_IClassFactory) -> hr=0x%08lX cf7=%p",
                    (unsigned long)hr, (void *)hook_cf7);
            if (SUCCEEDED(hr) && hook_cf7) {
                hr = CoRegisterClassObject(&CLSID_DirectDraw7, (IUnknown *)hook_cf7,
                                           CLSCTX_INPROC_SERVER, REGCLS_MULTIPLEUSE, &com_reg_cookie7);
                log_msg("[hook-com] CoRegisterClassObject(CLSID_DirectDraw7) -> hr=0x%08lX cookie7=%lu",
                        (unsigned long)hr, (unsigned long)com_reg_cookie7);
                if (SUCCEEDED(hr)) {
                    com_reg_active7 = 1;
                }
            }
        }

        /* Exact Unreal Engine 1 D3DDrv.dll COM sequence: CoCreateInstance(CLSID_DirectDraw, IID_IDirectDraw7) */
        log_msg("Calling CoCreateInstance(CLSID_DirectDraw, NULL, CLSCTX_ALL, IID_IDirectDraw7)...");
        hr = CoCreateInstance(&CLSID_DirectDraw, NULL, CLSCTX_ALL, &IID_IDirectDraw7, (void **)&dd7);
        log_msg("CoCreateInstance(CLSID_DirectDraw, IID_IDirectDraw7) -> hr=0x%08lX dd7=%p",
                (unsigned long)hr, (void *)dd7);

        if (FAILED(hr) || !dd7) {
            log_msg("Trying CoCreateInstance(CLSID_DirectDraw7, IID_IDirectDraw7) fallback...");
            hr = CoCreateInstance(&CLSID_DirectDraw7, NULL, CLSCTX_ALL, &IID_IDirectDraw7, (void **)&dd7);
            log_msg("CoCreateInstance(CLSID_DirectDraw7, IID_IDirectDraw7) -> hr=0x%08lX dd7=%p",
                    (unsigned long)hr, (void *)dd7);
        }

        if ((FAILED(hr) || !dd7) && opts.hook_com && hook_cf) {
            log_msg("[hook-com] Trying direct IClassFactory::CreateInstance(IID_IDirectDraw7)...");
            hr = IClassFactory_CreateInstance(hook_cf, NULL, &IID_IDirectDraw7, (void **)&dd7);
            log_msg("[hook-com] IClassFactory::CreateInstance -> hr=0x%08lX dd7=%p",
                    (unsigned long)hr, (void *)dd7);
        }

        if (FAILED(hr) || !dd7) {
            log_msg("FAIL: COM creation of IDirectDraw7 failed hr=0x%08lX", (unsigned long)hr);
            goto cleanup;
        }

        query_vtable_module_path(dd7, vtbl_dll_path, sizeof(vtbl_dll_path));
        {
            HMODULE h_inmem = GetModuleHandleA("ddraw.dll");
            if (!opts.hook_com && h_inmem) {
                GetModuleFileNameA(h_inmem, ddraw_dll_path, sizeof(ddraw_dll_path));
            }
        }
        log_msg("COM IDirectDraw7 vtable owned by module: \"%s\" (GetModuleHandle ddraw.dll=\"%s\")",
                vtbl_dll_path, ddraw_dll_path);

        log_msg("Calling IDirectDraw7_Initialize(dd7, NULL)...");
        hr = IDirectDraw7_Initialize(dd7, NULL);
        log_msg("IDirectDraw7_Initialize(NULL) -> hr=0x%08lX", (unsigned long)hr);
        if (FAILED(hr) && hr != DDERR_ALREADYINITIALIZED) {
            log_msg("FAIL: IDirectDraw7_Initialize failed hr=0x%08lX", (unsigned long)hr);
            goto cleanup;
        }
    } else {
        PFN_DirectDrawCreateEx p_DirectDrawCreateEx = NULL;
        log_msg("Step 2: Calling LoadLibraryA(\"ddraw.dll\")...");
        h_ddraw_dll = LoadLibraryA("ddraw.dll");
        if (!h_ddraw_dll) {
            log_msg("FAIL: LoadLibraryA(\"ddraw.dll\") failed (err=%lu)",
                    (unsigned long)GetLastError());
            goto cleanup;
        }
        if (GetModuleFileNameA(h_ddraw_dll, ddraw_dll_path, sizeof(ddraw_dll_path)) == 0) {
            strcpy(ddraw_dll_path, "(GetModuleFileNameA failed)");
        }
        log_msg("Loaded ddraw.dll: path=\"%s\" base=%p", ddraw_dll_path, (void *)h_ddraw_dll);

        LOAD_PROC(p_DirectDrawCreateEx, GetProcAddress(h_ddraw_dll, "DirectDrawCreateEx"));
        if (!p_DirectDrawCreateEx) {
            log_msg("FAIL: GetProcAddress(\"DirectDrawCreateEx\") failed (err=%lu)",
                    (unsigned long)GetLastError());
            goto cleanup;
        }
        log_msg("Resolved DirectDrawCreateEx=%p", (void *)(INT_PTR)p_DirectDrawCreateEx);

        hr = p_DirectDrawCreateEx(NULL, (void **)&dd7, &IID_IDirectDraw7, NULL);
        log_msg("DirectDrawCreateEx(NULL, IID_IDirectDraw7) -> hr=0x%08lX dd7=%p",
                (unsigned long)hr, (void *)dd7);
        if (FAILED(hr) || !dd7) {
            log_msg("FAIL: DirectDrawCreateEx failed hr=0x%08lX", (unsigned long)hr);
            goto cleanup;
        }
        query_vtable_module_path(dd7, vtbl_dll_path, sizeof(vtbl_dll_path));
        log_msg("IDirectDraw7 vtable module: \"%s\"", vtbl_dll_path);
    }

    /* Step 3: Query adapter identifier & SetCooperativeLevel */
    memset(&ddi2, 0, sizeof(ddi2));
    hr = IDirectDraw7_GetDeviceIdentifier(dd7, &ddi2, 0);
    if (SUCCEEDED(hr)) {
        log_msg("DDraw7 Adapter: driver=\"%s\" desc=\"%s\" vendor=0x%04lX device=0x%04lX",
                ddi2.szDriver, ddi2.szDescription,
                (unsigned long)ddi2.dwVendorId, (unsigned long)ddi2.dwDeviceId);
    } else {
        log_msg("WARN: GetDeviceIdentifier failed hr=0x%08lX", (unsigned long)hr);
        strcpy(ddi2.szDescription, "Unknown DDraw7 Adapter");
    }

    if (opts.fullscreen) {
        log_msg("Step 3: SetCooperativeLevel(DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN | DDSCL_ALLOWREBOOT)...");
        hr = IDirectDraw7_SetCooperativeLevel(
            dd7, g_main_hwnd, DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN | DDSCL_ALLOWREBOOT);
        log_msg("SetCooperativeLevel(FULLSCREEN) -> hr=0x%08lX", (unsigned long)hr);
        if (FAILED(hr)) {
            log_msg("FAIL: SetCooperativeLevel(FULLSCREEN) failed hr=0x%08lX", (unsigned long)hr);
            goto cleanup;
        }
        log_msg("Calling SetDisplayMode(800, 600, 32, 0, 0)...");
        hr = IDirectDraw7_SetDisplayMode(dd7, 800, 600, 32, 0, 0);
        log_msg("SetDisplayMode(800x600x32) -> hr=0x%08lX", (unsigned long)hr);
        if (FAILED(hr)) {
            log_msg("Retrying SetDisplayMode(800, 600, 16, 0, 0)...");
            hr = IDirectDraw7_SetDisplayMode(dd7, 800, 600, 16, 0, 0);
            log_msg("SetDisplayMode(800x600x16) -> hr=0x%08lX", (unsigned long)hr);
            if (FAILED(hr)) {
                log_msg("FAIL: SetDisplayMode failed hr=0x%08lX", (unsigned long)hr);
                goto cleanup;
            }
        }
    } else {
        DDSURFACEDESC2 ddsd_cur;
        log_msg("Step 3: SetCooperativeLevel(DDSCL_NORMAL)...");
        hr = IDirectDraw7_SetCooperativeLevel(dd7, g_main_hwnd, DDSCL_NORMAL);
        log_msg("SetCooperativeLevel(DDSCL_NORMAL) -> hr=0x%08lX", (unsigned long)hr);
        if (FAILED(hr)) {
            log_msg("FAIL: SetCooperativeLevel(DDSCL_NORMAL) failed hr=0x%08lX", (unsigned long)hr);
            goto cleanup;
        }
        memset(&ddsd_cur, 0, sizeof(ddsd_cur));
        ddsd_cur.dwSize = sizeof(ddsd_cur);
        if (SUCCEEDED(IDirectDraw7_GetDisplayMode(dd7, &ddsd_cur))) {
            log_msg("Current desktop mode: %lux%lu %lubpp",
                    (unsigned long)ddsd_cur.dwWidth,
                    (unsigned long)ddsd_cur.dwHeight,
                    (unsigned long)ddsd_cur.ddpfPixelFormat.dwRGBBitCount);
        }
    }

    /* Step 4: Query IID_IDirect3D7 & enumerate 3D devices */
    log_msg("Step 4: QueryInterface(IID_IDirect3D7)...");
    hr = IDirectDraw7_QueryInterface(dd7, &IID_IDirect3D7, (void **)&d3d7);
    log_msg("QueryInterface(IID_IDirect3D7) -> hr=0x%08lX d3d7=%p", (unsigned long)hr, (void *)d3d7);
    if (FAILED(hr) || !d3d7) {
        log_msg("FAIL: QueryInterface(IID_IDirect3D7) failed hr=0x%08lX", (unsigned long)hr);
        goto cleanup;
    }

    memset(&dev_choice, 0, sizeof(dev_choice));
    log_msg("Enumerating Direct3D7 devices...");
    hr = IDirect3D7_EnumDevices(d3d7, enum_d3d7_devices_cb, &dev_choice);
    log_msg("IDirect3D7_EnumDevices -> hr=0x%08lX found=%d", (unsigned long)hr, dev_choice.found);
    if (FAILED(hr) || !dev_choice.found) {
        log_msg("FAIL: No Direct3D7 devices enumerated (hr=0x%08lX)", (unsigned long)hr);
        goto cleanup;
    }
    {
        char chosen_guid_str[64];
        format_guid(&dev_choice.guid, chosen_guid_str, sizeof(chosen_guid_str));
        log_msg("Selected D3D7 device: name=\"%s\" guid=%s hw=%d",
                dev_choice.name, chosen_guid_str, dev_choice.is_hardware);
    }

    /* Step 5: Create Primary Surface, Clipper (windowed), and 3D Render Target */
    log_msg("Step 5: Creating DirectDraw7 surfaces...");
    if (opts.fullscreen) {
        DDSURFACEDESC2 ddsd;
        memset(&ddsd, 0, sizeof(ddsd));
        ddsd.dwSize = sizeof(ddsd);
        ddsd.dwFlags = DDSD_CAPS | DDSD_BACKBUFFERCOUNT;
        ddsd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP | DDSCAPS_COMPLEX | DDSCAPS_3DDEVICE;
        ddsd.dwBackBufferCount = 1;
        hr = IDirectDraw7_CreateSurface(dd7, &ddsd, &dds_primary, NULL);
        log_msg("CreateSurface(Fullscreen Flip+3D Primary) -> hr=0x%08lX", (unsigned long)hr);
        if (SUCCEEDED(hr) && dds_primary) {
            DDSCAPS2 scaps;
            memset(&scaps, 0, sizeof(scaps));
            scaps.dwCaps = DDSCAPS_BACKBUFFER;
            hr = IDirectDrawSurface7_GetAttachedSurface(dds_primary, &scaps, &dds_rt);
            log_msg("GetAttachedSurface(BACKBUFFER) -> hr=0x%08lX rt=%p",
                    (unsigned long)hr, (void *)dds_rt);
            if (SUCCEEDED(hr) && dds_rt) {
                using_flip_chain = 1;
            }
        }
    }

    if (!dds_primary) {
        DDSURFACEDESC2 ddsd;
        memset(&ddsd, 0, sizeof(ddsd));
        ddsd.dwSize = sizeof(ddsd);
        ddsd.dwFlags = DDSD_CAPS;
        ddsd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
        hr = IDirectDraw7_CreateSurface(dd7, &ddsd, &dds_primary, NULL);
        log_msg("CreateSurface(DDSCAPS_PRIMARYSURFACE) -> hr=0x%08lX primary=%p",
                (unsigned long)hr, (void *)dds_primary);
        if (FAILED(hr) || !dds_primary) {
            log_msg("FAIL: CreateSurface(PRIMARY) failed hr=0x%08lX", (unsigned long)hr);
            goto cleanup;
        }
    }

    if (!opts.fullscreen) {
        hr = IDirectDraw7_CreateClipper(dd7, 0, &clipper, NULL);
        log_msg("CreateClipper -> hr=0x%08lX clipper=%p", (unsigned long)hr, (void *)clipper);
        if (FAILED(hr) || !clipper) {
            log_msg("FAIL: CreateClipper failed hr=0x%08lX", (unsigned long)hr);
            goto cleanup;
        }
        hr = IDirectDrawClipper_SetHWnd(clipper, 0, g_main_hwnd);
        log_msg("Clipper SetHWnd -> hr=0x%08lX", (unsigned long)hr);
        if (FAILED(hr)) {
            log_msg("FAIL: Clipper SetHWnd failed hr=0x%08lX", (unsigned long)hr);
            goto cleanup;
        }
        hr = IDirectDrawSurface7_SetClipper(dds_primary, clipper);
        log_msg("Primary SetClipper -> hr=0x%08lX", (unsigned long)hr);
        if (FAILED(hr)) {
            log_msg("FAIL: Primary SetClipper failed hr=0x%08lX", (unsigned long)hr);
            goto cleanup;
        }
    }

    if (!dds_rt) {
        DWORD rt_caps_tries[3];
        int num_tries = 0;
        int ti;

        if (dev_choice.is_hardware) {
            rt_caps_tries[num_tries++] = DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY;
            rt_caps_tries[num_tries++] = DDSCAPS_3DDEVICE;
            rt_caps_tries[num_tries++] = DDSCAPS_3DDEVICE | DDSCAPS_SYSTEMMEMORY;
        } else {
            rt_caps_tries[num_tries++] = DDSCAPS_3DDEVICE | DDSCAPS_SYSTEMMEMORY;
            rt_caps_tries[num_tries++] = DDSCAPS_3DDEVICE;
        }

        for (ti = 0; ti < num_tries && !dds_rt; ti++) {
            DDSURFACEDESC2 ddsd;
            memset(&ddsd, 0, sizeof(ddsd));
            ddsd.dwSize = sizeof(ddsd);
            ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
            ddsd.dwWidth = rt_width;
            ddsd.dwHeight = rt_height;
            ddsd.ddsCaps.dwCaps = rt_caps_tries[ti];
            hr = IDirectDraw7_CreateSurface(dd7, &ddsd, &dds_rt, NULL);
            log_msg("CreateSurface(RenderTarget %lux%lu caps=0x%08lX) -> hr=0x%08lX rt=%p",
                    (unsigned long)rt_width, (unsigned long)rt_height,
                    (unsigned long)rt_caps_tries[ti], (unsigned long)hr, (void *)dds_rt);
        }
        if (!dds_rt) {
            log_msg("FAIL: Could not create offscreen 3D render target.");
            goto cleanup;
        }
    }

    /* Step 6: Enumerate Z-buffer formats & attach Z-buffer */
    memset(&zbuf_choice, 0, sizeof(zbuf_choice));
    log_msg("Step 6: Enumerating Z-buffer formats for %s...", dev_choice.name);
    hr = IDirect3D7_EnumZBufferFormats(d3d7, &dev_choice.guid, enum_zbuf_formats_cb, &zbuf_choice);
    log_msg("EnumZBufferFormats -> hr=0x%08lX found=%d", (unsigned long)hr, zbuf_choice.found);
    if (SUCCEEDED(hr) && zbuf_choice.found) {
        DWORD zmem_first = dev_choice.is_hardware ? DDSCAPS_VIDEOMEMORY : DDSCAPS_SYSTEMMEMORY;
        DWORD zmem_second = dev_choice.is_hardware ? DDSCAPS_SYSTEMMEMORY : DDSCAPS_VIDEOMEMORY;
        DDSURFACEDESC2 zddsd;

        memset(&zddsd, 0, sizeof(zddsd));
        zddsd.dwSize = sizeof(zddsd);
        zddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
        zddsd.dwWidth = rt_width;
        zddsd.dwHeight = rt_height;
        zddsd.ddpfPixelFormat = zbuf_choice.pf;
        zddsd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | zmem_first;

        hr = IDirectDraw7_CreateSurface(dd7, &zddsd, &dds_zbuf, NULL);
        log_msg("CreateSurface(ZBuffer %lubit caps=0x%08lX) -> hr=0x%08lX",
                (unsigned long)zbuf_choice.pf.dwZBufferBitDepth,
                (unsigned long)zddsd.ddsCaps.dwCaps, (unsigned long)hr);
        if (FAILED(hr) || !dds_zbuf) {
            zddsd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | zmem_second;
            hr = IDirectDraw7_CreateSurface(dd7, &zddsd, &dds_zbuf, NULL);
            log_msg("CreateSurface(ZBuffer fallback caps=0x%08lX) -> hr=0x%08lX",
                    (unsigned long)zddsd.ddsCaps.dwCaps, (unsigned long)hr);
        }

        if (SUCCEEDED(hr) && dds_zbuf) {
            hr = IDirectDrawSurface7_AddAttachedSurface(dds_rt, dds_zbuf);
            log_msg("AddAttachedSurface(ZBuffer) -> hr=0x%08lX", (unsigned long)hr);
            if (FAILED(hr)) {
                log_msg("WARN: AddAttachedSurface(ZBuffer) failed hr=0x%08lX; continuing.",
                        (unsigned long)hr);
            }
        }
    } else {
        log_msg("WARN: No Z-buffer format reported; continuing without Z-buffer.");
    }

    /* Step 7: Create IDirect3DDevice7 */
    log_msg("Step 7: Calling IDirect3D7_CreateDevice(%s)...", dev_choice.name);
    hr = IDirect3D7_CreateDevice(d3d7, &dev_choice.guid, dds_rt, &d3ddev7);
    log_msg("IDirect3D7_CreateDevice(%s) -> hr=0x%08lX dev=%p",
            dev_choice.name, (unsigned long)hr, (void *)d3ddev7);

    if ((FAILED(hr) || !d3ddev7) && IsEqualGUID(&dev_choice.guid, &IID_IDirect3DTnLHalDevice)) {
        log_msg("TnLHal CreateDevice failed; retrying IID_IDirect3DHALDevice...");
        hr = IDirect3D7_CreateDevice(d3d7, &IID_IDirect3DHALDevice, dds_rt, &d3ddev7);
        log_msg("IDirect3D7_CreateDevice(HAL) -> hr=0x%08lX dev=%p",
                (unsigned long)hr, (void *)d3ddev7);
        if (SUCCEEDED(hr) && d3ddev7) {
            strcpy(dev_choice.name, "Direct3D HAL");
            dev_choice.guid = IID_IDirect3DHALDevice;
        }
    }

    if (FAILED(hr) || !d3ddev7) {
        log_msg("FAIL: IDirect3D7_CreateDevice failed hr=0x%08lX", (unsigned long)hr);
        goto cleanup;
    }

    /* Step 8: Configure Viewport, Render States & Transforms */
    {
        D3DVIEWPORT7 vp;
        D3DMATRIX mat_view, mat_proj;

        vp.dwX = 0;
        vp.dwY = 0;
        vp.dwWidth = rt_width;
        vp.dwHeight = rt_height;
        vp.dvMinZ = 0.0f;
        vp.dvMaxZ = 1.0f;
        hr = IDirect3DDevice7_SetViewport(d3ddev7, &vp);
        log_msg("SetViewport(%lux%lu) -> hr=0x%08lX",
                (unsigned long)rt_width, (unsigned long)rt_height, (unsigned long)hr);

        IDirect3DDevice7_SetRenderState(d3ddev7, D3DRENDERSTATE_ZENABLE,
                                        dds_zbuf ? D3DZB_TRUE : D3DZB_FALSE);
        IDirect3DDevice7_SetRenderState(d3ddev7, D3DRENDERSTATE_ZWRITEENABLE, TRUE);
        IDirect3DDevice7_SetRenderState(d3ddev7, D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
        IDirect3DDevice7_SetRenderState(d3ddev7, D3DRENDERSTATE_LIGHTING, FALSE);
        IDirect3DDevice7_SetRenderState(d3ddev7, D3DRENDERSTATE_SHADEMODE, D3DSHADE_GOURAUD);
        IDirect3DDevice7_SetTexture(d3ddev7, 0, NULL);
        IDirect3DDevice7_SetTextureStageState(d3ddev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice7_SetTextureStageState(d3ddev7, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);

        mat_look_at_lh(&mat_view,
                       0.0f, 0.7f, -5.8f,
                       0.0f, 0.0f,  0.0f,
                       0.0f, 1.0f,  0.0f);
        IDirect3DDevice7_SetTransform(d3ddev7, D3DTRANSFORMSTATE_VIEW, &mat_view);

        mat_perspective_fov_lh(&mat_proj,
                               60.0f * 3.14159265f / 180.0f,
                               (float)rt_width / (float)rt_height,
                               0.5f, 100.0f);
        IDirect3DDevice7_SetTransform(d3ddev7, D3DTRANSFORMSTATE_PROJECTION, &mat_proj);
    }

    build_cube_lvertices(cube_verts);
    build_pyramid_lvertices(pyr_verts);

    {
        char init_title[512];
        snprintf(init_title, sizeof(init_title),
                 "XpLinux-3D Windowed D3D7 | %s [%s] | -- FPS (ESC to exit)",
                 dev_choice.name, load_mode_str);
        SetWindowTextA(g_main_hwnd, init_title);
    }

    /* Step 9: Render loop */
    log_msg("Step 9: Entering render loop (target frames=%lu, 0=interactive)...", opts.max_frames);
    last_fps_tick = GetTickCount();

    while (running) {
        MSG msg;
        DWORD now;
        float t;
        DWORD clear_flags;
        D3DMATRIX mat_world, mat_proj;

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
        IDirect3DDevice7_SetTransform(d3ddev7, D3DTRANSFORMSTATE_PROJECTION, &mat_proj);

        clear_flags = D3DCLEAR_TARGET | (dds_zbuf ? D3DCLEAR_ZBUFFER : 0);
        hr = IDirect3DDevice7_Clear(
            d3ddev7, 0, NULL, clear_flags, MAKE_ARGB(255, 20, 26, 46), 1.0f, 0);
        if (hr == DDERR_SURFACELOST) {
            log_msg("WARN: DDERR_SURFACELOST on Clear; calling RestoreAllSurfaces...");
            IDirectDraw7_RestoreAllSurfaces(dd7);
            continue;
        } else if (FAILED(hr)) {
            log_msg("FAIL: Clear failed at frame %lu hr=0x%08lX",
                    frames_rendered, (unsigned long)hr);
            goto cleanup;
        }

        hr = IDirect3DDevice7_BeginScene(d3ddev7);
        if (FAILED(hr)) {
            log_msg("FAIL: BeginScene failed at frame %lu hr=0x%08lX",
                    frames_rendered, (unsigned long)hr);
            goto cleanup;
        }

        /* Left object: spinning 3D colored cube via D3DFVF_LVERTEX */
        mat_world_rot_trans(&mat_world, t, t * 1.3f, t * 0.7f, -1.35f, 0.0f, 0.0f);
        IDirect3DDevice7_SetTransform(d3ddev7, D3DTRANSFORMSTATE_WORLD, &mat_world);
        hr = IDirect3DDevice7_DrawPrimitive(
            d3ddev7, D3DPT_TRIANGLELIST, D3DFVF_LVERTEX, cube_verts, 36, 0);
        if (FAILED(hr)) {
            IDirect3DDevice7_EndScene(d3ddev7);
            log_msg("FAIL: DrawPrimitive(cube) failed at frame %lu hr=0x%08lX",
                    frames_rendered, (unsigned long)hr);
            goto cleanup;
        }

        /* Right object: spinning 3D colored pyramid via D3DFVF_LVERTEX */
        mat_world_rot_trans(&mat_world, 0.25f * sinf(t * 2.0f), -t * 1.4f, 0.0f,
                            1.35f, -0.05f, 0.0f);
        IDirect3DDevice7_SetTransform(d3ddev7, D3DTRANSFORMSTATE_WORLD, &mat_world);
        hr = IDirect3DDevice7_DrawPrimitive(
            d3ddev7, D3DPT_TRIANGLELIST, D3DFVF_LVERTEX, pyr_verts, 18, 0);
        if (FAILED(hr)) {
            IDirect3DDevice7_EndScene(d3ddev7);
            log_msg("FAIL: DrawPrimitive(pyramid) failed at frame %lu hr=0x%08lX",
                    frames_rendered, (unsigned long)hr);
            goto cleanup;
        }

        hr = IDirect3DDevice7_EndScene(d3ddev7);
        if (FAILED(hr)) {
            log_msg("FAIL: EndScene failed at frame %lu hr=0x%08lX",
                    frames_rendered, (unsigned long)hr);
            goto cleanup;
        }

        /* Present: Flip in complex fullscreen, or Blt backbuffer to screen window rect */
        if (using_flip_chain) {
            hr = IDirectDrawSurface7_Flip(dds_primary, NULL, DDFLIP_WAIT);
            if (hr == DDERR_SURFACELOST) {
                IDirectDraw7_RestoreAllSurfaces(dd7);
            } else if (FAILED(hr)) {
                log_msg("FAIL: Flip failed at frame %lu hr=0x%08lX",
                        frames_rendered, (unsigned long)hr);
                goto cleanup;
            }
        } else {
            RECT rc_client, rc_src, rc_dst;
            rc_src.left = 0;
            rc_src.top = 0;
            rc_src.right = (LONG)rt_width;
            rc_src.bottom = (LONG)rt_height;

            if (opts.fullscreen) {
                rc_dst = rc_src;
                hr = IDirectDrawSurface7_Blt(dds_primary, &rc_dst, dds_rt, &rc_src, DDBLT_WAIT, NULL);
            } else if (GetClientRect(g_main_hwnd, &rc_client) &&
                       rc_client.right > rc_client.left &&
                       rc_client.bottom > rc_client.top) {
                POINT pt_tl = { rc_client.left, rc_client.top };
                POINT pt_br = { rc_client.right, rc_client.bottom };
                ClientToScreen(g_main_hwnd, &pt_tl);
                ClientToScreen(g_main_hwnd, &pt_br);
                rc_dst.left = pt_tl.x;
                rc_dst.top = pt_tl.y;
                rc_dst.right = pt_br.x;
                rc_dst.bottom = pt_br.y;
                hr = IDirectDrawSurface7_Blt(dds_primary, &rc_dst, dds_rt, &rc_src, DDBLT_WAIT, NULL);
            } else {
                hr = DD_OK;
            }

            if (hr == DDERR_SURFACELOST) {
                log_msg("WARN: DDERR_SURFACELOST on Blt; calling RestoreAllSurfaces...");
                IDirectDraw7_RestoreAllSurfaces(dd7);
            } else if (FAILED(hr)) {
                log_msg("FAIL: Primary Blt failed at frame %lu hr=0x%08lX",
                        frames_rendered, (unsigned long)hr);
                goto cleanup;
            }
        }

        frames_rendered++;
        fps_frames++;

        if (now - last_fps_tick >= 500) {
            double fps = (double)fps_frames * 1000.0 / (double)(now - last_fps_tick);
            char title[512];
            snprintf(title, sizeof(title),
                     "XpLinux-3D Windowed D3D7 | %s [%s] | %.1f FPS (ESC to exit)",
                     dev_choice.name, load_mode_str, fps);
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
    log_msg("PASS: MODE=%s VTBL_DLL=\"%s\" ADAPTER=\"%s\" DEVICE=\"%s\" FRAMES_RENDERED=%lu",
            load_mode_str, vtbl_dll_path, ddi2.szDescription, dev_choice.name, frames_rendered);
    exit_code = 0;

cleanup:
    log_msg("Releasing Direct3D7 / DirectDraw7 resources...");
    if (d3ddev7) {
        IDirect3DDevice7_Release(d3ddev7);
        d3ddev7 = NULL;
        log_msg("Released IDirect3DDevice7.");
    }
    if (dds_zbuf) {
        if (dds_rt) {
            IDirectDrawSurface7_DeleteAttachedSurface(dds_rt, 0, dds_zbuf);
        }
        IDirectDrawSurface7_Release(dds_zbuf);
        dds_zbuf = NULL;
        log_msg("Released Z-buffer surface.");
    }
    if (dds_rt) {
        IDirectDrawSurface7_Release(dds_rt);
        dds_rt = NULL;
        log_msg("Released render target surface.");
    }
    if (clipper) {
        if (dds_primary) {
            IDirectDrawSurface7_SetClipper(dds_primary, NULL);
        }
        IDirectDrawClipper_Release(clipper);
        clipper = NULL;
        log_msg("Released clipper.");
    }
    if (dds_primary) {
        IDirectDrawSurface7_Release(dds_primary);
        dds_primary = NULL;
        log_msg("Released primary surface.");
    }
    if (d3d7) {
        IDirect3D7_Release(d3d7);
        d3d7 = NULL;
        log_msg("Released IDirect3D7.");
    }
    if (dd7) {
        if (opts.fullscreen) {
            IDirectDraw7_RestoreDisplayMode(dd7);
            IDirectDraw7_SetCooperativeLevel(dd7, g_main_hwnd, DDSCL_NORMAL);
        }
        IDirectDraw7_Release(dd7);
        dd7 = NULL;
        log_msg("Released IDirectDraw7.");
    }
    if (com_reg_active) {
        CoRevokeClassObject(com_reg_cookie);
        com_reg_active = 0;
    }
    if (com_reg_active7) {
        CoRevokeClassObject(com_reg_cookie7);
        com_reg_active7 = 0;
    }
    if (hook_cf) {
        IClassFactory_Release(hook_cf);
        hook_cf = NULL;
    }
    if (hook_cf7) {
        IClassFactory_Release(hook_cf7);
        hook_cf7 = NULL;
    }
    if (com_initialized) {
        CoUninitialize();
        com_initialized = 0;
        log_msg("Called CoUninitialize().");
    }
    if (g_main_hwnd) {
        HWND hw = g_main_hwnd;
        g_main_hwnd = NULL;
        if (IsWindow(hw)) {
            DestroyWindow(hw);
        }
    }
    UnregisterClassA(MAIN_CLASS, hInstance);
    if (h_ddraw_dll) {
        FreeLibrary(h_ddraw_dll);
        h_ddraw_dll = NULL;
        log_msg("Unloaded ddraw.dll.");
    }
    log_msg("d3d7_window_test exiting with code %d.", exit_code);
    if (g_log) {
        fclose(g_log);
        g_log = NULL;
    }
    return exit_code;
}
