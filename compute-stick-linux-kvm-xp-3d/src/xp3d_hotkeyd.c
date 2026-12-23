/*
 * xp3d_hotkeyd.c
 *
 * Lightweight static musl C hotkey & QMP companion daemon for SDL2 KMSDRM mode.
 * Watches /dev/input/event* non-exclusively (no EVIOCGRAB) alongside QEMU SDL2:
 *
 *   - F12 (on active tty1)       : Toggle live 16px top status HUD bar (/run/xp_show_hud)
 *   - F10 (unmodified)           : Toggle tty1 (Windows XP) <-> tty2 (Hypervisor Root Shell)
 *   - Ctrl+Alt+F10 / Ctrl+Alt+F2 : Switch to tty2 Hypervisor Root Shell (chvt 2)
 *   - Ctrl+Alt+F3                : Switch to tty3 Hypervisor Root Shell (chvt 3)
 *   - Ctrl+Alt+F12 / Ctrl+Alt+F4 : Open the full-screen Wi-Fi/SSH setup menu (tty4)
 *   - Ctrl+Alt+F1                : Return to Windows XP 3D on tty1 (chvt 1)
 *   - Ctrl+Alt+M                 : Live toggle USB HID Tablet (1:1 desktop) <-> PS/2 Mouse (3D FPS mouselook!)
 *   - Ctrl+Alt+F11               : Clean ACPI powerdown of Windows XP (QMP system_powerdown)
 *   - Ctrl+Alt+Shift+F11         : Immediate QEMU quit (QMP quit)
 *
 * CLI helper modes (no nc -U dependency):
 *   xp3d_hotkeyd --qmp-powerdown [sock]
 *   xp3d_hotkeyd --qmp-quit [sock]
 *   xp3d_hotkeyd --qmp-cmd <json> [sock]
 *   xp3d_hotkeyd --set-mouse <tablet|ps2|toggle> [sock]
 *   xp3d_hotkeyd --restore-tty [/dev/tty1]
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MAX_EVDEV          64
#define XP_HUD_DEBOUNCE_MS 180ULL
#define XP_F10_DEBOUNCE_MS 250ULL
#define XP_HOTKEYD_PIDFILE "/run/xp3d_hotkeyd.pid"
#define XP_SHUTDOWN_FLAG   "/run/xp_shutdown_requested"
#define XP_MOUSE_MODE_PATH "/run/xp_mouse_mode"
#define XP_MOUSE_MODE_TMP  "/run/.xp_mouse_mode.tmp"
#define XP_SHOW_HUD_PATH   "/run/xp_show_hud"
#define XP_SHOW_HUD_TMP    "/run/.xp_show_hud.hkd.tmp"
#define XP_SHOW_HUD_LOCK   "/run/xp_show_hud.lock"

static void mark_shutdown_requested(void) {
    int fd = open(XP_SHUTDOWN_FLAG, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) {
        (void)write(fd, "1\n", 2);
        close(fd);
    }
}

static int restore_tty_text(const char *tty_path) {
    const char *candidates[3];
    int n = 0;
    if (tty_path && tty_path[0]) candidates[n++] = tty_path;
    candidates[n++] = "/dev/tty1";
    candidates[n++] = "/dev/tty0";

    int restored = 0;
    for (int i = 0; i < n; i++) {
        int fd = open(candidates[i], O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;

        struct vt_mode vtm;
        memset(&vtm, 0, sizeof(vtm));
        vtm.mode = VT_AUTO;
        (void)ioctl(fd, VT_SETMODE, &vtm);
        (void)ioctl(fd, KDSETMODE, (void *)(intptr_t)KD_TEXT);
        (void)ioctl(fd, KDSKBMODE, (void *)(intptr_t)K_XLATE);
        (void)write(fd, "\033[?25h\033[0m", 10);
        close(fd);
        restored = 1;
        break;
    }
    return restored ? 0 : 1;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int read_mouse_tag(int fallback_tablet) {
    int fd = open(XP_MOUSE_MODE_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fallback_tablet;
    char buf[32];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return fallback_tablet;
    buf[n] = '\0';
    for (ssize_t i = 0; i < n; i++) {
        if (buf[i] == '\r' || buf[i] == '\n' || buf[i] == ' ' || buf[i] == '\t') {
            buf[i] = '\0';
            break;
        }
    }
    if (strcasecmp(buf, "ps2") == 0 || strcasecmp(buf, "rel") == 0 || strcasecmp(buf, "relative") == 0) {
        return 0;
    }
    if (strcasecmp(buf, "tablet") == 0 || strcasecmp(buf, "tab") == 0 || strcasecmp(buf, "usb") == 0) {
        return 1;
    }
    return fallback_tablet;
}

static void write_mouse_tag(int is_tablet) {
    FILE *f = fopen(XP_MOUSE_MODE_TMP, "w");
    if (f) {
        fprintf(f, "%s\n", is_tablet ? "tablet" : "ps2");
        fclose(f);
        (void)rename(XP_MOUSE_MODE_TMP, XP_MOUSE_MODE_PATH);
    }
}

static int qmp_write_all(int fd, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)w;
    }
    return 0;
}

static int qmp_read_line(int fd, char *rxbuf, size_t *rxlen, size_t rxcap,
                         char *line_out, size_t line_sz, int timeout_ms) {
    uint64_t deadline = now_ms() + (uint64_t)timeout_ms;
    for (;;) {
        char *nl = memchr(rxbuf, '\n', *rxlen);
        if (nl) {
            size_t linelen = (size_t)(nl - rxbuf) + 1;
            size_t copylen = (linelen < line_sz) ? linelen : (line_sz - 1);
            memcpy(line_out, rxbuf, copylen);
            line_out[copylen] = '\0';
            size_t rem = *rxlen - linelen;
            if (rem > 0) memmove(rxbuf, nl + 1, rem);
            *rxlen = rem;
            return 0;
        }
        if (*rxlen + 1 >= rxcap) return -1;
        uint64_t cur = now_ms();
        if (cur >= deadline) return -1;
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, (int)(deadline - cur));
        if (pr <= 0) return -1;
        ssize_t n = read(fd, rxbuf + *rxlen, rxcap - 1 - *rxlen);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        *rxlen += (size_t)n;
    }
}

static int qmp_read_reply(int fd, char *rxbuf, size_t *rxlen, size_t rxcap,
                          char *reply_out, size_t reply_sz, int timeout_ms) {
    uint64_t deadline = now_ms() + (uint64_t)timeout_ms;
    for (;;) {
        uint64_t cur = now_ms();
        if (cur >= deadline) return -1;
        if (qmp_read_line(fd, rxbuf, rxlen, rxcap, reply_out, reply_sz, (int)(deadline - cur)) < 0) {
            return -1;
        }
        if (strstr(reply_out, "\"return\"") != NULL) return 0;
        if (strstr(reply_out, "\"error\"") != NULL)  return 1;
        /* Ignore asynchronous QMP {"event": ...} notifications and read next line */
    }
}

static int qmp_request(const char *sock_path, const char *json_cmd, char *reply_out, size_t reply_sz) {
    char local_reply[2048];
    if (!reply_out || reply_sz == 0) {
        reply_out = local_reply;
        reply_sz = sizeof(local_reply);
    }
    reply_out[0] = '\0';

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }

    char rxbuf[4096];
    size_t rxlen = 0;
    if (qmp_read_line(fd, rxbuf, &rxlen, sizeof(rxbuf), reply_out, reply_sz, 2500) < 0 ||
        strstr(reply_out, "\"QMP\"") == NULL) {
        close(fd);
        return -1;
    }

    const char *caps = "{\"execute\":\"qmp_capabilities\"}\n";
    if (qmp_write_all(fd, caps, strlen(caps)) < 0 ||
        qmp_read_reply(fd, rxbuf, &rxlen, sizeof(rxbuf), reply_out, reply_sz, 2500) != 0) {
        close(fd);
        return -1;
    }

    size_t cmd_len = strlen(json_cmd);
    if (qmp_write_all(fd, json_cmd, cmd_len) < 0) {
        close(fd);
        return -1;
    }
    if (cmd_len == 0 || json_cmd[cmd_len - 1] != '\n') {
        if (qmp_write_all(fd, "\n", 1) < 0) {
            close(fd);
            return -1;
        }
    }

    int rc = qmp_read_reply(fd, rxbuf, &rxlen, sizeof(rxbuf), reply_out, reply_sz, 3000);
    close(fd);
    return rc;
}

static int qmp_exec(const char *sock_path, const char *json_cmd) {
    return (qmp_request(sock_path, json_cmd, NULL, 0) == 0) ? 0 : -1;
}

static int set_mouse_mode_qmp(const char *sock_path, const char *mode_req,
                              char *applied_out, size_t applied_sz) {
    int want_tablet = 1;
    if (!mode_req || strcasecmp(mode_req, "toggle") == 0) {
        want_tablet = !read_mouse_tag(1);
    } else if (strcasecmp(mode_req, "tablet") == 0 || strcasecmp(mode_req, "tab") == 0 ||
               strcasecmp(mode_req, "usb") == 0 || strcasecmp(mode_req, "abs") == 0) {
        want_tablet = 1;
    } else if (strcasecmp(mode_req, "ps2") == 0 || strcasecmp(mode_req, "rel") == 0 ||
               strcasecmp(mode_req, "relative") == 0 || strcasecmp(mode_req, "fps") == 0) {
        want_tablet = 0;
    } else {
        return -1;
    }

    if (sock_path && sock_path[0] != '\0' && access(sock_path, F_OK) == 0) {
        char reply[1024];
        if (want_tablet) {
            int rc = qmp_request(
                sock_path,
                "{\"execute\":\"device_add\",\"arguments\":{\"driver\":\"usb-tablet\",\"id\":\"xp_tablet0\"}}",
                reply,
                sizeof(reply)
            );
            if (rc != 0 && strstr(reply, "Duplicate ID") == NULL) {
                return -1;
            }
        } else {
            int rc = qmp_request(
                sock_path,
                "{\"execute\":\"device_del\",\"arguments\":{\"id\":\"xp_tablet0\"}}",
                reply,
                sizeof(reply)
            );
            if (rc != 0 && strstr(reply, "DeviceNotFound") == NULL) {
                return -1;
            }
        }
    }

    write_mouse_tag(want_tablet);
    if (applied_out && applied_sz > 0) {
        snprintf(applied_out, applied_sz, "%s", want_tablet ? "tablet" : "ps2");
    }
    return 0;
}

static void activate_vt(int vt_num) {
    static const char *const ttys[] = {"/dev/tty0", "/dev/tty1", "/dev/console"};
    for (size_t i = 0; i < sizeof(ttys) / sizeof(ttys[0]); i++) {
        int fd = open(ttys[i], O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        int rc = ioctl(fd, VT_ACTIVATE, vt_num);
        close(fd);
        if (rc == 0) break;
    }
}

static int get_active_vt(void) {
    int fd = open("/dev/tty0", O_RDONLY | O_CLOEXEC);
    if (fd < 0) fd = open("/dev/tty1", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    struct vt_stat vts;
    int active = 1;
    if (ioctl(fd, VT_GETSTATE, &vts) == 0) {
        active = (int)vts.v_active;
    }
    close(fd);
    return active;
}

static int is_vt1_active(void) {
    return (get_active_vt() == 1);
}

static void write_hud_state_locked(int toggle_val) {
    uint64_t now = now_ms();
    int lfd = open(XP_SHOW_HUD_LOCK, O_CREAT | O_RDWR | O_CLOEXEC, 0666);
    if (lfd >= 0) {
        (void)flock(lfd, LOCK_EX);
    }

    int cur_val = 1;
    unsigned long long file_ms = 0ULL;
    int rfd = open(XP_SHOW_HUD_PATH, O_RDONLY | O_CLOEXEC);
    if (rfd >= 0) {
        char buf[64];
        ssize_t n = read(rfd, buf, sizeof(buf) - 1);
        close(rfd);
        if (n > 0) {
            buf[n] = '\0';
            int pv = 1;
            unsigned long long pms = 0ULL;
            int cnt = sscanf(buf, "%d %llu", &pv, &pms);
            if (cnt >= 1) cur_val = (pv != 0) ? 1 : 0;
            if (cnt >= 2) file_ms = pms;
        }
    }

    if (!toggle_val) {
        /* Preserve current visibility while stamping debounce timestamp so a concurrent
         * SDL VT-release modifier reset cannot misread Ctrl+Alt+F12 as bare F12. */
        int tfd = open(XP_SHOW_HUD_TMP, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
        if (tfd >= 0) {
            char out[64];
            int len = snprintf(out, sizeof(out), "%d %llu\n", cur_val, (unsigned long long)now);
            if (len > 0) (void)write(tfd, out, (size_t)len);
            close(tfd);
            (void)rename(XP_SHOW_HUD_TMP, XP_SHOW_HUD_PATH);
        }
    } else if (!(file_ms != 0ULL && now >= (uint64_t)file_ms &&
                 (now - (uint64_t)file_ms) < XP_HUD_DEBOUNCE_MS)) {
        int new_val = !cur_val;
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
}

static void toggle_hud_debounced(void) {
    write_hud_state_locked(1);
}

static void guard_hud_on_vt_chord(void) {
    write_hud_state_locked(0);
}

struct ev_slot {
    int fd;
    char name[64];
};

static int scan_evdevs(struct ev_slot *slots, int count) {
    DIR *d = opendir("/dev/input");
    if (!d) return count;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        int already = 0;
        for (int i = 0; i < count; i++) {
            if (strcmp(slots[i].name, de->d_name) == 0) {
                already = 1;
                break;
            }
        }
        if (already || count >= MAX_EVDEV) continue;

        char path[128];
        snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            slots[count].fd = fd;
            snprintf(slots[count].name, sizeof(slots[count].name), "%s", de->d_name);
            count++;
        }
    }
    closedir(d);
    return count;
}

int main(int argc, char **argv) {
    if (argc > 1 && strncmp(argv[1], "--", 2) == 0) {
        if (strcmp(argv[1], "--qmp-powerdown") == 0) {
            const char *sock = (argc > 2) ? argv[2] : "/run/qmp.sock";
            char reply[2048];
            mark_shutdown_requested();
            int rc = qmp_request(sock, "{\"execute\":\"system_powerdown\"}", reply, sizeof(reply));
            if (reply[0]) fprintf(stdout, "%s", reply);
            return (rc == 0) ? 0 : 1;
        }
        if (strcmp(argv[1], "--qmp-quit") == 0) {
            const char *sock = (argc > 2) ? argv[2] : "/run/qmp.sock";
            char reply[2048];
            mark_shutdown_requested();
            int rc = qmp_request(sock, "{\"execute\":\"quit\"}", reply, sizeof(reply));
            if (reply[0]) fprintf(stdout, "%s", reply);
            return (rc == 0) ? 0 : 1;
        }
        if (strcmp(argv[1], "--qmp-cmd") == 0 && argc > 2) {
            const char *cmd = argv[2];
            const char *sock = (argc > 3) ? argv[3] : "/run/qmp.sock";
            char reply[4096];
            int rc = qmp_request(sock, cmd, reply, sizeof(reply));
            if (reply[0]) fprintf(stdout, "%s", reply);
            return (rc == 0) ? 0 : 1;
        }
        if (strcmp(argv[1], "--set-mouse") == 0 && argc > 2) {
            const char *mode_req = argv[2];
            const char *sock = (argc > 3) ? argv[3] : "/run/qmp.sock";
            char applied[16];
            if (set_mouse_mode_qmp(sock, mode_req, applied, sizeof(applied)) != 0) {
                fprintf(stderr, "ERROR: Failed to switch mouse mode to '%s'\n", mode_req);
                return 1;
            }
            fprintf(stdout, "MOUSE=%s\n", applied);
            return 0;
        }
        if (strcmp(argv[1], "--restore-tty") == 0) {
            const char *tty = (argc > 2) ? argv[2] : "/dev/tty1";
            return restore_tty_text(tty);
        }
        fprintf(stderr,
                "Usage:\n"
                "  %s [qmp_sock] [tablet|ps2]\n"
                "  %s --qmp-powerdown [qmp_sock]\n"
                "  %s --qmp-quit [qmp_sock]\n"
                "  %s --qmp-cmd '<json>' [qmp_sock]\n"
                "  %s --set-mouse <tablet|ps2|toggle> [qmp_sock]\n"
                "  %s --restore-tty [/dev/tty1]\n",
                argv[0], argv[0], argv[0], argv[0], argv[0], argv[0]);
        return 1;
    }

    const char *qmp_sock = (argc > 1) ? argv[1] : "/run/qmp.sock";
    int tablet_on = (argc > 2 && strcasecmp(argv[2], "ps2") == 0) ? 0 : 1;
    FILE *pf = fopen(XP_HOTKEYD_PIDFILE, "w");
    if (pf) {
        fprintf(pf, "%d\n", (int)getpid());
        fclose(pf);
    }
    write_mouse_tag(tablet_on);

    struct ev_slot slots[MAX_EVDEV];
    int nslots = 0;
    uint64_t last_scan = 0;
    uint64_t last_f10_ms = 0;

    int ctrl_down = 0, alt_down = 0, shift_down = 0;

    for (;;) {
        uint64_t t = now_ms();
        if (t - last_scan >= 2000ULL || nslots == 0) {
            nslots = scan_evdevs(slots, nslots);
            last_scan = t;
        }

        if (nslots == 0) {
            usleep(250000);
            continue;
        }

        struct pollfd pfds[MAX_EVDEV];
        for (int i = 0; i < nslots; i++) {
            pfds[i].fd = slots[i].fd;
            pfds[i].events = POLLIN;
            pfds[i].revents = 0;
        }

        int pr = poll(pfds, (nfds_t)nslots, 1000);
        if (pr <= 0) continue;

        for (int i = 0; i < nslots; i++) {
            if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                close(slots[i].fd);
                slots[i] = slots[nslots - 1];
                nslots--;
                i--;
                continue;
            }
            if (!(pfds[i].revents & POLLIN)) continue;

            struct input_event ev[32];
            ssize_t rd = read(slots[i].fd, ev, sizeof(ev));
            if (rd < (ssize_t)sizeof(struct input_event)) continue;

            int nev = (int)(rd / (ssize_t)sizeof(struct input_event));
            for (int e = 0; e < nev; e++) {
                if (ev[e].type != EV_KEY) continue;
                int down = (ev[e].value != 0);
                uint16_t code = ev[e].code;

                if (code == KEY_LEFTCTRL  || code == KEY_RIGHTCTRL)  ctrl_down  = down;
                if (code == KEY_LEFTALT   || code == KEY_RIGHTALT)   alt_down   = down;
                if (code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT) shift_down = down;

                if (ev[e].value != 1) continue; /* Only trigger on initial key-press */

                if (ctrl_down && alt_down) {
                    if (code == KEY_F10 || code == KEY_F2) {
                        ctrl_down = alt_down = shift_down = 0;
                        activate_vt(2);
                    } else if (code == KEY_F12 || code == KEY_F4) {
                        ctrl_down = alt_down = shift_down = 0;
                        if (code == KEY_F12) guard_hud_on_vt_chord();
                        activate_vt(4);
                    } else if (code == KEY_F3) {
                        ctrl_down = alt_down = shift_down = 0;
                        activate_vt(3);
                    } else if (code == KEY_F1) {
                        ctrl_down = alt_down = shift_down = 0;
                        activate_vt(1);
                    } else if (code == KEY_M) {
                        (void)set_mouse_mode_qmp(qmp_sock, "toggle", NULL, 0);
                    } else if (code == KEY_F11) {
                        mark_shutdown_requested();
                        if (shift_down) {
                            (void)qmp_exec(qmp_sock, "{\"execute\":\"quit\"}");
                        } else {
                            (void)qmp_exec(qmp_sock, "{\"execute\":\"system_powerdown\"}");
                        }
                    }
                } else if (!ctrl_down && !alt_down && !shift_down && code == KEY_F10) {
                    uint64_t ev_ms = now_ms();
                    if (last_f10_ms == 0 || (ev_ms - last_f10_ms) >= XP_F10_DEBOUNCE_MS) {
                        int cur_vt = get_active_vt();
                        if (cur_vt == 1) {
                            last_f10_ms = ev_ms;
                            activate_vt(2);
                        } else if (cur_vt == 2) {
                            last_f10_ms = ev_ms;
                            activate_vt(1);
                        }
                    }
                } else if (!ctrl_down && !alt_down && code == KEY_F12) {
                    if (is_vt1_active()) {
                        toggle_hud_debounced();
                    }
                }
            }
        }
    }
}
