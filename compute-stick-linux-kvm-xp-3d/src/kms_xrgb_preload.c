/*
 * kms_xrgb_preload.c (/usr/lib/libxp3d_kms_fix.so)
 *
 * LD_PRELOAD DRM + SDL2 shim for SDL2 KMSDRM mode on XpLinux-3D:
 *
 * 1. Gen7 Valleyview (Bay Trail STCK1A8LFC i915) & virtio-gpu XRGB8888 scanout fix:
 *    Rewrites primary-plane (>256x256) DRM_IOCTL_MODE_ADDFB2 requests from
 *    ARGB8888 ('AR24') to XRGB8888 ('XR24') while preserving 8-bit destination
 *    alpha in Mesa EGL/OpenGL, <=256x256 ARGB hardware cursors, and X-tiling.
 *
 * 2. Live 16px top status HUD bar on the 2D Windows XP desktop:
 *    - Renders /run/appliance_status.txt using the 8x16 VGA font on 2D desktop
 *      frames (SDL_RenderPresent -> SDL_Renderer) when no external 3D OpenGL /
 *      3Dfx Glide context is active.
 *    - Leaves accelerated 3D game swaps (SDL_GL_SwapWindow on qemu-3dfx's
 *      mesapt Thread(Engine) / glidept OpenGLide) 100% untouched — zero OpenGL
 *      state queries/mutations, zero FBO/blit overlays, zero synthetic
 *      SDL_WINDOWEVENT_EXPOSED main-thread redraw races on the shared KMSDRM
 *      EGLSurface/gbm_surface, and zero mid-game KMS modesets — preventing GPU
 *      hangs and crashes on Bay Trail Gen7 (Mesa crocus).
 *    - Intercepts bare F12 (HUD toggle) and bare F10 (tty2 root shell) in
 *      SDL_PollEvent without leaking stray F10/F12 keypresses into Windows XP,
 *      while preserving Ctrl+Alt+F12 (tty4 menu) and Ctrl+Alt+M (mouse toggle).
 *
 * 3. Boot-time & Live KMSDRM Display Resolution Switching (/run/xp_target_res):
 *    - Keeps QEMU's native SDL_WINDOW_FULLSCREEN_DESKTOP untouched when
 *      VIDEO_MODE=auto (default), switching to exclusive SDL_WINDOW_FULLSCREEN
 *      + SDL_SetWindowDisplayMode only when an explicit WxH mode is configured
 *      or selected live via xp_hud.sh [R].
 *    - Applies live /run/xp_target_res changes strictly on QEMU's main UI
 *      thread while in 2D mode (deferring cleanly if a 3D game is active).
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>

#ifndef XP3D_ENABLE_SDL_HUD
#define XP3D_ENABLE_SDL_HUD 1
#endif

#if XP3D_ENABLE_SDL_HUD
#include <sys/file.h>
#include <linux/vt.h>

#include <SDL2/SDL.h>

#include "vga_font8x16.h"
#endif

/* ============================================================================
 * 0. Thread Stack Floor (8 MiB for musl vCPU/Mesa threads) & Crash Backtracer
 * ============================================================================ */
#define XP_ALTSTACK_SZ       (64U * 1024U)
#define XP_DEFAULT_STACK_MB  8UL
#define XP_CRASH_LOG_USB     "/mnt/usb/xplinux3d_crash_bt.log"
#define XP_CRASH_LOG_RUN     "/run/xplinux3d_crash_bt.log"

static pthread_key_t g_altstack_key;
static pthread_once_t g_altstack_key_once = PTHREAD_ONCE_INIT;
static volatile sig_atomic_t g_in_crash_handler = 0;

static void free_thread_altstack(void *ptr) {
    if (!ptr) return;
    stack_t ss;
    memset(&ss, 0, sizeof(ss));
    ss.ss_flags = SS_DISABLE;
    (void)sigaltstack(&ss, NULL);
    (void)munmap(ptr, XP_ALTSTACK_SZ);
}

static void init_altstack_key(void) {
    (void)pthread_key_create(&g_altstack_key, free_thread_altstack);
}

static void xp_install_thread_altstack(void) {
    (void)pthread_once(&g_altstack_key_once, init_altstack_key);
    if (pthread_getspecific(g_altstack_key) != NULL) {
        return;
    }
    void *mem = mmap(NULL, XP_ALTSTACK_SZ, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return;

    stack_t ss;
    memset(&ss, 0, sizeof(ss));
    ss.ss_sp = mem;
    ss.ss_size = XP_ALTSTACK_SZ;
    ss.ss_flags = 0;
    if (sigaltstack(&ss, NULL) == 0) {
        (void)pthread_setspecific(g_altstack_key, mem);
    } else {
        (void)munmap(mem, XP_ALTSTACK_SZ);
    }
}

static void bt_write_all(int fd, const char *buf, size_t len) {
    while (len > 0) {
        ssize_t w = write(fd, buf, len);
        if (w <= 0) break;
        buf += (size_t)w;
        len -= (size_t)w;
    }
}

static void bt_puts(int fd, const char *s) {
    if (!s) return;
    size_t n = 0;
    while (s[n]) n++;
    bt_write_all(fd, s, n);
}

static void bt_put_hex64(int fd, uint64_t val, int min_digits) {
    static const char hex[] = "0123456789abcdef";
    char buf[18];
    buf[0] = '0';
    buf[1] = 'x';
    int digits = 16;
    if (min_digits > 0 && min_digits < 16) {
        uint64_t tmp = val;
        int actual = 0;
        do { actual++; tmp >>= 4; } while (tmp != 0);
        digits = (actual > min_digits) ? actual : min_digits;
    }
    for (int i = digits - 1; i >= 0; i--) {
        buf[2 + i] = hex[val & 0xFU];
        val >>= 4;
    }
    bt_write_all(fd, buf, (size_t)(2 + digits));
}

static void bt_put_dec(int fd, uint64_t val) {
    char buf[24];
    int pos = (int)sizeof(buf);
    do {
        buf[--pos] = (char)('0' + (val % 10ULL));
        val /= 10ULL;
    } while (val != 0ULL && pos > 0);
    bt_write_all(fd, &buf[pos], sizeof(buf) - (size_t)pos);
}

static int bt_safe_read_u64(int pfd_r, int pfd_w, uintptr_t addr, uint64_t *out) {
    if (pfd_r < 0 || pfd_w < 0 || addr < 4096U) return -1;
    ssize_t w = write(pfd_w, (const void *)addr, sizeof(uint64_t));
    if (w != (ssize_t)sizeof(uint64_t)) return -1;
    ssize_t r = read(pfd_r, out, sizeof(uint64_t));
    return (r == (ssize_t)sizeof(uint64_t)) ? 0 : -1;
}

static const char *bt_sig_name(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV";
        case SIGBUS:  return "SIGBUS";
        case SIGABRT: return "SIGABRT";
        case SIGILL:  return "SIGILL";
        case SIGFPE:  return "SIGFPE";
        default:      return "SIG?";
    }
}

static int bt_parse_hex_range(const char *line, uint64_t *lo, uint64_t *hi) {
    uint64_t a = 0, b = 0;
    int i = 0;
    while (line[i]) {
        char c = line[i];
        uint64_t v;
        if (c >= '0' && c <= '9') v = (uint64_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v = (uint64_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v = (uint64_t)(c - 'A' + 10);
        else break;
        a = (a << 4) | v;
        i++;
    }
    if (i == 0 || line[i] != '-') return -1;
    i++;
    int j = i;
    while (line[j]) {
        char c = line[j];
        uint64_t v;
        if (c >= '0' && c <= '9') v = (uint64_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v = (uint64_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v = (uint64_t)(c - 'A' + 10);
        else break;
        b = (b << 4) | v;
        j++;
    }
    if (j == i) return -1;
    *lo = a;
    *hi = b;
    return 0;
}

static int bt_addr_near(uint64_t addr, uint64_t lo, uint64_t hi) {
    if (addr == 0) return 0;
    uint64_t pad = 65536ULL;
    uint64_t plo = (lo > pad) ? (lo - pad) : 0ULL;
    uint64_t phi = hi + pad;
    return (addr >= plo && addr <= phi) ? 1 : 0;
}

static void xp_crash_sigaction(int sig, siginfo_t *info, void *uap) {
    if (__sync_lock_test_and_set(&g_in_crash_handler, 1) != 0) {
        _exit(128 + sig);
    }

    int fd = open(XP_CRASH_LOG_USB, O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) {
        fd = open(XP_CRASH_LOG_RUN, O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0644);
    }
    if (fd >= 0) {
        long pid = syscall(SYS_getpid);
        long tid = syscall(SYS_gettid);
        struct timespec ts;
        ts.tv_sec = 0;
        ts.tv_nsec = 0;
        (void)clock_gettime(CLOCK_REALTIME, &ts);

        char comm[64];
        memset(comm, 0, sizeof(comm));
        int cfd = open("/proc/self/comm", O_RDONLY | O_CLOEXEC);
        if (cfd >= 0) {
            ssize_t cn = read(cfd, comm, sizeof(comm) - 1);
            close(cfd);
            if (cn > 0) {
                for (ssize_t k = 0; k < cn; k++) {
                    if (comm[k] == '\n') { comm[k] = '\0'; break; }
                }
            }
        }

        bt_puts(fd, "\n============================================================================\n");
        bt_puts(fd, "[XpLinux-3D CRASH BACKTRACE] epoch=");
        bt_put_dec(fd, (uint64_t)ts.tv_sec);
        bt_puts(fd, " sig=");
        bt_puts(fd, bt_sig_name(sig));
        bt_puts(fd, "(");
        bt_put_dec(fd, (uint64_t)sig);
        bt_puts(fd, ") si_code=");
        bt_put_dec(fd, info ? (uint64_t)(unsigned int)info->si_code : 0ULL);
        bt_puts(fd, " si_addr=");
        uint64_t fault_addr = info ? (uint64_t)(uintptr_t)info->si_addr : 0ULL;
        bt_put_hex64(fd, fault_addr, 16);
        bt_puts(fd, "\npid=");
        bt_put_dec(fd, (uint64_t)pid);
        bt_puts(fd, " tid=");
        bt_put_dec(fd, (uint64_t)tid);
        bt_puts(fd, " comm=");
        bt_puts(fd, comm[0] ? comm : "?");
        bt_puts(fd, "\n");

        uint64_t rip = 0, rsp = 0, rbp = 0;
#if defined(__x86_64__)
        if (uap) {
            const ucontext_t *uc = (const ucontext_t *)uap;
            rip = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
            rsp = (uint64_t)uc->uc_mcontext.gregs[REG_RSP];
            rbp = (uint64_t)uc->uc_mcontext.gregs[REG_RBP];
            bt_puts(fd, "RIP="); bt_put_hex64(fd, rip, 16);
            bt_puts(fd, " RSP="); bt_put_hex64(fd, rsp, 16);
            bt_puts(fd, " RBP="); bt_put_hex64(fd, rbp, 16);
            bt_puts(fd, "\nRAX="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_RAX], 16);
            bt_puts(fd, " RBX="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_RBX], 16);
            bt_puts(fd, " RCX="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_RCX], 16);
            bt_puts(fd, " RDX="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_RDX], 16);
            bt_puts(fd, "\nRSI="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_RSI], 16);
            bt_puts(fd, " RDI="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_RDI], 16);
            bt_puts(fd, " R8 ="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_R8],  16);
            bt_puts(fd, " R9 ="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_R9],  16);
            bt_puts(fd, "\nR10="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_R10], 16);
            bt_puts(fd, " R11="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_R11], 16);
            bt_puts(fd, " R12="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_R12], 16);
            bt_puts(fd, " R13="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_R13], 16);
            bt_puts(fd, "\nR14="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_R14], 16);
            bt_puts(fd, " R15="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_R15], 16);
            bt_puts(fd, " ERR="); bt_put_hex64(fd, (uint64_t)uc->uc_mcontext.gregs[REG_ERR], 4);
            bt_puts(fd, " TRAP="); bt_put_dec(fd, (uint64_t)uc->uc_mcontext.gregs[REG_TRAPNO]);
            bt_puts(fd, "\n");
        }
#endif

        /* Dump relevant /proc/self/maps lines (exec segments + mappings near RIP/RSP/RBP/si_addr) */
        bt_puts(fd, "--- /proc/self/maps (executable & fault-adjacent) ---\n");
        int mfd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
        if (mfd >= 0) {
            char mbuf[4096];
            char line[512];
            size_t lpos = 0;
            ssize_t mr;
            while ((mr = read(mfd, mbuf, sizeof(mbuf))) > 0) {
                for (ssize_t i = 0; i < mr; i++) {
                    char c = mbuf[i];
                    if (lpos + 1 < sizeof(line)) {
                        line[lpos++] = c;
                    }
                    if (c == '\n') {
                        line[lpos] = '\0';
                        uint64_t lo = 0, hi = 0;
                        int keep = 0;
                        for (size_t q = 0; q + 3 < lpos; q++) {
                            if (line[q] == 'r' && line[q + 2] == 'x' && line[q + 3] == 'p') {
                                keep = 1;
                                break;
                            }
                        }
                        if (!keep && bt_parse_hex_range(line, &lo, &hi) == 0) {
                            if (bt_addr_near(rip, lo, hi) || bt_addr_near(rsp, lo, hi) ||
                                bt_addr_near(rbp, lo, hi) || bt_addr_near(fault_addr, lo, hi)) {
                                keep = 1;
                            }
                        }
                        if (keep) {
                            bt_write_all(fd, line, lpos);
                        }
                        lpos = 0;
                    }
                }
            }
            close(mfd);
        }

        int pfd[2] = {-1, -1};
        (void)pipe2(pfd, O_CLOEXEC | O_NONBLOCK);
        uint64_t stack_words[128];
        int stack_valid[128];
        memset(stack_valid, 0, sizeof(stack_valid));
        if (rsp >= 4096ULL) {
            uintptr_t base = (uintptr_t)(rsp & ~7ULL);
            bt_puts(fd, "--- Raw stack words [RSP..RSP+1024] ---\n");
            for (int i = 0; i < 128; i++) {
                uint64_t w = 0;
                if (bt_safe_read_u64(pfd[0], pfd[1], base + (uintptr_t)(i * 8), &w) == 0) {
                    stack_words[i] = w;
                    stack_valid[i] = 1;
                    if ((i % 4) == 0) {
                        bt_puts(fd, "  +");
                        bt_put_hex64(fd, (uint64_t)(i * 8), 3);
                        bt_puts(fd, ":");
                    }
                    bt_puts(fd, " ");
                    bt_put_hex64(fd, w, 16);
                    if ((i % 4) == 3) bt_puts(fd, "\n");
                }
            }
            bt_puts(fd, "\n");
        }
        if (pfd[0] >= 0) close(pfd[0]);
        if (pfd[1] >= 0) close(pfd[1]);
        (void)fsync(fd);

        /* Phase 2: best-effort dladdr symbolization after raw dump is safely synced */
        bt_puts(fd, "--- Symbolized RIP & stack code pointers (dladdr) ---\n");
        Dl_info dli;
        if (rip != 0 && dladdr((const void *)(uintptr_t)rip, &dli) != 0 && dli.dli_fname) {
            bt_puts(fd, "  RIP ");
            bt_put_hex64(fd, rip, 16);
            bt_puts(fd, " -> ");
            bt_puts(fd, dli.dli_fname);
            bt_puts(fd, "+");
            bt_put_hex64(fd, rip - (uint64_t)(uintptr_t)dli.dli_fbase, 6);
            if (dli.dli_sname) {
                bt_puts(fd, " (");
                bt_puts(fd, dli.dli_sname);
                bt_puts(fd, "+");
                bt_put_hex64(fd, rip - (uint64_t)(uintptr_t)dli.dli_saddr, 4);
                bt_puts(fd, ")");
            }
            bt_puts(fd, "\n");
        }
        for (int i = 0; i < 128; i++) {
            if (!stack_valid[i]) continue;
            uint64_t w = stack_words[i];
            if (w < 0x10000ULL) continue;
            memset(&dli, 0, sizeof(dli));
            if (dladdr((const void *)(uintptr_t)w, &dli) != 0 && dli.dli_fname &&
                w >= (uint64_t)(uintptr_t)dli.dli_fbase) {
                bt_puts(fd, "  [RSP+");
                bt_put_hex64(fd, (uint64_t)(i * 8), 3);
                bt_puts(fd, "] ");
                bt_put_hex64(fd, w, 16);
                bt_puts(fd, " -> ");
                bt_puts(fd, dli.dli_fname);
                bt_puts(fd, "+");
                bt_put_hex64(fd, w - (uint64_t)(uintptr_t)dli.dli_fbase, 6);
                if (dli.dli_sname) {
                    bt_puts(fd, " (");
                    bt_puts(fd, dli.dli_sname);
                    bt_puts(fd, "+");
                    bt_put_hex64(fd, w - (uint64_t)(uintptr_t)dli.dli_saddr, 4);
                    bt_puts(fd, ")");
                }
                bt_puts(fd, "\n");
            }
        }
        bt_puts(fd, "============================================================================\n");
        (void)fsync(fd);
        close(fd);
    }

    struct sigaction sa_dfl;
    memset(&sa_dfl, 0, sizeof(sa_dfl));
    sa_dfl.sa_handler = SIG_DFL;
    sigemptyset(&sa_dfl.sa_mask);
    (void)sigaction(sig, &sa_dfl, NULL);
    (void)syscall(SYS_tgkill, syscall(SYS_getpid), syscall(SYS_gettid), sig);
    _exit(128 + sig);
}

static void xp_install_crash_handlers(void) {
    xp_install_thread_altstack();
    const char *dis = getenv("XP3D_CRASH_BT");
    if (dis && strcmp(dis, "0") == 0) {
        return;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = xp_crash_sigaction;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    static const int sigs[] = {SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE};
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) {
        (void)sigaction(sigs[i], &sa, NULL);
    }
}

/* ============================================================================
 * 0a. Recursion-free real dlsym() resolver + SDL2 2.32.10 / Mesa 26.3 KMSDRM
 *     KMSDRM_DestroySurfaces() Use-After-Free Guard
 *
 * In SDL2 2.32.10's KMSDRM_DestroySurfaces(), SDL_EGL_DestroySurface() frees
 * Mesa 26.3's dri2_egl_surface before calling gbm_surface_release_buffer(gs, bo),
 * causing dri2_drm_release_buffer() to dereference freed memory (+0x2b8) and
 * crash with SIGSEGV on any 3D->2D window teardown, live KMS mode switch, or
 * VM exit. SDL2 resolves EGL/GBM entry points dynamically via dlsym(); hooking
 * dlsym() lets us track destroyed EGLSurfaces per gbm_surface and safely skip
 * the post-destroy gbm_surface_release_buffer() before gbm_surface_destroy().
 * ============================================================================ */
typedef void *(*xp_dlsym_fn_t)(void *, const char *);
static xp_dlsym_fn_t g_real_dlsym = NULL;

static int xp_find_dlsym_phdr_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    xp_dlsym_fn_t *out = (xp_dlsym_fn_t *)data;
    if (info->dlpi_name && strstr(info->dlpi_name, "libxp3d_kms_fix") != NULL) {
        return 0;
    }

    const Elf64_Dyn *dyn = NULL;
    for (int i = 0; i < (int)info->dlpi_phnum; i++) {
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) {
            dyn = (const Elf64_Dyn *)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
            break;
        }
    }
    if (!dyn) return 0;

    const Elf64_Sym *symtab = NULL;
    const char *strtab = NULL;
    const uint32_t *sysv_hash = NULL;
    size_t strsz = 0;

    for (const Elf64_Dyn *d = dyn; d->d_tag != DT_NULL; d++) {
        uintptr_t p = (uintptr_t)d->d_un.d_ptr;
        uintptr_t addr = (info->dlpi_addr && p < info->dlpi_addr) ? (info->dlpi_addr + p) : p;
        if (d->d_tag == DT_SYMTAB) symtab = (const Elf64_Sym *)addr;
        else if (d->d_tag == DT_STRTAB) strtab = (const char *)addr;
        else if (d->d_tag == DT_HASH) sysv_hash = (const uint32_t *)addr;
        else if (d->d_tag == DT_STRSZ) strsz = (size_t)d->d_un.d_val;
    }
    if (!symtab || !strtab) return 0;

    size_t nsyms = 0;
    if (sysv_hash) {
        nsyms = (size_t)sysv_hash[1];
    } else if ((uintptr_t)strtab > (uintptr_t)symtab) {
        nsyms = ((uintptr_t)strtab - (uintptr_t)symtab) / sizeof(Elf64_Sym);
    }
    if (nsyms == 0 || nsyms > 32768U) nsyms = 4096U;

    for (size_t i = 0; i < nsyms; i++) {
        const Elf64_Sym *s = &symtab[i];
        if (s->st_shndx == SHN_UNDEF || s->st_value == 0) continue;
        unsigned char st_type = ELF64_ST_TYPE(s->st_info);
        if (st_type != STT_FUNC && st_type != STT_GNU_IFUNC) continue;
        if (strsz > 0 && s->st_name >= strsz) continue;
        if (strcmp(strtab + s->st_name, "dlsym") == 0) {
            void *cand = (void *)(info->dlpi_addr + s->st_value);
            if (cand != (void *)&dlsym) {
                *out = (xp_dlsym_fn_t)cand;
                return 1;
            }
        }
    }
    return 0;
}

static xp_dlsym_fn_t xp_get_real_dlsym(void) {
    xp_dlsym_fn_t fn = __atomic_load_n(&g_real_dlsym, __ATOMIC_ACQUIRE);
    if (fn) return fn;
    dl_iterate_phdr(xp_find_dlsym_phdr_cb, &fn);
    if (fn) {
        __atomic_store_n(&g_real_dlsym, fn, __ATOMIC_RELEASE);
    }
    return fn;
}

static void *xp_real_dlsym(void *handle, const char *symbol) {
    xp_dlsym_fn_t fn = xp_get_real_dlsym();
    return fn ? fn(handle, symbol) : NULL;
}

#define XP_MAX_GBM_SURFS 16
struct xp_gbm_egl_slot {
    void *dpy;
    void *gs;
    void *egl_surf;
    int   egl_destroyed;
};

static pthread_mutex_t g_gbm_egl_mtx = PTHREAD_MUTEX_INITIALIZER;
static struct xp_gbm_egl_slot g_gbm_egl_slots[XP_MAX_GBM_SURFS];

static pthread_once_t  g_gl_mtx_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_sdl_gl_mtx;

static void xp_init_gl_mtx(void) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_sdl_gl_mtx, &attr);
    pthread_mutexattr_destroy(&attr);
}

static inline void xp_gl_lock(void) {
    pthread_once(&g_gl_mtx_once, xp_init_gl_mtx);
    pthread_mutex_lock(&g_sdl_gl_mtx);
}

static inline void xp_gl_unlock(void) {
    pthread_mutex_unlock(&g_sdl_gl_mtx);
}

typedef void *(*pfn_eglCreateWindowSurface_t)(void *, void *, void *, const int *);
typedef unsigned int (*pfn_eglDestroySurface_t)(void *, void *);
typedef unsigned int (*pfn_eglMakeCurrent_t)(void *, void *, void *, void *);
typedef void (*pfn_gbm_surface_release_buffer_t)(void *, void *);
typedef void (*pfn_gbm_surface_destroy_t)(void *);

static pfn_eglCreateWindowSurface_t     g_real_eglCreateWindowSurface = NULL;
static pfn_eglDestroySurface_t          g_real_eglDestroySurface = NULL;
static pfn_eglMakeCurrent_t             g_real_eglMakeCurrent = NULL;
static pfn_gbm_surface_release_buffer_t g_real_gbm_surface_release_buffer = NULL;
static pfn_gbm_surface_destroy_t        g_real_gbm_surface_destroy = NULL;

static void *xp_wrap_eglCreateWindowSurface(void *dpy, void *config, void *win, const int *attrib_list) {
    pfn_eglCreateWindowSurface_t fn = g_real_eglCreateWindowSurface;
    if (!fn) fn = (pfn_eglCreateWindowSurface_t)xp_real_dlsym(RTLD_NEXT, "eglCreateWindowSurface");
    if (!fn) return NULL;

    xp_gl_lock();
    void *surf = fn(dpy, config, win, attrib_list);
    if (surf && win) {
        pthread_mutex_lock(&g_gbm_egl_mtx);
        int idx = -1;
        for (int i = 0; i < XP_MAX_GBM_SURFS; i++) {
            if (g_gbm_egl_slots[i].gs == win || g_gbm_egl_slots[i].egl_surf == surf) {
                idx = i;
                break;
            }
            if (idx < 0 && g_gbm_egl_slots[i].gs == NULL) {
                idx = i;
            }
        }
        if (idx < 0) idx = 0;
        g_gbm_egl_slots[idx].dpy = dpy;
        g_gbm_egl_slots[idx].gs = win;
        g_gbm_egl_slots[idx].egl_surf = surf;
        g_gbm_egl_slots[idx].egl_destroyed = 0;
        pthread_mutex_unlock(&g_gbm_egl_mtx);
    }
    xp_gl_unlock();
    return surf;
}

static unsigned int xp_wrap_eglDestroySurface(void *dpy, void *surf) {
    pfn_eglDestroySurface_t fn = g_real_eglDestroySurface;
    if (!fn) fn = (pfn_eglDestroySurface_t)xp_real_dlsym(RTLD_NEXT, "eglDestroySurface");
    if (!fn) return 0;

    xp_gl_lock();
    if (surf) {
        pthread_mutex_lock(&g_gbm_egl_mtx);
        for (int i = 0; i < XP_MAX_GBM_SURFS; i++) {
            if (g_gbm_egl_slots[i].egl_surf == surf) {
                g_gbm_egl_slots[i].egl_destroyed = 1;
            }
        }
        pthread_mutex_unlock(&g_gbm_egl_mtx);
    }
    unsigned int rc = fn(dpy, surf);
    xp_gl_unlock();
    return rc;
}

static unsigned int xp_wrap_eglMakeCurrent(void *dpy, void *draw, void *read, void *ctx) {
    pfn_eglMakeCurrent_t fn = g_real_eglMakeCurrent;
    if (!fn) fn = (pfn_eglMakeCurrent_t)xp_real_dlsym(RTLD_NEXT, "eglMakeCurrent");
    if (!fn) return 0;

    if (ctx == NULL && (draw != NULL || read != NULL)) {
        draw = NULL;
        read = NULL;
    }
    xp_gl_lock();
    unsigned int rc = fn(dpy, draw, read, ctx);
    xp_gl_unlock();
    return rc;
}

static void xp_wrap_gbm_surface_release_buffer(void *gs, void *bo) {
    if (gs) {
        int skip = 0;
        pthread_mutex_lock(&g_gbm_egl_mtx);
        for (int i = 0; i < XP_MAX_GBM_SURFS; i++) {
            if (g_gbm_egl_slots[i].gs == gs && g_gbm_egl_slots[i].egl_destroyed) {
                skip = 1;
                break;
            }
        }
        pthread_mutex_unlock(&g_gbm_egl_mtx);
        if (skip) {
            return;
        }
    }
    pfn_gbm_surface_release_buffer_t fn = g_real_gbm_surface_release_buffer;
    if (!fn) fn = (pfn_gbm_surface_release_buffer_t)xp_real_dlsym(RTLD_NEXT, "gbm_surface_release_buffer");
    if (fn) fn(gs, bo);
}

static void xp_wrap_gbm_surface_destroy(void *gs) {
    xp_gl_lock();
    if (gs) {
        void *orphan_dpy = NULL;
        void *orphan_surf = NULL;
        pthread_mutex_lock(&g_gbm_egl_mtx);
        for (int i = 0; i < XP_MAX_GBM_SURFS; i++) {
            if (g_gbm_egl_slots[i].gs == gs) {
                if (!g_gbm_egl_slots[i].egl_destroyed && g_gbm_egl_slots[i].egl_surf) {
                    orphan_dpy = g_gbm_egl_slots[i].dpy;
                    orphan_surf = g_gbm_egl_slots[i].egl_surf;
                }
                memset(&g_gbm_egl_slots[i], 0, sizeof(g_gbm_egl_slots[i]));
            }
        }
        pthread_mutex_unlock(&g_gbm_egl_mtx);
        /* Guard against SDL2 KMSDRM_CreateSurfaces error path destroying
         * windata->gs without first destroying windata->egl_surface. */
        if (orphan_dpy && orphan_surf) {
            pfn_eglMakeCurrent_t mc = g_real_eglMakeCurrent;
            if (!mc) mc = (pfn_eglMakeCurrent_t)xp_real_dlsym(RTLD_NEXT, "eglMakeCurrent");
            if (mc) (void)mc(orphan_dpy, NULL, NULL, NULL);
            pfn_eglDestroySurface_t ds = g_real_eglDestroySurface;
            if (!ds) ds = (pfn_eglDestroySurface_t)xp_real_dlsym(RTLD_NEXT, "eglDestroySurface");
            if (ds) (void)ds(orphan_dpy, orphan_surf);
        }
    }
    pfn_gbm_surface_destroy_t fn = g_real_gbm_surface_destroy;
    if (!fn) fn = (pfn_gbm_surface_destroy_t)xp_real_dlsym(RTLD_NEXT, "gbm_surface_destroy");
    if (fn) fn(gs);
    xp_gl_unlock();
}

void *dlsym(void *handle, const char *symbol) {
    void *real = xp_real_dlsym(handle, symbol);
    if (!symbol || !real) return real;

    if (strcmp(symbol, "eglCreateWindowSurface") == 0) {
        if (real != (void *)&xp_wrap_eglCreateWindowSurface) {
            g_real_eglCreateWindowSurface = (pfn_eglCreateWindowSurface_t)real;
        }
        return (void *)&xp_wrap_eglCreateWindowSurface;
    }
    if (strcmp(symbol, "eglDestroySurface") == 0) {
        if (real != (void *)&xp_wrap_eglDestroySurface) {
            g_real_eglDestroySurface = (pfn_eglDestroySurface_t)real;
        }
        return (void *)&xp_wrap_eglDestroySurface;
    }
    if (strcmp(symbol, "eglMakeCurrent") == 0) {
        if (real != (void *)&xp_wrap_eglMakeCurrent) {
            g_real_eglMakeCurrent = (pfn_eglMakeCurrent_t)real;
        }
        return (void *)&xp_wrap_eglMakeCurrent;
    }
    if (strcmp(symbol, "gbm_surface_release_buffer") == 0) {
        if (real != (void *)&xp_wrap_gbm_surface_release_buffer) {
            g_real_gbm_surface_release_buffer = (pfn_gbm_surface_release_buffer_t)real;
        }
        return (void *)&xp_wrap_gbm_surface_release_buffer;
    }
    if (strcmp(symbol, "gbm_surface_destroy") == 0) {
        if (real != (void *)&xp_wrap_gbm_surface_destroy) {
            g_real_gbm_surface_destroy = (pfn_gbm_surface_destroy_t)real;
        }
        return (void *)&xp_wrap_gbm_surface_destroy;
    }
    return real;
}

__attribute__((constructor))
static void xp_preload_ctor(void) {
    (void)xp_get_real_dlsym();
    (void)setenv("SDL_NO_SIGNAL_HANDLERS", "1", 0);
    xp_install_crash_handlers();
}

struct xp_thread_start_ctx {
    void *(*start_routine)(void *);
    void *arg;
};

static void *xp_thread_trampoline(void *raw) {
    struct xp_thread_start_ctx *ctx = (struct xp_thread_start_ctx *)raw;
    void *(*fn)(void *) = ctx->start_routine;
    void *arg = ctx->arg;
    free(ctx);
    xp_install_thread_altstack();
    return fn(arg);
}

int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*start_routine)(void *), void *arg) {
    static int (*real_pthread_create)(pthread_t *, const pthread_attr_t *,
                                      void *(*)(void *), void *) = NULL;
    if (!real_pthread_create) {
        real_pthread_create = (int (*)(pthread_t *, const pthread_attr_t *,
                                       void *(*)(void *), void *))xp_real_dlsym(RTLD_NEXT, "pthread_create");
    }
    if (!real_pthread_create) return EAGAIN;

    size_t min_stack = (size_t)XP_DEFAULT_STACK_MB * 1024U * 1024U;
    const char *env_mb = getenv("XP3D_PTHREAD_STACK_MB");
    if (env_mb && env_mb[0] != '\0') {
        long v = strtol(env_mb, NULL, 10);
        if (v <= 0) min_stack = 0;
        else if (v <= 64) min_stack = (size_t)v * 1024U * 1024U;
    }

    pthread_attr_t local_attr;
    int use_local_attr = 0;
    const pthread_attr_t *pass_attr = attr;

    if (min_stack > 0) {
        size_t cur_stack = 0;
        if (attr) {
            (void)pthread_attr_getstacksize(attr, &cur_stack);
        }
        if (!attr && pthread_attr_init(&local_attr) == 0) {
            use_local_attr = 1;
            (void)pthread_attr_getstacksize(&local_attr, &cur_stack);
            if (cur_stack < min_stack) {
                (void)pthread_attr_setstacksize(&local_attr, min_stack);
            }
            pass_attr = &local_attr;
        } else if (attr && cur_stack > 0 && cur_stack < min_stack) {
            /* Preserve caller detachstate/sched if attr was passed with default small stack */
            void *stk_addr = NULL;
            size_t stk_sz = 0;
            if (pthread_attr_getstack(attr, &stk_addr, &stk_sz) == 0 && stk_addr == NULL &&
                pthread_attr_init(&local_attr) == 0) {
                int detach = PTHREAD_CREATE_JOINABLE;
                if (pthread_attr_getdetachstate(attr, &detach) == 0) {
                    (void)pthread_attr_setdetachstate(&local_attr, detach);
                }
                (void)pthread_attr_setstacksize(&local_attr, min_stack);
                use_local_attr = 1;
                pass_attr = &local_attr;
            }
        }
    }

    struct xp_thread_start_ctx *tctx =
        (struct xp_thread_start_ctx *)malloc(sizeof(*tctx));
    int rc;
    if (tctx) {
        tctx->start_routine = start_routine;
        tctx->arg = arg;
        rc = real_pthread_create(thread, pass_attr, xp_thread_trampoline, tctx);
        if (rc != 0) {
            free(tctx);
        }
    } else {
        rc = real_pthread_create(thread, pass_attr, start_routine, arg);
    }

    if (use_local_attr) {
        (void)pthread_attr_destroy(&local_attr);
    }
    return rc;
}

#define FOURCC_ARGB8888 0x34325241U /* 'AR24' */
#define FOURCC_XRGB8888 0x34325258U /* 'XR24' */

#if XP3D_ENABLE_SDL_HUD
#define XP_HUD_H           16
#define XP_HUD_MAX_TEXT    256
#define XP_HUD_DEBOUNCE_MS 180ULL
#define XP_MAX_RENDERERS   4
#define XP_MAX_3D_CTXS     16

#define XP_STATUS_PATH     "/run/appliance_status.txt"
#define XP_SHOW_HUD_PATH   "/run/xp_show_hud"
#define XP_SHOW_HUD_TMP    "/run/.xp_show_hud.preload.tmp"
#define XP_SHOW_HUD_LOCK   "/run/xp_show_hud.lock"
#define XP_TARGET_RES_PATH "/run/xp_target_res"
#define XP_ACTIVE_RES_PATH "/run/xp_active_res"
#define XP_ACTIVE_RES_TMP  "/run/.xp_active_res.tmp"
#define XP_VIDEO_MODE_PATH "/run/xp_video_mode"
#define XP_VIDEO_MODE_TMP  "/run/.xp_video_mode.tmp"
#define XP_KMS_CARD_PATH   "/run/xp_kms_card"

/* ARGB8888 colors matching xp_fb_viewer.c */
#define HUD_ARGB_BG        0xFF0C182AU /* RGB(12, 24, 42)  */
#define HUD_ARGB_BORDER    0xFF235F91U /* RGB(35, 95, 145) */
#define HUD_ARGB_FG        0xFF5AF5DCU /* RGB(90, 245, 220)*/
#endif

/* ============================================================================
 * 1. DRM ADDFB2 ARGB8888 -> XRGB8888 primary-plane scanout shim
 * ============================================================================ */
int ioctl(int fd, int req, ...) {
    static int (*real_ioctl)(int, int, ...) = NULL;
    if (!real_ioctl) {
        real_ioctl = (int (*)(int, int, ...))xp_real_dlsym(RTLD_NEXT, "ioctl");
    }

    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);

    if (((unsigned int)req == (unsigned int)DRM_IOCTL_MODE_ADDFB2) && arg) {
        struct drm_mode_fb_cmd2 *fb = (struct drm_mode_fb_cmd2 *)arg;
        if (fb->pixel_format == FOURCC_ARGB8888 && (fb->width > 256U || fb->height > 256U)) {
            fb->pixel_format = FOURCC_XRGB8888;
        }
    }

#if XP3D_ENABLE_SDL_HUD
    if ((unsigned int)req == (unsigned int)DRM_IOCTL_MODE_SETCRTC) {
        int rc = real_ioctl(fd, req, arg);
        if (rc < 0 && errno == EBUSY) {
            /* If an async/vsync pageflip is still completing when SDL2 recreates
             * KMSDRM surfaces for a live mode switch, wait briefly without
             * consuming drm_fd's flip event so KMSDRM_WaitPageflip stays in sync. */
            for (int attempt = 0; attempt < 25 && rc < 0 && errno == EBUSY; attempt++) {
                usleep(2000);
                rc = real_ioctl(fd, req, arg);
            }
        }
        return rc;
    }
#endif

    return real_ioctl(fd, req, arg);
}

#if XP3D_ENABLE_SDL_HUD
/* ============================================================================
 * 2. Lazily resolved SDL2 function table (no DT_NEEDED on libSDL2)
 * ============================================================================ */
static struct {
    int initialized;
    SDL_bool (*SetHint)(const char *, const char *);
    SDL_Window *(*CreateWindow)(const char *, int, int, int, int, Uint32);
    void (*DestroyWindow)(SDL_Window *);
    Uint32 (*GetWindowFlags)(SDL_Window *);
    int (*GetWindowDisplayIndex)(SDL_Window *);
    void (*SetWindowSize)(SDL_Window *, int, int);
    int (*SetWindowFullscreen)(SDL_Window *, Uint32);
    int (*SetWindowDisplayMode)(SDL_Window *, const SDL_DisplayMode *);
    int (*GetDesktopDisplayMode)(int, SDL_DisplayMode *);
    int (*GetNumDisplayModes)(int);
    int (*GetDisplayMode)(int, int, SDL_DisplayMode *);
    SDL_DisplayMode *(*GetClosestDisplayMode)(int, const SDL_DisplayMode *, SDL_DisplayMode *);
    int (*PushEvent)(SDL_Event *);
    int (*PollEvent)(SDL_Event *);
    SDL_Keymod (*GetModState)(void);
    Uint32 (*GetWindowID)(SDL_Window *);
    SDL_Renderer *(*CreateRenderer)(SDL_Window *, int, Uint32);
    void (*RenderPresent)(SDL_Renderer *);
    void (*DestroyRenderer)(SDL_Renderer *);
    SDL_Window *(*RenderGetWindow)(SDL_Renderer *);
    int (*GetRendererOutputSize)(SDL_Renderer *, int *, int *);
    void (*RenderGetLogicalSize)(SDL_Renderer *, int *, int *);
    int (*RenderSetLogicalSize)(SDL_Renderer *, int, int);
    void (*RenderGetViewport)(SDL_Renderer *, SDL_Rect *);
    int (*RenderSetViewport)(SDL_Renderer *, const SDL_Rect *);
    void (*RenderGetScale)(SDL_Renderer *, float *, float *);
    int (*RenderSetScale)(SDL_Renderer *, float, float);
    SDL_bool (*RenderIsClipEnabled)(SDL_Renderer *);
    void (*RenderGetClipRect)(SDL_Renderer *, SDL_Rect *);
    int (*RenderSetClipRect)(SDL_Renderer *, const SDL_Rect *);
    SDL_Texture *(*CreateTexture)(SDL_Renderer *, Uint32, int, int, int);
    int (*UpdateTexture)(SDL_Texture *, const SDL_Rect *, const void *, int);
    void (*DestroyTexture)(SDL_Texture *);
    int (*SetTextureBlendMode)(SDL_Texture *, SDL_BlendMode);
    int (*RenderCopy)(SDL_Renderer *, SDL_Texture *, const SDL_Rect *, const SDL_Rect *);
    SDL_GLContext (*GL_CreateContext)(SDL_Window *);
    void (*GL_DeleteContext)(SDL_GLContext);
    int (*GL_MakeCurrent)(SDL_Window *, SDL_GLContext);
    SDL_GLContext (*GL_GetCurrentContext)(void);
    void (*GL_ResetAttributes)(void);
    int (*GL_SetAttribute)(SDL_GLattr, int);
    void (*GL_SwapWindow)(SDL_Window *);
} g_sdl;

static pthread_once_t g_sdl_once = PTHREAD_ONCE_INIT;

#define LOAD_SDL_SYM(field) \
    do { g_sdl.field = (__typeof__(g_sdl.field))xp_real_dlsym(RTLD_NEXT, "SDL_" #field); } while (0)

static void init_sdl_syms(void) {
    LOAD_SDL_SYM(SetHint);
    LOAD_SDL_SYM(CreateWindow);
    LOAD_SDL_SYM(DestroyWindow);
    LOAD_SDL_SYM(GetWindowFlags);
    LOAD_SDL_SYM(GetWindowDisplayIndex);
    LOAD_SDL_SYM(SetWindowSize);
    LOAD_SDL_SYM(SetWindowFullscreen);
    LOAD_SDL_SYM(SetWindowDisplayMode);
    LOAD_SDL_SYM(GetDesktopDisplayMode);
    LOAD_SDL_SYM(GetNumDisplayModes);
    LOAD_SDL_SYM(GetDisplayMode);
    LOAD_SDL_SYM(GetClosestDisplayMode);
    LOAD_SDL_SYM(PushEvent);
    LOAD_SDL_SYM(PollEvent);
    LOAD_SDL_SYM(GetModState);
    LOAD_SDL_SYM(GetWindowID);
    LOAD_SDL_SYM(CreateRenderer);
    LOAD_SDL_SYM(RenderPresent);
    LOAD_SDL_SYM(DestroyRenderer);
    LOAD_SDL_SYM(RenderGetWindow);
    LOAD_SDL_SYM(GetRendererOutputSize);
    LOAD_SDL_SYM(RenderGetLogicalSize);
    LOAD_SDL_SYM(RenderSetLogicalSize);
    LOAD_SDL_SYM(RenderGetViewport);
    LOAD_SDL_SYM(RenderSetViewport);
    LOAD_SDL_SYM(RenderGetScale);
    LOAD_SDL_SYM(RenderSetScale);
    LOAD_SDL_SYM(RenderIsClipEnabled);
    LOAD_SDL_SYM(RenderGetClipRect);
    LOAD_SDL_SYM(RenderSetClipRect);
    LOAD_SDL_SYM(CreateTexture);
    LOAD_SDL_SYM(UpdateTexture);
    LOAD_SDL_SYM(DestroyTexture);
    LOAD_SDL_SYM(SetTextureBlendMode);
    LOAD_SDL_SYM(RenderCopy);
    LOAD_SDL_SYM(GL_CreateContext);
    LOAD_SDL_SYM(GL_DeleteContext);
    LOAD_SDL_SYM(GL_MakeCurrent);
    LOAD_SDL_SYM(GL_GetCurrentContext);
    LOAD_SDL_SYM(GL_ResetAttributes);
    LOAD_SDL_SYM(GL_SetAttribute);
    LOAD_SDL_SYM(GL_SwapWindow);
    g_sdl.initialized = 1;
}

static inline void ensure_sdl_syms(void) {
    pthread_once(&g_sdl_once, init_sdl_syms);
}

/* ============================================================================
 * 3. Shared 2D HUD state, 3D passthrough guard, and 8x16 bitmap rasterizer
 * ============================================================================ */
static pthread_mutex_t g_hud_mtx = PTHREAD_MUTEX_INITIALIZER;
static int      g_show_hud               = 1;
static uint32_t g_hud_gen                = 1;
static int      g_need_expose            = 0;
static int      g_swallow_f12_up         = 0;
static int      g_swallow_f10_up         = 0;
static int      g_swallow_fn_sc          = 0;
static SDL_Window *g_main_window         = NULL;
static Uint32   g_main_window_id         = 0;
static int      g_have_ui_tid            = 0;
static pthread_t g_ui_tid;
static int      g_have_native_mode       = 0;
static SDL_DisplayMode g_native_mode;
static int      g_force_exclusive_mode   = 0;
static char     g_target_res_str[32]     = "";
static int      g_desired_w              = 0;
static int      g_desired_h              = 0;
static int      g_recorded_w             = 0;
static int      g_recorded_h             = 0;
static int      g_mode_switch_fixup      = 0;
static uint64_t g_last_res_ms            = 0;
static char     g_kms_card[32]           = "";
static uint64_t g_last_vis_ms            = 0;
static uint64_t g_last_txt_ms            = 0;
static int      g_active_renderers       = 0;
static int      g_active_3d_ctxs         = 0;
static SDL_GLContext g_3d_ctxs[XP_MAX_3D_CTXS];
static uint64_t g_last_3d_swap_ms        = 0;
static char     g_status_text[XP_HUD_MAX_TEXT] =
    "XpLinux-3D | Booting Windows XP... | [F12:HUD Ctrl+Alt+F12:Menu F10:Shell]";

static __thread int t_in_render_present  = 0;
static __thread int t_in_create_renderer = 0;
static __thread int t_in_mode_apply      = 0;

static int xp_is_vt1_active(void);

static uint64_t hud_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int xp_is_3d_passthrough_locked(uint64_t now) {
    if (g_active_3d_ctxs > 0) {
        return 1;
    }
    uint64_t last_3d = __atomic_load_n(&g_last_3d_swap_ms, __ATOMIC_RELAXED);
    if (last_3d != 0ULL && now >= last_3d && (now - last_3d) < 1000ULL) {
        return 1;
    }
    return 0;
}

static int xp_on_ui_thread_locked(void) {
    if (!g_have_ui_tid) {
        return 1;
    }
    return pthread_equal(pthread_self(), g_ui_tid) ? 1 : 0;
}

static int read_small_file(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = '\0';
    return (int)n;
}

/* Atomically toggles /run/xp_show_hud with a 180 ms cross-process debounce so
 * xp3d_hotkeyd and SDL_PollEvent never double-toggle the same physical F12 press. */
static void xp_hud_toggle_debounced(void) {
    uint64_t now = hud_now_ms();
    int new_val = -1;

    int lfd = open(XP_SHOW_HUD_LOCK, O_CREAT | O_RDWR | O_CLOEXEC, 0666);
    if (lfd >= 0) {
        (void)flock(lfd, LOCK_EX);
    }

    int cur_val = 1;
    unsigned long long file_ms = 0ULL;
    char buf[64];
    if (read_small_file(XP_SHOW_HUD_PATH, buf, sizeof(buf)) > 0) {
        int parsed_val = 1;
        unsigned long long parsed_ms = 0ULL;
        int n = sscanf(buf, "%d %llu", &parsed_val, &parsed_ms);
        if (n >= 1) cur_val = (parsed_val != 0) ? 1 : 0;
        if (n >= 2) file_ms = parsed_ms;
    } else {
        pthread_mutex_lock(&g_hud_mtx);
        cur_val = g_show_hud;
        pthread_mutex_unlock(&g_hud_mtx);
    }

    if (file_ms != 0ULL && now >= (uint64_t)file_ms &&
        (now - (uint64_t)file_ms) < XP_HUD_DEBOUNCE_MS) {
        /* Already toggled moments ago by xp3d_hotkeyd; adopt its value */
        new_val = cur_val;
    } else {
        new_val = !cur_val;
        int tfd = open(XP_SHOW_HUD_TMP, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
        if (tfd >= 0) {
            char out[64];
            int len = snprintf(out, sizeof(out), "%d %llu\n", new_val, (unsigned long long)now);
            if (len > 0) (void)write(tfd, out, (size_t)len);
            close(tfd);
            (void)rename(XP_SHOW_HUD_TMP, XP_SHOW_HUD_PATH);
        }
    }

    if (lfd >= 0) {
        (void)flock(lfd, LOCK_UN);
        close(lfd);
    }

    pthread_mutex_lock(&g_hud_mtx);
    if (new_val != g_show_hud) {
        g_show_hud = new_val;
        if (!xp_is_3d_passthrough_locked(now) && g_active_renderers > 0) {
            g_need_expose = 1;
        }
    }
    g_last_vis_ms = now;
    pthread_mutex_unlock(&g_hud_mtx);
}

static void xp_hud_refresh_state_locked(uint64_t now, int force) {
    int allow_expose = (!xp_is_3d_passthrough_locked(now) && g_active_renderers > 0);
    if (!allow_expose) {
        g_need_expose = 0;
    }

    if (force || (now - g_last_vis_ms) >= 80ULL) {
        g_last_vis_ms = now;
        char vbuf[64];
        if (read_small_file(XP_SHOW_HUD_PATH, vbuf, sizeof(vbuf)) > 0) {
            int v = 1;
            if (sscanf(vbuf, "%d", &v) == 1) {
                v = (v != 0) ? 1 : 0;
                if (v != g_show_hud) {
                    g_show_hud = v;
                    if (allow_expose) g_need_expose = 1;
                }
            }
        }
    }

    if (g_show_hud && (force || (now - g_last_txt_ms) >= 350ULL)) {
        g_last_txt_ms = now;
        char tbuf[XP_HUD_MAX_TEXT];
        if (read_small_file(XP_STATUS_PATH, tbuf, sizeof(tbuf)) > 0) {
            size_t len = strcspn(tbuf, "\r\n");
            tbuf[len] = '\0';
            if (len > 0 && strcmp(tbuf, g_status_text) != 0) {
                memcpy(g_status_text, tbuf, len + 1);
                g_hud_gen++;
                if (g_hud_gen == 0) g_hud_gen = 1;
                if (allow_expose) g_need_expose = 1;
            }
        }
    }
}

static void rasterize_hud_bar(uint32_t *pixels, int width, const char *text,
                              uint32_t bg, uint32_t border, uint32_t fg) {
    if (!pixels || width <= 0) return;

    for (int ty = 0; ty < XP_HUD_H; ty++) {
        uint32_t *row = pixels + (size_t)ty * (size_t)width;
        uint32_t c = (ty == XP_HUD_H - 1) ? border : bg;
        for (int x = 0; x < width; x++) {
            row[x] = c;
        }
    }

    int cx = 6;
    for (const char *p = text; *p && (cx + 8) <= width; p++, cx += 8) {
        uint8_t ch = (uint8_t)*p;
        const uint8_t *glyph = &gVgaFont8x16[(uint32_t)ch * 16U];
        for (int gy = 0; gy < XP_HUD_H; gy++) {
            uint8_t bits = glyph[gy];
            if (!bits) continue;
            uint32_t *row = pixels + (size_t)gy * (size_t)width;
            for (int gx = 0; gx < 8; gx++) {
                if (bits & (0x80U >> gx)) {
                    row[cx + gx] = fg;
                }
            }
        }
    }
}

/* ============================================================================
 * 4. Boot-time & Live KMSDRM Resolution Control (/run/xp_target_res)
 * ============================================================================ */
static void write_atomic_file(const char *tmp_path, const char *final_path, const char *content) {
    int fd = open(tmp_path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    size_t len = strlen(content);
    if (len > 0) (void)write(fd, content, len);
    close(fd);
    (void)rename(tmp_path, final_path);
}

static void xp_parse_target_res(int *out_is_auto, int *out_w, int *out_h,
                                char *norm_str, size_t norm_cap) {
    *out_is_auto = 1;
    *out_w = 0;
    *out_h = 0;
    snprintf(norm_str, norm_cap, "auto");

    char buf[64];
    if (read_small_file(XP_TARGET_RES_PATH, buf, sizeof(buf)) <= 0) {
        return;
    }

    char *p = buf;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    size_t len = strcspn(p, " \t\r\n");
    p[len] = '\0';

    if (len == 0 || strcasecmp(p, "auto") == 0 ||
        strcasecmp(p, "native") == 0 || strcasecmp(p, "preferred") == 0) {
        return;
    }

    int w = 0, h = 0;
    char sep = 0, extra = 0;
    if (sscanf(p, "%d%c%d%c", &w, &sep, &h, &extra) == 3 &&
        (sep == 'x' || sep == 'X') &&
        w >= 320 && w <= 7680 && h >= 200 && h <= 4320) {
        *out_is_auto = 0;
        *out_w = w;
        *out_h = h;
        snprintf(norm_str, norm_cap, "%dx%d", w, h);
    }
}

static int xp_resolve_display_mode(int disp_idx, int is_auto, int req_w, int req_h,
                                   SDL_DisplayMode *out_mode) {
    if (!out_mode) return -1;
    memset(out_mode, 0, sizeof(*out_mode));
    if (disp_idx < 0) disp_idx = 0;

    SDL_DisplayMode desk;
    memset(&desk, 0, sizeof(desk));
    int have_desk = 0;
    if (g_sdl.GetDesktopDisplayMode && g_sdl.GetDesktopDisplayMode(disp_idx, &desk) == 0 &&
        desk.w > 0 && desk.h > 0) {
        have_desk = 1;
        pthread_mutex_lock(&g_hud_mtx);
        if (!g_have_native_mode) {
            g_native_mode = desk;
            g_have_native_mode = 1;
        }
        pthread_mutex_unlock(&g_hud_mtx);
    }

    if (is_auto) {
        pthread_mutex_lock(&g_hud_mtx);
        int ok = g_have_native_mode;
        if (ok) *out_mode = g_native_mode;
        pthread_mutex_unlock(&g_hud_mtx);
        if (ok) return 0;
        if (have_desk) {
            *out_mode = desk;
            return 0;
        }
        return -1;
    }

    if (g_sdl.GetNumDisplayModes && g_sdl.GetDisplayMode) {
        int n = g_sdl.GetNumDisplayModes(disp_idx);
        int best_score = -1;
        SDL_DisplayMode best_m;
        memset(&best_m, 0, sizeof(best_m));
        for (int i = 0; i < n; i++) {
            SDL_DisplayMode m;
            memset(&m, 0, sizeof(m));
            if (g_sdl.GetDisplayMode(disp_idx, i, &m) != 0) continue;
            if (m.w == req_w && m.h == req_h) {
                int score = (m.refresh_rate == 60) ? 10000 :
                            ((m.refresh_rate >= 59 && m.refresh_rate <= 75) ? (5000 + m.refresh_rate) :
                             m.refresh_rate);
                if (score > best_score) {
                    best_score = score;
                    best_m = m;
                }
            }
        }
        if (best_score >= 0) {
            *out_mode = best_m;
            return 0;
        }
    }

    if (g_sdl.GetClosestDisplayMode) {
        SDL_DisplayMode want;
        memset(&want, 0, sizeof(want));
        want.w = req_w;
        want.h = req_h;
        want.refresh_rate = 60;
        if (g_sdl.GetClosestDisplayMode(disp_idx, &want, out_mode) != NULL &&
            out_mode->w > 0 && out_mode->h > 0) {
            return 0;
        }
    }

    if (have_desk) {
        *out_mode = desk;
        return 0;
    }
    return -1;
}

static void xp_record_active_output(int w, int h) {
    if (w <= 0 || h <= 0) return;

    char card[32];
    pthread_mutex_lock(&g_hud_mtx);
    if (w == g_recorded_w && h == g_recorded_h) {
        pthread_mutex_unlock(&g_hud_mtx);
        return;
    }
    g_recorded_w = w;
    g_recorded_h = h;

    if (g_kms_card[0] == '\0') {
        char cbuf[64];
        if (read_small_file(XP_KMS_CARD_PATH, cbuf, sizeof(cbuf)) > 0) {
            size_t clen = strcspn(cbuf, " \t\r\n");
            cbuf[clen] = '\0';
            if (clen > 0 && clen < sizeof(g_kms_card)) {
                memcpy(g_kms_card, cbuf, clen + 1);
            }
        }
        if (g_kms_card[0] == '\0' && read_small_file(XP_VIDEO_MODE_PATH, cbuf, sizeof(cbuf)) > 0) {
            const char *cp = strstr(cbuf, "card");
            if (cp) {
                size_t k = 4;
                while (cp[k] >= '0' && cp[k] <= '9' && k < sizeof(g_kms_card) - 1) k++;
                memcpy(g_kms_card, cp, k);
                g_kms_card[k] = '\0';
            }
        }
        if (g_kms_card[0] == '\0') {
            snprintf(g_kms_card, sizeof(g_kms_card), "card0");
        }
    }
    memcpy(card, g_kms_card, sizeof(card));
    pthread_mutex_unlock(&g_hud_mtx);

    char res_buf[48];
    snprintf(res_buf, sizeof(res_buf), "%dx%d\n", w, h);
    write_atomic_file(XP_ACTIVE_RES_TMP, XP_ACTIVE_RES_PATH, res_buf);

    char vm_buf[96];
    snprintf(vm_buf, sizeof(vm_buf), "3D:KMSDRM(%s:%dx%d)\n", card, w, h);
    write_atomic_file(XP_VIDEO_MODE_TMP, XP_VIDEO_MODE_PATH, vm_buf);
}

static void xp_refresh_renderer_for_new_output(SDL_Renderer *renderer, SDL_Window *win,
                                               int out_w, int out_h) {
    if (!renderer || out_w <= 0 || out_h <= 0) return;

    /* SDL2's KMSDRM_DirtySurfaces fires SDL_WINDOWEVENT_RESIZED before recreating
     * windata->egl_surface, causing KMSDRM_CreateSurfaces's subsequent RESIZED event
     * to be dropped (window->w/h already matched). Push SIZE_CHANGED now that the
     * new GBM/EGL surface is live so SDL_Renderer recomputes dpi_scale & viewport. */
    if (win && g_sdl.PushEvent && g_sdl.GetWindowID) {
        SDL_Event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = SDL_WINDOWEVENT;
        ev.window.type = SDL_WINDOWEVENT;
        ev.window.windowID = g_sdl.GetWindowID(win);
        ev.window.event = SDL_WINDOWEVENT_SIZE_CHANGED;
        ev.window.data1 = out_w;
        ev.window.data2 = out_h;
        (void)g_sdl.PushEvent(&ev);
    }

    if (g_sdl.RenderGetLogicalSize && g_sdl.RenderSetLogicalSize) {
        int lw = 0, lh = 0;
        g_sdl.RenderGetLogicalSize(renderer, &lw, &lh);
        if (lw > 0 && lh > 0) {
            (void)g_sdl.RenderSetLogicalSize(renderer, lw, lh);
        }
    }
}

static void xp_poll_target_res_change(void) {
    if (t_in_mode_apply || !g_sdl.SetWindowDisplayMode) return;

    uint64_t now = hud_now_ms();
    SDL_Window *win = NULL;
    char prev_target[32];

    pthread_mutex_lock(&g_hud_mtx);
    /* Never mutate KMSDRM surfaces from a worker thread or while an accelerated
     * 3D context (mesapt Thread(Engine) / glidept) owns the window's EGLSurface. */
    if (!xp_on_ui_thread_locked() || xp_is_3d_passthrough_locked(now) ||
        g_active_renderers <= 0 || (now - g_last_res_ms) < 200ULL || !g_main_window) {
        pthread_mutex_unlock(&g_hud_mtx);
        return;
    }
    g_last_res_ms = now;
    win = g_main_window;
    memcpy(prev_target, g_target_res_str, sizeof(prev_target));
    pthread_mutex_unlock(&g_hud_mtx);

    /* Wait until tty1 is active so mode changes picked on tty4 apply cleanly
     * when QEMU owns/re-acquires DRM master on tty1. */
    if (!xp_is_vt1_active()) {
        return;
    }

    int is_auto = 1, req_w = 0, req_h = 0;
    char norm_str[32];
    xp_parse_target_res(&is_auto, &req_w, &req_h, norm_str, sizeof(norm_str));

    if (strcmp(norm_str, prev_target) == 0) {
        return;
    }

    int disp_idx = g_sdl.GetWindowDisplayIndex ? g_sdl.GetWindowDisplayIndex(win) : 0;
    SDL_DisplayMode desired;
    if (xp_resolve_display_mode(disp_idx, is_auto, req_w, req_h, &desired) != 0) {
        return;
    }

    pthread_mutex_lock(&g_hud_mtx);
    if (xp_is_3d_passthrough_locked(hud_now_ms())) {
        pthread_mutex_unlock(&g_hud_mtx);
        return;
    }
    snprintf(g_target_res_str, sizeof(g_target_res_str), "%s", norm_str);
    g_force_exclusive_mode = 1;
    g_desired_w = desired.w;
    g_desired_h = desired.h;
    g_mode_switch_fixup = 3;
    g_need_expose = 1;
    g_hud_gen++;
    if (g_hud_gen == 0) g_hud_gen = 1;
    pthread_mutex_unlock(&g_hud_mtx);

    xp_gl_lock();
    t_in_mode_apply = 1;
    if (g_sdl.GL_MakeCurrent) {
        (void)g_sdl.GL_MakeCurrent(win, NULL);
    }
    (void)g_sdl.SetWindowDisplayMode(win, &desired);
    if (g_sdl.SetWindowFullscreen && g_sdl.GetWindowFlags) {
        Uint32 wf = g_sdl.GetWindowFlags(win);
        if (!(wf & SDL_WINDOW_FULLSCREEN) ||
            (wf & SDL_WINDOW_FULLSCREEN_DESKTOP) == SDL_WINDOW_FULLSCREEN_DESKTOP) {
            (void)g_sdl.SetWindowFullscreen(win, SDL_WINDOW_FULLSCREEN);
        }
    }
    t_in_mode_apply = 0;
    xp_gl_unlock();
}

SDL_Window *SDL_CreateWindow(const char *title, int x, int y, int w, int h, Uint32 flags) {
    ensure_sdl_syms();
    if (!g_sdl.CreateWindow) return NULL;
    if (g_sdl.SetHint) {
        (void)g_sdl.SetHint("SDL_VIDEO_MINIMIZE_ON_FOCUS_LOSS", "0");
    }

    int is_fullscreen_req = ((flags & SDL_WINDOW_FULLSCREEN) != 0);
    int is_auto = 1, req_w = 0, req_h = 0;
    char norm_str[32];
    xp_parse_target_res(&is_auto, &req_w, &req_h, norm_str, sizeof(norm_str));

    SDL_DisplayMode chosen;
    memset(&chosen, 0, sizeof(chosen));
    int have_chosen = 0;
    int apply_exclusive = 0;

    if (is_fullscreen_req) {
        if (xp_resolve_display_mode(0, is_auto, req_w, req_h, &chosen) == 0) {
            have_chosen = 1;
        }
        pthread_mutex_lock(&g_hud_mtx);
        int force_excl = g_force_exclusive_mode;
        pthread_mutex_unlock(&g_hud_mtx);

        /* Keep QEMU's native SDL_WINDOW_FULLSCREEN_DESKTOP completely untouched
         * when VIDEO_MODE=auto unless a live mode switch already occurred. */
        if (have_chosen && (!is_auto || force_excl)) {
            apply_exclusive = 1;
            w = chosen.w;
            h = chosen.h;
            flags = (flags & ~(Uint32)SDL_WINDOW_FULLSCREEN_DESKTOP) | (Uint32)SDL_WINDOW_FULLSCREEN;
        }
    }

    if (is_fullscreen_req) {
        flags |= (Uint32)SDL_WINDOW_OPENGL;
    }
    SDL_Window *win = g_sdl.CreateWindow(title, x, y, w, h, flags);
    if (win && is_fullscreen_req) {
        if (apply_exclusive && g_sdl.SetWindowDisplayMode) {
            t_in_mode_apply = 1;
            (void)g_sdl.SetWindowDisplayMode(win, &chosen);
            t_in_mode_apply = 0;
        }
        Uint32 wid = g_sdl.GetWindowID ? g_sdl.GetWindowID(win) : 0;
        pthread_mutex_lock(&g_hud_mtx);
        g_main_window = win;
        if (wid != 0) g_main_window_id = wid;
        g_ui_tid = pthread_self();
        g_have_ui_tid = 1;
        snprintf(g_target_res_str, sizeof(g_target_res_str), "%s", norm_str);
        if (have_chosen) {
            g_desired_w = chosen.w;
            g_desired_h = chosen.h;
        }
        g_last_res_ms = hud_now_ms();
        pthread_mutex_unlock(&g_hud_mtx);

        if (have_chosen) {
            xp_record_active_output(chosen.w, chosen.h);
        }
    }
    return win;
}

void SDL_DestroyWindow(SDL_Window *window) {
    ensure_sdl_syms();
    if (window) {
        pthread_mutex_lock(&g_hud_mtx);
        if (g_main_window == window) {
            g_main_window = NULL;
            g_main_window_id = 0;
        }
        pthread_mutex_unlock(&g_hud_mtx);
    }
    if (g_sdl.DestroyWindow) {
        g_sdl.DestroyWindow(window);
    }
}

int SDL_SetWindowFullscreen(SDL_Window *window, Uint32 flags) {
    ensure_sdl_syms();
    if (!g_sdl.SetWindowFullscreen) return -1;
    xp_gl_lock();
    if (window && !t_in_mode_apply && (flags & SDL_WINDOW_FULLSCREEN)) {
        int is_auto = 1, req_w = 0, req_h = 0;
        char norm_str[32];
        xp_parse_target_res(&is_auto, &req_w, &req_h, norm_str, sizeof(norm_str));

        pthread_mutex_lock(&g_hud_mtx);
        int force_excl = g_force_exclusive_mode;
        int is_3d = xp_is_3d_passthrough_locked(hud_now_ms());
        pthread_mutex_unlock(&g_hud_mtx);

        if (!is_3d && (!is_auto || force_excl)) {
            int disp_idx = g_sdl.GetWindowDisplayIndex ? g_sdl.GetWindowDisplayIndex(window) : 0;
            SDL_DisplayMode desired;
            if (xp_resolve_display_mode(disp_idx, is_auto, req_w, req_h, &desired) == 0 &&
                g_sdl.SetWindowDisplayMode) {
                t_in_mode_apply = 1;
                if (g_sdl.GL_MakeCurrent) {
                    (void)g_sdl.GL_MakeCurrent(window, NULL);
                }
                (void)g_sdl.SetWindowDisplayMode(window, &desired);
                t_in_mode_apply = 0;
                flags = (flags & ~(Uint32)SDL_WINDOW_FULLSCREEN_DESKTOP) | (Uint32)SDL_WINDOW_FULLSCREEN;
            }
        }
    }
    if (window && g_sdl.GL_MakeCurrent) {
        (void)g_sdl.GL_MakeCurrent(window, NULL);
    }
    int rc = g_sdl.SetWindowFullscreen(window, flags);
    xp_gl_unlock();
    return rc;
}

void SDL_SetWindowSize(SDL_Window *window, int w, int h) {
    ensure_sdl_syms();
    if (!g_sdl.SetWindowSize) return;
    if (window && !t_in_mode_apply) {
        int ignore_resize = 0;
        pthread_mutex_lock(&g_hud_mtx);
        if (window == g_main_window) {
            ignore_resize = 1;
        }
        pthread_mutex_unlock(&g_hud_mtx);
        /* On SDL2's KMSDRM backend, SDL_SetWindowSize unconditionally calls
         * KMSDRM_DirtySurfaces(), marking windata->egl_surface_dirty = 1 and
         * tearing down gbm_surface / EGLSurface on the next swap even when
         * fullscreen! Ignore runtime window-size mutations on the KMSDRM main
         * fullscreen window outside explicit display-mode switches. */
        if (ignore_resize) {
            return;
        }
    }
    g_sdl.SetWindowSize(window, w, h);
}

/* ============================================================================
 * 5. SDL_CreateRenderer / SDL_DestroyRenderer / SDL_RenderPresent (2D Desktop)
 * ============================================================================ */
struct sdl_hud_slot {
    SDL_Renderer *renderer;
    SDL_Texture  *tex;
    int           w;
    uint32_t      gen;
};

static struct sdl_hud_slot g_sdl_slots[XP_MAX_RENDERERS];

SDL_Renderer *SDL_CreateRenderer(SDL_Window *window, int index, Uint32 flags) {
    ensure_sdl_syms();
    if (!g_sdl.CreateRenderer) return NULL;

    xp_gl_lock();

    /* CRITICAL KMSDRM / WineD3D UAF GUARD:
     * SDL2's GL_CreateRenderer() checks:
     *   (window->flags & SDL_WINDOW_OPENGL) &&
     *   profile_mask != SDL_GL_CONTEXT_PROFILE_ES &&
     *   major_version == 2 && minor_version == 1
     * NEVER call SDL_GL_ResetAttributes() or mutate color/depth/stencil/MSAA
     * attributes here: SDL_EGL_CreateSurface calls SDL_EGL_ChooseConfig(_this),
     * so changing depth/stencil/MSAA causes EGL_BAD_MATCH against existing
     * contexts! Only normalize context-version/profile/share attributes. */
    if (g_sdl.SetHint) {
        (void)g_sdl.SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
    }
    if (g_sdl.GL_SetAttribute) {
        (void)g_sdl.GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, 0);
        (void)g_sdl.GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
        (void)g_sdl.GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
        (void)g_sdl.GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
        (void)g_sdl.GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
    }
    if (window && g_sdl.GL_MakeCurrent) {
        (void)g_sdl.GL_MakeCurrent(window, NULL);
    }

    t_in_create_renderer = 1;
    SDL_Renderer *renderer = g_sdl.CreateRenderer(window, index, flags);
    t_in_create_renderer = 0;

    /* Release windata->egl_surface from Main Thread EGL TLS immediately so
     * vCPU 3D threads never fail eglMakeCurrent with EGL_BAD_ACCESS.
     * SDL2's GL_RenderPresent / GL_UpdateTexture automatically re-activate
     * renderer->context on demand. */
    if (renderer && window && g_sdl.GL_MakeCurrent) {
        (void)g_sdl.GL_MakeCurrent(window, NULL);
    }

    if (renderer) {
        pthread_mutex_lock(&g_hud_mtx);
        g_ui_tid = pthread_self();
        g_have_ui_tid = 1;
        g_active_renderers++;
        pthread_mutex_unlock(&g_hud_mtx);
    }
    xp_gl_unlock();
    return renderer;
}

void SDL_DestroyRenderer(SDL_Renderer *renderer) {
    ensure_sdl_syms();
    xp_gl_lock();
    if (renderer) {
        pthread_mutex_lock(&g_hud_mtx);
        if (g_active_renderers > 0) {
            g_active_renderers--;
        }
        for (int i = 0; i < XP_MAX_RENDERERS; i++) {
            if (g_sdl_slots[i].renderer == renderer) {
                if (g_sdl_slots[i].tex && g_sdl.DestroyTexture && g_active_3d_ctxs == 0) {
                    g_sdl.DestroyTexture(g_sdl_slots[i].tex);
                }
                memset(&g_sdl_slots[i], 0, sizeof(g_sdl_slots[i]));
            }
        }
        if (g_active_renderers == 0) {
            g_need_expose = 0;
        }
        pthread_mutex_unlock(&g_hud_mtx);
    }
    if (g_sdl.DestroyRenderer) {
        g_sdl.DestroyRenderer(renderer);
    }
    xp_gl_unlock();
}

void SDL_RenderPresent(SDL_Renderer *renderer) {
    ensure_sdl_syms();
    if (!g_sdl.RenderPresent) return;
    xp_gl_lock();
    if (!renderer) {
        g_sdl.RenderPresent(renderer);
        xp_gl_unlock();
        return;
    }

    uint64_t now = hud_now_ms();
    int in_3d = 0;
    pthread_mutex_lock(&g_hud_mtx);
    in_3d = xp_is_3d_passthrough_locked(now);
    pthread_mutex_unlock(&g_hud_mtx);

    /* If qemu-3dfx's mglcntx_sdlgl transiently enables the 2D renderer while an
     * accelerated 3D context already exists, skip 2D presentation completely so
     * Main Thread never contends for windata->egl_surface against vCPU 3D swaps. */
    if (in_3d) {
        if (g_sdl.RenderGetWindow && g_sdl.GL_MakeCurrent) {
            SDL_Window *w3d = g_sdl.RenderGetWindow(renderer);
            if (w3d && g_sdl.GL_GetCurrentContext && g_sdl.GL_GetCurrentContext() != NULL) {
                (void)g_sdl.GL_MakeCurrent(w3d, NULL);
            }
        }
        xp_gl_unlock();
        return;
    }

    SDL_Window *win = NULL;
    if (g_sdl.RenderGetWindow && g_sdl.GetWindowID) {
        win = g_sdl.RenderGetWindow(renderer);
        if (win) {
            Uint32 wid = g_sdl.GetWindowID(win);
            if (wid != 0) {
                pthread_mutex_lock(&g_hud_mtx);
                g_main_window = win;
                g_main_window_id = wid;
                g_ui_tid = pthread_self();
                g_have_ui_tid = 1;
                pthread_mutex_unlock(&g_hud_mtx);
            }
        }
    }

    xp_poll_target_res_change();

    int show = 0;
    uint32_t gen = 0;
    char text_snap[XP_HUD_MAX_TEXT];

    pthread_mutex_lock(&g_hud_mtx);
    xp_hud_refresh_state_locked(hud_now_ms(), 0);
    show = g_show_hud;
    gen  = g_hud_gen;
    if (show) {
        memcpy(text_snap, g_status_text, sizeof(text_snap));
    }
    g_need_expose = 0;
    pthread_mutex_unlock(&g_hud_mtx);

    if (show && g_sdl.GetRendererOutputSize && g_sdl.CreateTexture &&
        g_sdl.UpdateTexture && g_sdl.RenderCopy) {
        int out_w = 0, out_h = 0;
        if (g_sdl.GetRendererOutputSize(renderer, &out_w, &out_h) == 0 &&
            out_w > 0 && out_h >= XP_HUD_H) {
            pthread_mutex_lock(&g_hud_mtx);
            struct sdl_hud_slot *slot = NULL;
            int free_idx = 0;
            for (int i = 0; i < XP_MAX_RENDERERS; i++) {
                if (g_sdl_slots[i].renderer == renderer) {
                    slot = &g_sdl_slots[i];
                    break;
                }
                if (!g_sdl_slots[i].renderer) {
                    free_idx = i;
                }
            }
            if (!slot) {
                slot = &g_sdl_slots[free_idx];
                if (slot->tex && g_sdl.DestroyTexture) {
                    g_sdl.DestroyTexture(slot->tex);
                }
                memset(slot, 0, sizeof(*slot));
                slot->renderer = renderer;
            }

            if (slot->tex && slot->w != out_w) {
                if (g_sdl.DestroyTexture) g_sdl.DestroyTexture(slot->tex);
                slot->tex = NULL;
                slot->w   = 0;
                slot->gen = 0;
            }

            if (!slot->tex) {
                slot->tex = g_sdl.CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
                                                SDL_TEXTUREACCESS_STREAMING,
                                                out_w, XP_HUD_H);
                if (slot->tex && g_sdl.SetTextureBlendMode) {
                    (void)g_sdl.SetTextureBlendMode(slot->tex, SDL_BLENDMODE_NONE);
                }
                slot->w   = out_w;
                slot->gen = 0;
            }

            if (slot->tex && slot->gen != gen) {
                uint32_t *px = (uint32_t *)malloc((size_t)out_w * XP_HUD_H * sizeof(uint32_t));
                if (px) {
                    rasterize_hud_bar(px, out_w, text_snap,
                                      HUD_ARGB_BG, HUD_ARGB_BORDER, HUD_ARGB_FG);
                    if (g_sdl.UpdateTexture(slot->tex, NULL, px, out_w * 4) == 0) {
                        slot->gen = gen;
                    }
                    free(px);
                }
            }

            SDL_Texture *hud_tex = slot->tex;
            pthread_mutex_unlock(&g_hud_mtx);

            if (hud_tex) {
                int orig_lw = 0, orig_lh = 0;
                SDL_Rect orig_vp = {0, 0, out_w, out_h};
                float orig_sx = 1.0f, orig_sy = 1.0f;
                SDL_bool orig_clip_en = SDL_FALSE;
                SDL_Rect orig_clip = {0, 0, 0, 0};

                if (g_sdl.RenderGetLogicalSize) g_sdl.RenderGetLogicalSize(renderer, &orig_lw, &orig_lh);
                if (g_sdl.RenderIsClipEnabled) {
                    orig_clip_en = g_sdl.RenderIsClipEnabled(renderer);
                    if (orig_clip_en && g_sdl.RenderGetClipRect) {
                        g_sdl.RenderGetClipRect(renderer, &orig_clip);
                    }
                }
                if (g_sdl.RenderGetViewport) g_sdl.RenderGetViewport(renderer, &orig_vp);
                if (g_sdl.RenderGetScale)    g_sdl.RenderGetScale(renderer, &orig_sx, &orig_sy);

                if ((orig_lw != 0 || orig_lh != 0) && g_sdl.RenderSetLogicalSize) {
                    (void)g_sdl.RenderSetLogicalSize(renderer, 0, 0);
                }
                if (orig_clip_en && g_sdl.RenderSetClipRect) {
                    (void)g_sdl.RenderSetClipRect(renderer, NULL);
                }
                if (g_sdl.RenderSetScale) {
                    (void)g_sdl.RenderSetScale(renderer, 1.0f, 1.0f);
                }
                if (g_sdl.RenderSetViewport) {
                    SDL_Rect full_vp = {0, 0, out_w, out_h};
                    (void)g_sdl.RenderSetViewport(renderer, &full_vp);
                }

                SDL_Rect dst = {0, 0, out_w, XP_HUD_H};
                (void)g_sdl.RenderCopy(renderer, hud_tex, NULL, &dst);

                if ((orig_lw != 0 || orig_lh != 0) && g_sdl.RenderSetLogicalSize) {
                    (void)g_sdl.RenderSetLogicalSize(renderer, orig_lw, orig_lh);
                }
                if (g_sdl.RenderSetViewport) (void)g_sdl.RenderSetViewport(renderer, &orig_vp);
                if (g_sdl.RenderSetScale)    (void)g_sdl.RenderSetScale(renderer, orig_sx, orig_sy);
                if (orig_clip_en && g_sdl.RenderSetClipRect) {
                    (void)g_sdl.RenderSetClipRect(renderer, &orig_clip);
                }
            }
        }
    }

    t_in_render_present = 1;
    g_sdl.RenderPresent(renderer);
    t_in_render_present = 0;

    if (g_sdl.GetRendererOutputSize && xp_is_vt1_active()) {
        int post_w = 0, post_h = 0;
        if (g_sdl.GetRendererOutputSize(renderer, &post_w, &post_h) == 0 &&
            post_w > 0 && post_h > 0) {
            xp_record_active_output(post_w, post_h);
            int do_fixup = 0;
            pthread_mutex_lock(&g_hud_mtx);
            if (g_mode_switch_fixup > 0) {
                if (g_desired_w <= 0 || (post_w == g_desired_w && post_h == g_desired_h)) {
                    do_fixup = 1;
                    g_mode_switch_fixup--;
                    g_need_expose = 1;
                } else {
                    g_need_expose = 1;
                }
            }
            pthread_mutex_unlock(&g_hud_mtx);
            if (do_fixup) {
                xp_refresh_renderer_for_new_output(renderer, win, post_w, post_h);
            }
        }
    }

    /* Always unbind windata->egl_surface from Main Thread TLS after 2D present
     * so KVM vCPU 3D threads can bind the shared KMSDRM EGLSurface at any time
     * without hitting EGL_BAD_ACCESS. */
    if (win && g_sdl.GL_MakeCurrent) {
        (void)g_sdl.GL_MakeCurrent(win, NULL);
    }
    xp_gl_unlock();
}

/* ============================================================================
 * 6. Accelerated 3D Context Tracking & Zero-Intrusion SDL_GL_SwapWindow
 * ============================================================================ */
SDL_GLContext SDL_GL_CreateContext(SDL_Window *window) {
    ensure_sdl_syms();
    if (!g_sdl.GL_CreateContext) return NULL;

    xp_gl_lock();
    SDL_GLContext ctx = g_sdl.GL_CreateContext(window);
    if (ctx && !t_in_create_renderer) {
        pthread_mutex_lock(&g_hud_mtx);
        int tracked = 0;
        for (int i = 0; i < XP_MAX_3D_CTXS; i++) {
            if (g_3d_ctxs[i] == ctx) {
                tracked = 1;
                break;
            }
        }
        if (!tracked) {
            for (int i = 0; i < XP_MAX_3D_CTXS; i++) {
                if (g_3d_ctxs[i] == NULL) {
                    g_3d_ctxs[i] = ctx;
                    tracked = 1;
                    break;
                }
            }
            g_active_3d_ctxs++;
        }
        g_need_expose = 0;
        pthread_mutex_unlock(&g_hud_mtx);
    }
    xp_gl_unlock();
    return ctx;
}

void SDL_GL_DeleteContext(SDL_GLContext context) {
    ensure_sdl_syms();
    xp_gl_lock();
    if (context) {
        pthread_mutex_lock(&g_hud_mtx);
        for (int i = 0; i < XP_MAX_3D_CTXS; i++) {
            if (g_3d_ctxs[i] == context) {
                g_3d_ctxs[i] = NULL;
                if (g_active_3d_ctxs > 0) {
                    g_active_3d_ctxs--;
                }
                break;
            }
        }
        if (g_active_3d_ctxs == 0) {
            __atomic_store_n(&g_last_3d_swap_ms, 0ULL, __ATOMIC_RELAXED);
            g_last_res_ms = 0;
            if (g_active_renderers > 0) {
                g_need_expose = 1;
            }
        }
        pthread_mutex_unlock(&g_hud_mtx);
    }
    if (g_sdl.GL_DeleteContext) {
        g_sdl.GL_DeleteContext(context);
    }
    xp_gl_unlock();
}

int SDL_GL_MakeCurrent(SDL_Window *window, SDL_GLContext context) {
    ensure_sdl_syms();
    if (!g_sdl.GL_MakeCurrent) return -1;
    xp_gl_lock();
    int rc = g_sdl.GL_MakeCurrent(window, context);
    xp_gl_unlock();
    return rc;
}

void SDL_GL_SwapWindow(SDL_Window *window) {
    ensure_sdl_syms();
    if (!g_sdl.GL_SwapWindow) return;

    xp_gl_lock();
    if (!t_in_render_present) {
        __atomic_store_n(&g_last_3d_swap_ms, hud_now_ms(), __ATOMIC_RELAXED);
    }
    g_sdl.GL_SwapWindow(window);
    xp_gl_unlock();
}

/* ============================================================================
 * 7. SDL_PollEvent (F10/F12 hotkey filter & 2D-only idle expose refresh)
 * ============================================================================ */
static int is_f12_key_event(const SDL_Event *ev) {
    return (ev->key.keysym.scancode == SDL_SCANCODE_F12 ||
            ev->key.keysym.sym == SDLK_F12);
}

static int is_f10_key_event(const SDL_Event *ev) {
    return (ev->key.keysym.scancode == SDL_SCANCODE_F10 ||
            ev->key.keysym.sym == SDLK_F10);
}

static int ctrl_alt_vt_target(const SDL_Event *ev) {
    SDL_Scancode sc = ev->key.keysym.scancode;
    SDL_Keycode sym = ev->key.keysym.sym;
    if (sc == SDL_SCANCODE_F12 || sym == SDLK_F12 ||
        sc == SDL_SCANCODE_F4  || sym == SDLK_F4)  return 4;
    if (sc == SDL_SCANCODE_F10 || sym == SDLK_F10 ||
        sc == SDL_SCANCODE_F2  || sym == SDLK_F2)  return 2;
    if (sc == SDL_SCANCODE_F3  || sym == SDLK_F3)  return 3;
    if (sc == SDL_SCANCODE_F1  || sym == SDLK_F1)  return 1;
    return 0;
}

static void xp_activate_vt(int vt_num) {
    static const char *const ttys[] = {"/dev/tty0", "/dev/tty1", "/dev/console"};
    for (size_t i = 0; i < sizeof(ttys) / sizeof(ttys[0]); i++) {
        int fd = open(ttys[i], O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        int rc = ioctl(fd, VT_ACTIVATE, (void *)(intptr_t)vt_num);
        close(fd);
        if (rc == 0) break;
    }
}

static int xp_is_vt1_active_uncached(void) {
    static int s_vt_fd = -1;
    struct vt_stat vts;

    if (s_vt_fd >= 0) {
        if (ioctl(s_vt_fd, VT_GETSTATE, &vts) == 0) {
            return (vts.v_active == 1);
        }
        close(s_vt_fd);
        s_vt_fd = -1;
    }

    static const char *const ttys[] = {"/dev/tty0", "/dev/tty1"};
    for (size_t i = 0; i < sizeof(ttys) / sizeof(ttys[0]); i++) {
        int fd = open(ttys[i], O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        if (ioctl(fd, VT_GETSTATE, &vts) == 0) {
            s_vt_fd = fd;
            return (vts.v_active == 1);
        }
        close(fd);
    }
    return 1;
}

static int xp_is_vt1_active(void) {
    static uint64_t s_last_vt_ms = 0;
    static int s_cached_vt1 = 1;
    uint64_t now = hud_now_ms();
    if (s_last_vt_ms != 0ULL && now >= s_last_vt_ms && (now - s_last_vt_ms) < 50ULL) {
        return s_cached_vt1;
    }
    s_last_vt_ms = now;
    s_cached_vt1 = xp_is_vt1_active_uncached();
    return s_cached_vt1;
}

static void xp_guard_hud_on_vt_chord(void) {
    uint64_t now = hud_now_ms();
    int lfd = open(XP_SHOW_HUD_LOCK, O_CREAT | O_RDWR | O_CLOEXEC, 0666);
    if (lfd >= 0) (void)flock(lfd, LOCK_EX);

    int cur_val = 1;
    char buf[64];
    if (read_small_file(XP_SHOW_HUD_PATH, buf, sizeof(buf)) > 0) {
        int pv = 1;
        if (sscanf(buf, "%d", &pv) >= 1) cur_val = (pv != 0) ? 1 : 0;
    } else {
        pthread_mutex_lock(&g_hud_mtx);
        cur_val = g_show_hud;
        pthread_mutex_unlock(&g_hud_mtx);
    }

    int tfd = open(XP_SHOW_HUD_TMP, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
    if (tfd >= 0) {
        char out[64];
        int len = snprintf(out, sizeof(out), "%d %llu\n", cur_val, (unsigned long long)now);
        if (len > 0) (void)write(tfd, out, (size_t)len);
        close(tfd);
        (void)rename(XP_SHOW_HUD_TMP, XP_SHOW_HUD_PATH);
    }

    if (lfd >= 0) {
        (void)flock(lfd, LOCK_UN);
        close(lfd);
    }
}

static int xp_hotkeyd_alive(void) {
    static uint64_t s_last_chk_ms = 0;
    static int s_alive = 0;
    uint64_t now = hud_now_ms();
    if (s_last_chk_ms != 0 && (now - s_last_chk_ms) < 1000ULL) {
        return s_alive;
    }
    s_last_chk_ms = now;
    char pbuf[32];
    int alive = 0;
    if (read_small_file("/run/xp3d_hotkeyd.pid", pbuf, sizeof(pbuf)) > 0) {
        int pid = atoi(pbuf);
        if (pid > 1 && kill((pid_t)pid, 0) == 0) {
            alive = 1;
        }
    }
    s_alive = alive;
    return alive;
}

int SDL_PollEvent(SDL_Event *event) {
    static int s_was_vt1 = 1;
    ensure_sdl_syms();
    if (!g_sdl.PollEvent) return 0;
    if (!event) return g_sdl.PollEvent(NULL);

    while (g_sdl.PollEvent(event)) {
        if (event->type == SDL_WINDOWEVENT && event->window.windowID != 0) {
            pthread_mutex_lock(&g_hud_mtx);
            if (g_main_window_id == 0) {
                g_main_window_id = event->window.windowID;
            }
            pthread_mutex_unlock(&g_hud_mtx);
        }

        if (event->type == SDL_KEYDOWN) {
            Uint16 mod = event->key.keysym.mod;
            if (g_sdl.GetModState) {
                mod |= (Uint16)g_sdl.GetModState();
            }
            if ((mod & KMOD_CTRL) && (mod & KMOD_ALT)) {
                int vt = ctrl_alt_vt_target(event);
                if (vt > 0) {
                    if (event->key.repeat == 0 && !xp_hotkeyd_alive()) {
                        if (is_f12_key_event(event)) xp_guard_hud_on_vt_chord();
                        xp_activate_vt(vt);
                    }
                    pthread_mutex_lock(&g_hud_mtx);
                    g_swallow_fn_sc = (int)event->key.keysym.scancode;
                    pthread_mutex_unlock(&g_hud_mtx);
                    continue;
                }
            } else if ((mod & (KMOD_CTRL | KMOD_ALT | KMOD_SHIFT)) == 0 && is_f10_key_event(event)) {
                if (event->key.repeat == 0 && !xp_hotkeyd_alive() && xp_is_vt1_active_uncached()) {
                    xp_activate_vt(2);
                }
                pthread_mutex_lock(&g_hud_mtx);
                g_swallow_f10_up = 1;
                pthread_mutex_unlock(&g_hud_mtx);
                continue;
            } else if ((mod & (KMOD_CTRL | KMOD_ALT)) == 0 && is_f12_key_event(event)) {
                if (event->key.repeat == 0 && xp_is_vt1_active_uncached()) {
                    if (xp_hotkeyd_alive()) {
                        pthread_mutex_lock(&g_hud_mtx);
                        xp_hud_refresh_state_locked(hud_now_ms(), 1);
                        pthread_mutex_unlock(&g_hud_mtx);
                    } else {
                        xp_hud_toggle_debounced();
                    }
                }
                pthread_mutex_lock(&g_hud_mtx);
                g_swallow_f12_up = 1;
                pthread_mutex_unlock(&g_hud_mtx);
                continue;
            }
        } else if (event->type == SDL_KEYUP) {
            int sc = (int)event->key.keysym.scancode;
            int swallow_vt_up = 0;
            pthread_mutex_lock(&g_hud_mtx);
            if (sc != 0 && g_swallow_fn_sc == sc) {
                g_swallow_fn_sc = 0;
                swallow_vt_up = 1;
            }
            pthread_mutex_unlock(&g_hud_mtx);
            if (swallow_vt_up) {
                continue;
            }

            if (is_f10_key_event(event)) {
                Uint16 mod = event->key.keysym.mod;
                if (g_sdl.GetModState) {
                    mod |= (Uint16)g_sdl.GetModState();
                }
                int swallow = 0;
                pthread_mutex_lock(&g_hud_mtx);
                if (g_swallow_f10_up || (mod & (KMOD_CTRL | KMOD_ALT | KMOD_SHIFT)) == 0) {
                    swallow = 1;
                    g_swallow_f10_up = 0;
                }
                pthread_mutex_unlock(&g_hud_mtx);
                if (swallow) {
                    continue;
                }
            }

            if (is_f12_key_event(event)) {
                Uint16 mod = event->key.keysym.mod;
                if (g_sdl.GetModState) {
                    mod |= (Uint16)g_sdl.GetModState();
                }
                int swallow = 0;
                pthread_mutex_lock(&g_hud_mtx);
                if (g_swallow_f12_up || (mod & (KMOD_CTRL | KMOD_ALT)) == 0) {
                    swallow = 1;
                    g_swallow_f12_up = 0;
                }
                pthread_mutex_unlock(&g_hud_mtx);
                if (swallow) {
                    continue;
                }
            }
        }

        return 1;
    }

    int vt1_post = xp_is_vt1_active();
    uint64_t now = hud_now_ms();
    int in_3d = 0;
    pthread_mutex_lock(&g_hud_mtx);
    in_3d = xp_is_3d_passthrough_locked(now);
    if (vt1_post && !s_was_vt1 && !in_3d && g_active_renderers > 0) {
        g_last_res_ms = 0;
        g_need_expose = 1;
    }
    pthread_mutex_unlock(&g_hud_mtx);
    s_was_vt1 = vt1_post;

    if (!vt1_post || in_3d) {
        return 0;
    }

    xp_poll_target_res_change();

    Uint32 expose_wid = 0;
    pthread_mutex_lock(&g_hud_mtx);
    xp_hud_refresh_state_locked(now, 0);
    if (!xp_is_3d_passthrough_locked(now) && g_active_renderers > 0 &&
        g_need_expose && g_main_window_id != 0) {
        expose_wid = g_main_window_id;
        g_need_expose = 0;
    }
    pthread_mutex_unlock(&g_hud_mtx);

    if (expose_wid != 0) {
        memset(event, 0, sizeof(*event));
        event->type            = SDL_WINDOWEVENT;
        event->window.type     = SDL_WINDOWEVENT;
        event->window.windowID = expose_wid;
        event->window.event    = SDL_WINDOWEVENT_EXPOSED;
        return 1;
    }

    return 0;
}
#endif /* XP3D_ENABLE_SDL_HUD */
