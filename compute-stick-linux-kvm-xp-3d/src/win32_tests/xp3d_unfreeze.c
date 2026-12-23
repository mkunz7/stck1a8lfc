/*
 * xp3d_unfreeze.c
 *
 * Recovers QEMU/KMSDRM 2D display scanout if a 3D OpenGL guest process in
 * Windows XP crashes or is force-killed (TerminateProcess / Task Manager
 * "End Process" / taskkill /F), which skips DllMain(DLL_PROCESS_DETACH) in
 * qemu-3dfx's opengl32.dll (wrapgl32) and leaves mesapt holding the host window
 * with 2D SDL_Renderer paused.
 *
 * Modes:
 *   xp3d_unfreeze.exe [optional_path_to_opengl32.dll]
 *     Immediately performs a hidden 16x16 WGL context attach/purge/detach cycle
 *     so mesapt resets its shared refcnt, deletes any orphaned host GL context,
 *     and fires MGLWndRelease() -> wndproc_fxui_release().
 *
 *   xp3d_unfreeze.exe --watch <pid> <inherited_event_uint> [opengl32_dll_path]
 *     Sleeps at 0% CPU via WaitForSingleObject(hProc, INFINITE). If the watched
 *     process exits cleanly, DllMain(DLL_PROCESS_DETACH) signals the inherited
 *     event first and xp3d_unfreeze exits immediately as a no-op. If the
 *     process died without DLL_PROCESS_DETACH, xp3d_unfreeze runs the hidden
 *     WGL purge/release cycle automatically.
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

#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef int   (WINAPI *PFN_WGLCHOOSEPIXELFORMAT)(HDC, const PIXELFORMATDESCRIPTOR *);
typedef BOOL  (WINAPI *PFN_WGLSETPIXELFORMAT)(HDC, int, const PIXELFORMATDESCRIPTOR *);
typedef HGLRC (WINAPI *PFN_WGLCREATECONTEXT)(HDC);
typedef BOOL  (WINAPI *PFN_WGLMAKECURRENT)(HDC, HGLRC);
typedef BOOL  (WINAPI *PFN_WGLDELETECONTEXT)(HGLRC);

static HMODULE load_wrapper_gl(const char *hint_path)
{
    static const char * const fallbacks[] = {
        "C:\\3DFX_WRAPPERS\\OPENGL_ONLY\\opengl32.dll",
        "C:\\3DFX_WRAPPERS\\DIRECTX_TO_OPENGL\\opengl32.dll",
        "D:\\OPENGL\\opengl32.dll",
        "E:\\OPENGL\\opengl32.dll",
        NULL
    };
    char sibling_dll[MAX_PATH];
    DWORD n;
    int i;
    HMODULE h;

    if (hint_path && hint_path[0]) {
        h = LoadLibraryA(hint_path);
        if (h) return h;
    }

    n = GetModuleFileNameA(NULL, sibling_dll, sizeof(sibling_dll) - 16);
    if (n > 0 && n < sizeof(sibling_dll) - 16) {
        char *slash = strrchr(sibling_dll, '\\');
        if (slash) {
            strcpy(slash + 1, "opengl32.dll");
            /* Never load System32\opengl32.dll (Microsoft GDI generic GL) */
            if (_strnicmp(sibling_dll, "C:\\WINDOWS\\system32\\", 20) != 0) {
                h = LoadLibraryA(sibling_dll);
                if (h) return h;
            }
        }
    }

    for (i = 0; fallbacks[i] != NULL; i++) {
        h = LoadLibraryA(fallbacks[i]);
        if (h) return h;
    }
    return NULL;
}

#define LOAD_PROC(dst, expr) do { \
    FARPROC _fp = (FARPROC)(expr); \
    memcpy(&(dst), &_fp, sizeof(dst)); \
} while (0)

static int run_hidden_mesapt_release(const char *dll_hint)
{
    HMODULE hGL = load_wrapper_gl(dll_hint);
    PFN_WGLCHOOSEPIXELFORMAT pChoose = NULL;
    PFN_WGLSETPIXELFORMAT    pSet    = NULL;
    PFN_WGLCREATECONTEXT     pCreate = NULL;
    PFN_WGLMAKECURRENT       pMake   = NULL;
    PFN_WGLDELETECONTEXT     pDelete = NULL;
    HWND hwnd;

    if (!hGL) {
        return 1;
    }

    LOAD_PROC(pChoose, GetProcAddress(hGL, "wglChoosePixelFormat"));
    LOAD_PROC(pSet,    GetProcAddress(hGL, "wglSetPixelFormat"));
    LOAD_PROC(pCreate, GetProcAddress(hGL, "wglCreateContext"));
    LOAD_PROC(pMake,   GetProcAddress(hGL, "wglMakeCurrent"));
    LOAD_PROC(pDelete, GetProcAddress(hGL, "wglDeleteContext"));

    hwnd = CreateWindowExA(
        0, "STATIC", "xp3d_unfreeze", WS_POPUP,
        0, 0, 16, 16, NULL, NULL, GetModuleHandleA(NULL), NULL
    );
    if (hwnd) {
        HDC hdc = GetDC(hwnd);
        if (hdc && pChoose && pSet && pCreate && pDelete) {
            PIXELFORMATDESCRIPTOR pfd;
            int pf;
            ZeroMemory(&pfd, sizeof(pfd));
            pfd.nSize      = sizeof(pfd);
            pfd.nVersion   = 1;
            pfd.dwFlags    = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
            pfd.iPixelType = PFD_TYPE_RGBA;
            pfd.cColorBits = 32;
            pfd.cDepthBits = 24;
            pfd.iLayerType = PFD_MAIN_PLANE;
            pf = pChoose(hdc, &pfd);
            if (pf > 0 && pSet(hdc, pf, &pfd)) {
                HGLRC rc = pCreate(hdc);
                if (rc) {
                    if (pMake) {
                        pMake(hdc, rc);
                        pMake(NULL, NULL);
                    }
                    pDelete(rc);
                }
            }
        }
        if (hdc) {
            ReleaseDC(hwnd, hdc);
        }
        DestroyWindow(hwnd);
    }

    FreeLibrary(hGL);
    return 0;
}

static const char *next_token(const char *p, char *buf, size_t cap)
{
    size_t n = 0;
    int in_quotes = 0;

    while (*p == ' ' || *p == '\t') p++;
    if (!*p) {
        buf[0] = '\0';
        return p;
    }
    while (*p) {
        if (*p == '"') {
            in_quotes = !in_quotes;
            p++;
            continue;
        }
        if (!in_quotes && (*p == ' ' || *p == '\t')) {
            break;
        }
        if (n + 1 < cap) {
            buf[n++] = *p;
        }
        p++;
    }
    buf[n] = '\0';
    return p;
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmd, int nShow)
{
    char arg1[MAX_PATH];
    char arg2[64];
    char arg3[64];
    char arg4[MAX_PATH];
    const char *p = lpCmd ? lpCmd : "";

    (void)hInst;
    (void)hPrev;
    (void)nShow;

    p = next_token(p, arg1, sizeof(arg1));
    if (strcmp(arg1, "--watch") == 0) {
        DWORD pid;
        uintptr_t evt_val;
        HANDLE hProc;
        HANDLE hClean;

        p = next_token(p, arg2, sizeof(arg2));
        p = next_token(p, arg3, sizeof(arg3));
        p = next_token(p, arg4, sizeof(arg4));

        pid = (DWORD)strtoul(arg2, NULL, 10);
        evt_val = (uintptr_t)strtoul(arg3, NULL, 10);
        hClean = (HANDLE)evt_val;
        if (!pid) {
            if (hClean) CloseHandle(hClean);
            return 1;
        }

        hProc = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (!hProc) {
            /* Target already exited; check whether DLL_PROCESS_DETACH ran */
            if (hClean && WaitForSingleObject(hClean, 0) == WAIT_OBJECT_0) {
                CloseHandle(hClean);
                return 0;
            }
            if (hClean) CloseHandle(hClean);
            Sleep(100);
            return run_hidden_mesapt_release(arg4);
        }

        WaitForSingleObject(hProc, INFINITE);
        CloseHandle(hProc);

        if (hClean) {
            DWORD clean_rc = WaitForSingleObject(hClean, 0);
            CloseHandle(hClean);
            if (clean_rc == WAIT_OBJECT_0) {
                return 0;
            }
        }

        Sleep(100);
        return run_hidden_mesapt_release(arg4);
    }

    return run_hidden_mesapt_release(arg1[0] ? arg1 : NULL);
}
