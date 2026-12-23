#!/usr/bin/env python3
"""
patch_wrapgl32_xp3d.py — Apply XpLinux-3D Windows XP SP3 compatibility & recovery patches
to kjliew/qemu-3dfx's `wrappers/mesa/src/wrapgl32.c`.

Shared single source of truth used by both:
  - `scripts/build_drivers_xp.sh`   (standalone macOS / Linux XP guest driver builder)
  - `scripts/build_appliance_3d.sh` (full Alpine Linux + QEMU + SquashFS appliance builder)

Patches applied:
  1. `xp3d_cap_ue1_extensions()`:
     Pre-2003 Unreal Engine 1 (`OpenGLDrv.dll` in Nerf ArenaBlast, Unreal, UT99, Deus Ex)
     calls `debugf(NAME_Init, TEXT("GL_EXTENSIONS : %s"), appFromAnsi(...))` into a fixed
     1024-`TCHAR` stack buffer (`FOutputDevice::Logf`). Modern Mesa `crocus` exposes >3 KB
     of OpenGL 4.2 extensions, smashing UE1's stack on startup. When the direct caller is a
     pre-2003 UE1 `OpenGLDrv.dll` (and NOT `wined3d.dll`), cap `GL_EXTENSIONS` to <=512 bytes
     prioritizing every extension UE1's renderer actually checks.
  2. `g_xp3d_native_gl_owned`:
     When `WineD3D` (`ddraw.dll` -> `wined3d.dll`) is present in the same game directory as
     a native OpenGL renderer (`OpenGLDrv.dll`), UE1 loads `ddraw.dll` during viewport/input
     enumeration. Once an external native OpenGL module claims `mglCreateContext`, ignore
     `wined3d.dll`'s background adapter-probe WGL calls so it cannot clobber the active
     `mesapt` context.
  3. `xp3d_arm_orphan_watchdog()` + `DLL_PROCESS_DETACH` clean-exit event:
     In Win32, force-killing or crashing a 3D process (`TerminateProcess` / `taskkill /F` /
     Task Manager -> End Process) skips `DllMain(DLL_PROCESS_DETACH)`, leaving `mesapt`
     holding the host KMSDRM `gbm_surface` (`render_pause = 1`). Spawns `xp3d_unfreeze.exe`
     in `--watch <pid> <clean_evt> "<dll_path>"` mode (`CREATE_NO_WINDOW`, 0% CPU) on first
     context creation; normal detach signals `g_xp3d_clean_evt` (no-op exit), whereas abnormal
     process death triggers an automatic hidden `16x16` WGL purge/release cycle in ~100 ms.
"""
import sys

UE1_HELPER = r"""/* XP3D_UE1_EXT_GUARD */
static HMODULE g_xp3d_self_mod;
static volatile LONG g_xp3d_native_gl_owned;
static volatile LONG g_xp3d_watch_armed;
static HANDLE g_xp3d_clean_evt;

static void xp3d_arm_orphan_watchdog(void)
{
    char exe_path[MAX_PATH];
    char dll_path[MAX_PATH];
    char cand[MAX_PATH];
    const char *exe_base;
    static const char * const fallbacks[] = {
        "C:\\WINDOWS\\system32\\xp3d_unfreeze.exe",
        "C:\\3DFX_WRAPPERS\\OPENGL_ONLY\\xp3d_unfreeze.exe",
        "D:\\OPENGL\\xp3d_unfreeze.exe",
        NULL
    };
    const char *watch_exe = NULL;
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char cmdline[MAX_PATH * 2 + 64];
    int i;

    if (InterlockedCompareExchange(&g_xp3d_watch_armed, 1, 0) != 0) {
        return;
    }
    exe_path[0] = '\0';
    GetModuleFileNameA(NULL, exe_path, sizeof(exe_path) - 1);
    exe_base = strrchr(exe_path, '\\');
    exe_base = exe_base ? (exe_base + 1) : exe_path;
    if (_stricmp(exe_base, "xp3d_unfreeze.exe") == 0) {
        return;
    }

    dll_path[0] = '\0';
    if (g_xp3d_self_mod) {
        GetModuleFileNameA(g_xp3d_self_mod, dll_path, sizeof(dll_path) - 16);
    }
    if (dll_path[0]) {
        char *slash;
        strcpy(cand, dll_path);
        slash = strrchr(cand, '\\');
        if (slash) {
            strcpy(slash + 1, "xp3d_unfreeze.exe");
            if (GetFileAttributesA(cand) != INVALID_FILE_ATTRIBUTES) {
                watch_exe = cand;
            }
        }
    }
    for (i = 0; !watch_exe && fallbacks[i] != NULL; i++) {
        if (GetFileAttributesA(fallbacks[i]) != INVALID_FILE_ATTRIBUTES) {
            watch_exe = fallbacks[i];
        }
    }
    if (!watch_exe) {
        return;
    }

    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    g_xp3d_clean_evt = CreateEventA(&sa, TRUE, FALSE, NULL);
    if (!g_xp3d_clean_evt) {
        return;
    }

    wsprintfA(
        cmdline,
        "\"%s\" --watch %lu %lu \"%s\"",
        watch_exe,
        (unsigned long)GetCurrentProcessId(),
        (unsigned long)(uintptr_t)g_xp3d_clean_evt,
        dll_path
    );
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (CreateProcessA(watch_exe, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        CloseHandle(g_xp3d_clean_evt);
        g_xp3d_clean_evt = NULL;
    }
}

static HMODULE xp3d_module_from_addr(const void *addr)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (addr != NULL && VirtualQuery(addr, &mbi, sizeof(mbi)) == sizeof(mbi)) {
        return (HMODULE)mbi.AllocationBase;
    }
    return NULL;
}

static int xp3d_is_wined3d_addr(const void *addr)
{
    HMODULE hWineD3D = GetModuleHandleA("wined3d.dll");
    if (hWineD3D == NULL || addr == NULL) {
        return 0;
    }
    return xp3d_module_from_addr(addr) == hWineD3D;
}

static int xp3d_is_external_native_gl_addr(const void *addr)
{
    HMODULE hMod = xp3d_module_from_addr(addr);
    HMODULE hChk;
    if (hMod == NULL || hMod == g_xp3d_self_mod) {
        return 0;
    }
    hChk = GetModuleHandleA("wined3d.dll");
    if (hChk != NULL && hMod == hChk) return 0;
    hChk = GetModuleHandleA("ddraw.dll");
    if (hChk != NULL && hMod == hChk) return 0;
    hChk = GetModuleHandleA("d3d8.dll");
    if (hChk != NULL && hMod == hChk) return 0;
    hChk = GetModuleHandleA("d3d9.dll");
    if (hChk != NULL && hMod == hChk) return 0;
    hChk = GetModuleHandleA("gdi32.dll");
    if (hChk != NULL && hMod == hChk) return 0;
    return 1;
}

static int xp3d_is_legacy_ue1_caller(const void *caller_addr)
{
    HMODULE hCaller = xp3d_module_from_addr(caller_addr);
    HMODULE hWineD3D;
    HMODULE hDrv;
    const IMAGE_DOS_HEADER *dos;
    const IMAGE_NT_HEADERS *nt;

    hWineD3D = GetModuleHandleA("wined3d.dll");
    if (hWineD3D != NULL && hCaller == hWineD3D) {
        return 0;
    }
    hDrv = GetModuleHandleA("OpenGLDrv.dll");
    if (!hDrv) {
        return 0;
    }
    if (hCaller != NULL && hCaller != hDrv) {
        return 0;
    }
    if (GetModuleHandleA("Core.dll") == NULL && GetModuleHandleA("Engine.dll") == NULL) {
        return 0;
    }
    dos = (const IMAGE_DOS_HEADER *)hDrv;
    if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0 && dos->e_lfanew < 0x1000) {
        nt = (const IMAGE_NT_HEADERS *)((const uint8_t *)hDrv + dos->e_lfanew);
        if (nt->Signature == IMAGE_NT_SIGNATURE && nt->FileHeader.TimeDateStamp >= 0x3E113800U) {
            return 0;
        }
    }
    return 1;
}

static void xp3d_cap_ue1_extensions(char *ext_buf, size_t buf_cap)
{
    static const char * const prio[] = {
        "GL_ARB_multitexture",
        "GL_EXT_compiled_vertex_array",
        "GL_EXT_bgra",
        "GL_S3_s3tc",
        "GL_EXT_texture_compression_s3tc",
        "GL_ARB_texture_compression",
        "GL_EXT_paletted_texture",
        "WGL_EXT_swap_control",
        "GL_WIN_swap_hint",
        "GL_EXT_clip_volume_hint",
        "GL_EXT_point_parameters",
        "GL_SGI_cull_vertex",
        "GL_EXT_packed_pixels",
        "GL_EXT_texture_env_combine",
        "GL_EXT_texture_env_add",
        "GL_ARB_texture_env_add",
        "GL_EXT_texture_edge_clamp",
        "GL_SGIS_texture_edge_clamp",
        "GL_SGIS_generate_mipmap",
        "GL_SGIS_texture_lod",
        "GL_EXT_texture_lod_bias",
        "GL_EXT_texture_filter_anisotropic",
        "GL_EXT_secondary_color",
        "GL_EXT_fog_coord",
        "GL_EXT_draw_range_elements",
        "GL_EXT_vertex_array",
        "GL_EXT_subtexture",
        "GL_EXT_texture_object",
        NULL
    };
    const size_t max_len = (buf_cap > 512) ? 512 : (buf_cap - 1);
    char out[576];
    size_t out_len = 0;
    int i;

    if (strlen(ext_buf) <= max_len) {
        return;
    }
    out[0] = '\0';
    for (i = 0; prio[i] != NULL; i++) {
        const char *name = prio[i];
        size_t nlen = strlen(name);
        const char *hit = strstr(ext_buf, name);
        while (hit) {
            int left_ok = (hit == ext_buf || hit[-1] == ' ');
            int right_ok = (hit[nlen] == '\0' || hit[nlen] == ' ');
            if (left_ok && right_ok) {
                if (out_len + nlen + 2 <= max_len) {
                    if (out_len > 0) {
                        out[out_len++] = ' ';
                    }
                    memcpy(out + out_len, name, nlen);
                    out_len += nlen;
                    out[out_len] = '\0';
                }
                break;
            }
            hit = strstr(hit + 1, name);
        }
    }
    {
        const char *p_tok = ext_buf;
        while (*p_tok) {
            const char *end_tok;
            size_t tlen;
            while (*p_tok == ' ') {
                p_tok++;
            }
            if (!*p_tok) {
                break;
            }
            end_tok = p_tok;
            while (*end_tok && *end_tok != ' ') {
                end_tok++;
            }
            tlen = (size_t)(end_tok - p_tok);
            if (tlen > 0 && tlen < 128) {
                char tok_tmp[128];
                const char *already;
                int dup = 0;
                memcpy(tok_tmp, p_tok, tlen);
                tok_tmp[tlen] = '\0';
                already = strstr(out, tok_tmp);
                while (already) {
                    if ((already == out || already[-1] == ' ') &&
                        (already[tlen] == '\0' || already[tlen] == ' ')) {
                        dup = 1;
                        break;
                    }
                    already = strstr(already + 1, tok_tmp);
                }
                if (!dup) {
                    if (out_len + tlen + 2 > max_len) {
                        break;
                    }
                    if (out_len > 0) {
                        out[out_len++] = ' ';
                    }
                    memcpy(out + out_len, tok_tmp, tlen);
                    out_len += tlen;
                    out[out_len] = '\0';
                }
            }
            p_tok = end_tok;
        }
    }
    memcpy(ext_buf, out, out_len + 1);
}
"""


def patch_wrapgl32(path):
    with open(path, "r", encoding="utf-8") as f:
        txt = f.read()

    if "XP3D_UE1_EXT_GUARD" in txt:
        print(f"[OK] {path} already contains XP3D_UE1_EXT_GUARD")
        return

    replacements = [
        (
            "parse_options",
            "static void parse_options(struct mglOptions *opt)\n{",
            UE1_HELPER + "\nstatic void parse_options(struct mglOptions *opt)\n{",
        ),
        (
            "fltrxstr",
            "    if (sel == 0x03U)\n        fltrxstr(cstrTbl[sel], cstrsz[sel], (cfg.xstrYear)? \"+GL_\":0);",
            "    if (sel == 0x03U) {\n        fltrxstr(cstrTbl[sel], cstrsz[sel], (cfg.xstrYear)? \"+GL_\":0);\n"
            "        if (xp3d_is_legacy_ue1_caller(__builtin_return_address(0))) {\n"
            "            xp3d_cap_ue1_extensions(extnstr, sizeof(extnstr));\n        }\n    }",
        ),
        (
            "wglSwapIntervalEXT",
            "static uint32_t PT_CALL wglSwapIntervalEXT (uint32_t arg0)\n{\n    uint32_t ret;",
            "static __attribute__((noinline)) uint32_t PT_CALL wglSwapIntervalEXT (uint32_t arg0)\n{\n"
            "    uint32_t ret;\n"
            "    if (g_xp3d_native_gl_owned && xp3d_is_wined3d_addr(__builtin_return_address(0)))\n"
            "        return 1;",
        ),
        (
            "wglCreateContextAttribsARB",
            "static HGLRC WINAPI COMPACT\nwglCreateContextAttribsARB(HDC hDC,\n"
            "                           HGLRC hShareContext,\n"
            "                           const int *attribList)\n{\n  uint32_t i, ret;",
            "static HGLRC WINAPI COMPACT\nwglCreateContextAttribsARB(HDC hDC,\n"
            "                           HGLRC hShareContext,\n"
            "                           const int *attribList)\n{\n  uint32_t i, ret;\n"
            "  if (g_xp3d_native_gl_owned && xp3d_is_wined3d_addr(__builtin_return_address(0)))\n"
            "      return 0;",
        ),
        (
            "mglCreateContext",
            "uint32_t PT_CALL COMPACT\nmglCreateContext (uint32_t arg0)\n{\n"
            "    uint32_t i, currRC = 0;\n"
            "    uint32_t *cntxDC = &mfifo[(MGLSHM_SIZE - PAGE_SIZE) >> 2];\n"
            "    if (currPixFmt == 0)\n        return 0;",
            "uint32_t PT_CALL COMPACT\nmglCreateContext (uint32_t arg0)\n{\n"
            "    const void *caller_addr = __builtin_return_address(0);\n"
            "    uint32_t i, currRC = 0;\n"
            "    uint32_t *cntxDC = &mfifo[(MGLSHM_SIZE - PAGE_SIZE) >> 2];\n"
            "    if (xp3d_is_external_native_gl_addr(caller_addr)) {\n"
            "        if (!g_xp3d_native_gl_owned) {\n"
            "            InterlockedExchange(&g_xp3d_native_gl_owned, 1);\n"
            "            if (currGLRC != 0) {\n"
            "                ptm[0xFF4 >> 2] = MESAGL_MAGIC;\n"
            "                currGLRC = 0;\n"
            "                level = 0;\n"
            "            }\n"
            "        }\n"
            "    } else if (g_xp3d_native_gl_owned && xp3d_is_wined3d_addr(caller_addr)) {\n"
            "        return 0;\n"
            "    }\n"
            "    if (currPixFmt == 0)\n        return 0;\n"
            "    xp3d_arm_orphan_watchdog();",
        ),
        (
            "mglMakeCurrent",
            "uint32_t PT_CALL COMPACT\nmglMakeCurrent (uint32_t arg0, uint32_t arg1)\n{\n"
            "    static const char icdBuild[] __attribute__((aligned(16),used)) =\n"
            "        __TIME__\" \"__DATE__\" build \";\n"
            "    uint32_t *ptVer = &mfifo[(MGLSHM_SIZE - PAGE_SIZE) >> 2];",
            "uint32_t PT_CALL COMPACT\nmglMakeCurrent (uint32_t arg0, uint32_t arg1)\n{\n"
            "    const void *caller_addr = __builtin_return_address(0);\n"
            "    static const char icdBuild[] __attribute__((aligned(16),used)) =\n"
            "        __TIME__\" \"__DATE__\" build \";\n"
            "    uint32_t *ptVer = &mfifo[(MGLSHM_SIZE - PAGE_SIZE) >> 2];\n"
            "    if (g_xp3d_native_gl_owned && xp3d_is_wined3d_addr(caller_addr))\n"
            "        return (arg1 == 0) ? TRUE : FALSE;",
        ),
        (
            "mglDeleteContext",
            "uint32_t PT_CALL COMPACT\nmglDeleteContext (uint32_t arg0)\n{\n"
            "    if (level && ((arg0 + level) == MESAGL_MAGIC)) { }",
            "uint32_t PT_CALL COMPACT\nmglDeleteContext (uint32_t arg0)\n{\n"
            "    if (g_xp3d_native_gl_owned && xp3d_is_wined3d_addr(__builtin_return_address(0)))\n"
            "        return TRUE;\n"
            "    if (level && ((arg0 + level) == MESAGL_MAGIC)) { }",
        ),
        (
            "wglSetPixelFormat",
            "    HookDeviceGammaRamp(ret);\n    HookTimeGetTime(ret);\n    if (!hdc && !format)\n        return 0;",
            "    if (g_xp3d_native_gl_owned && xp3d_is_wined3d_addr((const void *)ret))\n        return 1;\n"
            "    HookDeviceGammaRamp(ret);\n    HookTimeGetTime(ret);\n    if (!hdc && !format)\n        return 0;",
        ),
        (
            "DllMain attach",
            "        case DLL_PROCESS_ATTACH:\n            if (drv.Init()) {",
            "        case DLL_PROCESS_ATTACH:\n            g_xp3d_self_mod = hModule;\n            if (drv.Init()) {",
        ),
        (
            "DllMain detach",
            "        case DLL_PROCESS_DETACH:\n            if (--(*refcnt))\n                break;",
            "        case DLL_PROCESS_DETACH:\n            if (--(*refcnt))\n                break;\n"
            "            if (g_xp3d_clean_evt) {\n                SetEvent(g_xp3d_clean_evt);\n            }",
        ),
    ]

    for label, old, new in replacements:
        if old not in txt:
            sys.exit(f"ERROR: Anchor '{label}' not found in {path}")
        txt = txt.replace(old, new, 1)

    with open(path, "w", encoding="utf-8") as f:
        f.write(txt)
    print(f"[OK] Patched {path} with XP3D UE1, WineD3D coexistence, and xp3d_unfreeze watchdog guards")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("Usage: patch_wrapgl32_xp3d.py <path/to/wrapgl32.c>")
    patch_wrapgl32(sys.argv[1])
