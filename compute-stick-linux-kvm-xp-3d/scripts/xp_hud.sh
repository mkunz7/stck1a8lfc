#!/bin/sh
# ==============================================================================
# xp_hud.sh (/usr/bin/xp_hud.sh) - XpLinux-3D interactive Wi-Fi / SSH / eMMC menu
#
# Runs permanently on tty4 (getty -l). While F12 toggles the live 16px on-screen
# top status HUD bar directly inside Windows XP (both 2D desktop & 3D games),
# Ctrl+Alt+F12 (or Ctrl+Alt+F4) opens this interactive setup menu on tty4, and
# Ctrl+Alt+F1 (or pressing X) returns to Windows XP. XP keeps running.
# ==============================================================================
export PATH=/sbin:/usr/sbin:/bin:/usr/bin
export TERM=linux

cfg_files() {
    for b in /mnt/esp /mnt/usb; do
        [ -d "$b" ] || continue
        f=$(find "$b" -maxdepth 1 -iname "wifi.txt" 2>/dev/null | head -n 1)
        [ -n "$f" ] && [ -f "$f" ] && echo "$f"
    done
}

get_cfg() {
    for f in $(cfg_files); do
        v=$(sed -n "s/^[[:space:]]*$1=\(.*\)/\1/p" "$f" | tr -d '\r' | head -n 1)
        if [ -n "$v" ]; then
            echo "$v"
            return 0
        fi
    done
    return 0
}

# set_cfg KEY VALUE : rewrite KEY= in every wifi.txt copy (ESP + data), append if missing
set_cfg() {
    key="$1"
    val="$2"
    files=$(cfg_files)
    if [ -z "$files" ]; then
        base=/mnt/esp
        mountpoint -q /mnt/esp 2>/dev/null || base=/mnt/usb
        : > "$base/wifi.txt"
        files="$base/wifi.txt"
    fi
    for f in $files; do
        KEY="$key" VAL="$val" awk '
            BEGIN { k = ENVIRON["KEY"]; v = ENVIRON["VAL"]; done = 0 }
            {
                line = $0
                sub(/\r$/, "", line)
                if (index(line, k "=") == 1 || line ~ "^[ \t]+" k "=") {
                    if (!done) { print k "=" v; done = 1 }
                } else {
                    print line
                }
            }
            END { if (!done) print k "=" v }
        ' "$f" > /run/wifi_cfg.new && cat /run/wifi_cfg.new > "$f"
        rm -f /run/wifi_cfg.new
    done
    sync
}

wiface() {
    for i in $(ls /sys/class/net 2>/dev/null); do
        if [ -d "/sys/class/net/$i/wireless" ]; then
            echo "$i"
            return 0
        fi
    done
    return 0
}

ipof() {
    ip -4 addr show dev "$1" 2>/dev/null | sed -n 's/.*inet \([0-9.]*\).*/\1/p' | head -n 1
}

drm_mode_files() {
    kcard=$(cat /run/xp_kms_card 2>/dev/null | tr -d '\r\n ')
    found_any=0
    if [ -n "$kcard" ]; then
        for st in /sys/class/drm/${kcard}-*/status; do
            [ -r "$st" ] || continue
            if [ "$(cat "$st" 2>/dev/null)" = "connected" ]; then
                mf="${st%/status}/modes"
                if [ -s "$mf" ]; then
                    echo "$mf"
                    found_any=1
                fi
            fi
        done
    fi
    if [ "$found_any" -eq 0 ]; then
        for st in /sys/class/drm/card[0-9]*-*/status; do
            [ -r "$st" ] || continue
            if [ "$(cat "$st" 2>/dev/null)" = "connected" ]; then
                mf="${st%/status}/modes"
                if [ -s "$mf" ]; then
                    echo "$mf"
                    found_any=1
                fi
            fi
        done
    fi
    if [ "$found_any" -eq 0 ]; then
        for mf in /sys/class/drm/card[0-9]*-*/modes; do
            [ -s "$mf" ] && echo "$mf"
        done
    fi
}

preferred_drm_mode() {
    for mf in $(drm_mode_files); do
        pm=$(grep -E '^[0-9]+x[0-9]+$' "$mf" 2>/dev/null | head -n 1)
        if [ -n "$pm" ]; then
            echo "$pm"
            return 0
        fi
    done
    return 0
}

# list_drm_modes : prints unique supported WxH modes sorted largest-to-smallest
list_drm_modes() {
    mfiles=$(drm_mode_files)
    if [ -n "$mfiles" ]; then
        cat $mfiles 2>/dev/null | awk -F'x' '
            /^[0-9]+x[0-9]+$/ {
                w = $1 + 0; h = $2 + 0
                if (w >= 320 && h >= 200 && !seen[$0]++) {
                    printf "%010d\t%dx%d\n", (w * 10000 + h), w, h
                }
            }
        ' | sort -rn | cut -f2
    else
        for fb_m in 1920x1080 1366x768 1280x800 1280x720 1024x768 800x600 640x480; do
            echo "$fb_m"
        done
    fi
}

normalize_video_mode() {
    raw=$(printf '%s' "$1" | tr 'A-Z' 'a-z' | tr -d ' \t\r\n')
    case "$raw" in
        auto|native|preferred)
            echo "auto"
            return 0
            ;;
        [0-9]*x[0-9]*)
            w="${raw%%x*}"
            h="${raw#*x}"
            case "$w$h" in
                *[!0-9]*) return 1 ;;
            esac
            if [ "$w" -ge 320 ] && [ "$w" -le 7680 ] && [ "$h" -ge 200 ] && [ "$h" -le 4320 ]; then
                echo "${w}x${h}"
                return 0
            fi
            ;;
    esac
    return 1
}

apply_video_mode() {
    norm=$(normalize_video_mode "$1") || return 1
    set_cfg VIDEO_MODE "$norm"
    printf '%s\n' "$norm" > /run/.xp_target_res.tmp
    mv -f /run/.xp_target_res.tmp /run/xp_target_res
    echo "$norm"
    return 0
}

normalize_mouse_mode() {
    m_raw=$(printf '%s' "$1" | tr '[:upper:]' '[:lower:]' | tr -d ' \t\r\n')
    case "$m_raw" in
        toggle|t) echo "toggle"; return 0 ;;
        tablet|tab|usb|abs|1) echo "tablet"; return 0 ;;
        ps2|rel|relative|fps|2) echo "ps2"; return 0 ;;
        *) return 1 ;;
    esac
}

apply_mouse_mode() {
    req=$(normalize_mouse_mode "$1") || return 1
    cur_m=$(cat /run/xp_mouse_mode 2>/dev/null | tr '[:upper:]' '[:lower:]' | tr -d ' \t\r\n')
    [ "$cur_m" = "ps2" ] || cur_m="tablet"
    if [ "$req" = "toggle" ]; then
        if [ "$cur_m" = "tablet" ]; then
            target_m="ps2"
        else
            target_m="tablet"
        fi
    else
        target_m="$req"
    fi

    if [ -x /usr/bin/xp3d_hotkeyd ] && [ -S /run/qmp.sock ]; then
        out_line=$(/usr/bin/xp3d_hotkeyd --set-mouse "$target_m" /run/qmp.sock 2>/dev/null) || return 1
        applied_m=${out_line#MOUSE=}
        applied_m=$(printf '%s' "$applied_m" | tr -d ' \t\r\n')
        [ -n "$applied_m" ] && target_m="$applied_m"
    else
        printf '%s\n' "$target_m" > /run/.xp_mouse_mode.tmp
        mv -f /run/.xp_mouse_mode.tmp /run/xp_mouse_mode
    fi

    set_cfg MOUSE "$target_m"
    echo "$target_m"
    return 0
}

# scan_wifi IFACE : prints "<abs-dBm><TAB><ssid>" strongest first, unique, max 15 lines
scan_wifi() {
    iw dev "$1" scan 2>/dev/null | awk '
        /^BSS /   { if (ssid != "") print int(-sig) "\t" ssid; sig = -100; ssid = "" }
        /signal:/ { sig = $2 }
        /SSID:/   { sub(/^[ \t]*SSID: /, ""); ssid = $0 }
        END       { if (ssid != "") print int(-sig) "\t" ssid }
    ' | sort -n | awk -F'\t' '$2 != "" && $2 !~ /\\x00/ && !seen[$2]++' | head -n 15
}

p() { printf '%s\033[K\n' "$*"; }

pause() {
    printf '\n  Press Enter to continue...'
    read -r _x
}

active_vt_is_hud() {
    [ "$(cat /sys/class/tty/tty0/active 2>/dev/null)" = "tty4" ]
}

draw() {
    W=$(wiface)
    SSID_CFG=$(get_cfg SSID)
    SSHPW=$(get_cfg SSH_PASS)
    [ -n "$SSHPW" ] || SSHPW="xp"
    WSTATE="no Wi-Fi adapter detected"
    if [ -n "$W" ]; then
        WIP=$(ipof "$W")
        LINK=$(iw dev "$W" link 2>/dev/null | sed -n 's/^[[:space:]]*SSID: //p;s/^[[:space:]]*signal: /  signal /p' | tr '\n' ' ')
        if [ -n "$WIP" ]; then
            WSTATE="connected  $WIP  $LINK"
        elif [ -n "$SSID_CFG" ]; then
            WSTATE="connecting to '$SSID_CFG' ..."
        else
            WSTATE="adapter $W ready - no network configured"
        fi
    fi
    IPS=""
    for i in $(ls /sys/class/net 2>/dev/null); do
        [ "$i" = "lo" ] && continue
        a=$(ipof "$i")
        [ -n "$a" ] && IPS="$IPS $i=$a"
    done
    SSHST="NOT running"
    pidof dropbear >/dev/null 2>&1 && SSHST="running"
    KVM="software (TCG)"
    [ -c /dev/kvm ] && KVM="KVM + EPT"
    IMG=$(find /mnt/usb -maxdepth 1 -iname winxp.img 2>/dev/null | head -n 1)
    IMGSZ="-"
    [ -n "$IMG" ] && IMGSZ=$(ls -lh "$IMG" 2>/dev/null | awk '{print $5}')
    FREE=$(df -h /mnt/usb 2>/dev/null | awk 'NR==2 {print $4 " free of " $2}')
    MEM=$(free -m 2>/dev/null | awk '/^Mem:/ {printf "%d/%d MiB", $3, $2}')
    VCFG=$(get_cfg VIDEO_MODE)
    [ -n "$VCFG" ] || VCFG="auto"
    VACT=$(cat /run/xp_active_res 2>/dev/null | tr -d '\r\n ')
    VPREF=$(preferred_drm_mode)
    VDISP="${VACT:-auto} active  (config: VIDEO_MODE=${VCFG}${VPREF:+, monitor native: $VPREF})"

    printf '\033[H'
    p "============================================================================"
    p "   XpLinux-3D HUD  -  Intel Compute Stick STCK1A8LFC   $(date '+%H:%M:%S')"
    p "============================================================================"
    p ""
    p "   Windows XP    : $KVM, $(cat /run/xp_ram_mb 2>/dev/null || echo ?) MiB guest RAM, video $(cat /run/xp_video_mode 2>/dev/null || echo ?)"
    p "   Linux display : $VDISP"
    p "   Mouse mode    : $(cat /run/xp_mouse_mode 2>/dev/null || echo tablet)   (Ctrl+Alt+M toggles tablet <-> FPS mouselook)"
    p "   Host memory   : $MEM"
    p "   XP disk       : ${IMGSZ}  winxp.img   |   volume: ${FREE:-unknown}"
    p ""
    p "   Wi-Fi         : $WSTATE"
    p "   Addresses     :${IPS:- none yet}"
    p "   SSH (dropbear): $SSHST   ->   ssh root@<ip>   password: $SSHPW"
    p ""
    p "   [W] Wi-Fi setup (scan + enter password)      [F] Forget Wi-Fi"
    p "   [R] Display resolution (Linux HDMI output)   [M] Switch mouse (Tablet/PS2)"
    p "   [E] Install / update internal 8 GB eMMC      [C] Clean / wipe 8 GB eMMC"
    p "   [P] Change SSH / root password               [S] Root shell on this screen"
    p "   [X] Back to Windows XP (Ctrl+Alt+F1)         [O] Shut down XP + power off"
    p ""
    printf '\033[J'
}

wifi_setup() {
    W=$(wiface)
    printf '\033[2J\033[H\033[?25h'
    if [ -z "$W" ]; then
        p "  No Wi-Fi adapter found (r8723bs not loaded?). Plug in a USB Wi-Fi/Ethernet adapter."
        pause
        return
    fi
    rfkill unblock all 2>/dev/null
    ifconfig "$W" up 2>/dev/null
    while true; do
        printf '\033[2J\033[H'
        p "  Scanning for Wi-Fi networks on $W ..."
        n=0
        while [ "$n" -lt 3 ]; do
            scan_wifi "$W" > /run/wifi_scan.txt
            [ -s /run/wifi_scan.txt ] && break
            n=$((n + 1))
            sleep 2
        done
        printf '\033[2J\033[H'
        p "  Available Wi-Fi networks:"
        p ""
        if [ -s /run/wifi_scan.txt ]; then
            awk -F'\t' '{ printf "   %2d)  -%-3d dBm   %s\n", NR, $1, $2 }' /run/wifi_scan.txt
        else
            p "   (none found - move closer to the router, or use M to type the name)"
        fi
        p ""
        printf '  Number to connect, [M] type SSID manually, [R] rescan, Enter = cancel: '
        read -r CH
        case "$CH" in
            "") return ;;
            [Rr]) continue ;;
            [Mm])
                printf '  SSID: '
                read -r NEW_SSID
                ;;
            *[!0-9]*) continue ;;
            *) NEW_SSID=$(sed -n "${CH}p" /run/wifi_scan.txt | cut -f2-) ;;
        esac
        [ -n "$NEW_SSID" ] || continue
        break
    done
    printf '  Password for "%s" (empty = open network): ' "$NEW_SSID"
    stty -echo 2>/dev/null
    read -r NEW_PSK
    stty echo 2>/dev/null
    printf '\n'
    case "$NEW_PSK" in
        *\"*|*\\*)
            p "  [!] Quotes and backslashes are not supported in the password."
            pause
            return
            ;;
    esac
    if [ -n "$NEW_PSK" ] && { [ "${#NEW_PSK}" -lt 8 ] || [ "${#NEW_PSK}" -gt 63 ]; }; then
        p "  [!] WPA passwords must be 8-63 characters."
        pause
        return
    fi
    case "$NEW_SSID" in
        *\"*|*\\*)
            p "  [!] Quotes and backslashes are not supported in the SSID."
            pause
            return
            ;;
    esac
    set_cfg SSID "$NEW_SSID"
    set_cfg PSK "$NEW_PSK"
    touch /run/wifi_reload
    p "  Saved to wifi.txt. Connecting to '$NEW_SSID' ..."
    t=0
    while [ "$t" -lt 30 ]; do
        WIP=$(ipof "$W")
        if [ -n "$WIP" ]; then
            p "  [OK] Connected: $W = $WIP"
            pause
            return
        fi
        printf '.'
        sleep 1
        t=$((t + 1))
    done
    printf '\n'
    p "  [!] No IP address yet. Check the password; wpa_supplicant log: /run/wpa.log"
    tail -n 5 /run/wpa.log 2>/dev/null
    pause
}

forget_wifi() {
    set_cfg SSID ""
    set_cfg PSK ""
    touch /run/wifi_reload
}

change_ssh_pw() {
    printf '\033[2J\033[H\033[?25h'
    printf '  New SSH / root password (empty = cancel): '
    stty -echo 2>/dev/null
    read -r NEWPW
    stty echo 2>/dev/null
    printf '\n'
    [ -n "$NEWPW" ] || return
    set_cfg SSH_PASS "$NEWPW"
    echo "root:$NEWPW" | chpasswd 2>/dev/null
    p "  [OK] Password updated (applies to new SSH logins immediately)."
    pause
}

resolution_setup() {
    while true; do
        printf '\033[2J\033[H\033[?25h'
        VCFG=$(get_cfg VIDEO_MODE)
        [ -n "$VCFG" ] || VCFG="auto"
        VACT=$(cat /run/xp_active_res 2>/dev/null | tr -d '\r\n ')
        VPREF=$(preferred_drm_mode)

        p "============================================================================"
        p "   Linux HDMI / KMS Display Resolution  (applies live + saved to wifi.txt)"
        p "============================================================================"
        p "   Matching Linux output resolution to Windows XP / game resolution (for"
        p "   example 1280x720 or 1920x1080) avoids fractional pixel stretching and"
        p "   lets your monitor scale cleanly while boosting 3D frame rates at 720p."
        p "   (Applies live on the 2D desktop; deferred if a 3D game is active.)"
        p ""
        p "   Active output : ${VACT:-unknown}   |   Saved config : VIDEO_MODE=$VCFG"
        p ""

        : > /run/drm_modes_menu.txt
        echo "auto" >> /run/drm_modes_menu.txt
        list_drm_modes >> /run/drm_modes_menu.txt

        idx=0
        while IFS= read -r m; do
            [ -n "$m" ] || continue
            idx=$((idx + 1))
            tags=""
            [ "$m" = "$VCFG" ] && tags="${tags} [saved]"
            [ -n "$VACT" ] && [ "$m" = "$VACT" ] && tags="${tags} [active]"
            if [ "$m" = "auto" ]; then
                p "$(printf '   %2d)  %-12s Monitor native preferred EDID mode (%s)%s' "$idx" "auto" "${VPREF:-auto}" "$tags")"
            elif [ "$m" = "$VPREF" ]; then
                p "$(printf '   %2d)  %-12s (Monitor native)%s' "$idx" "$m" "$tags")"
            elif [ "$m" = "1280x720" ]; then
                p "$(printf '   %2d)  %-12s (720p 16:9 - fast 3D & crisp scaling)%s' "$idx" "$m" "$tags")"
            else
                p "$(printf '   %2d)  %-12s%s' "$idx" "$m" "$tags")"
            fi
        done < /run/drm_modes_menu.txt

        p ""
        printf '  Choose number (1-%d), type WxH or auto, Enter = cancel: ' "$idx"
        read -r RCH
        [ -n "$RCH" ] || return

        PICKED=""
        case "$RCH" in
            *[!0-9]*)
                PICKED="$RCH"
                ;;
            *)
                if [ "$RCH" -ge 1 ] && [ "$RCH" -le "$idx" ]; then
                    PICKED=$(sed -n "${RCH}p" /run/drm_modes_menu.txt)
                fi
                ;;
        esac

        APPLIED=$(apply_video_mode "$PICKED") || {
            p "  [!] Invalid resolution '$RCH' (use a menu number, WxH like 1280x720, or auto)."
            pause
            continue
        }

        p ""
        p "  [OK] Saved VIDEO_MODE=$APPLIED to wifi.txt and signaled live KMS switch!"
        printf '  Press Enter for menu, or type X + Enter to switch back to Windows XP now: '
        read -r AFTER_R
        case "$AFTER_R" in
            [XxQq]) chvt 1 ;;
        esac
        return
    done
}

mouse_setup() {
    while true; do
        printf '\033[2J\033[H\033[?25h'
        MCFG=$(get_cfg MOUSE)
        [ -n "$MCFG" ] || MCFG="tablet"
        MACT=$(cat /run/xp_mouse_mode 2>/dev/null | tr -d '\r\n ')
        [ -n "$MACT" ] || MACT="$MCFG"
        MARK_TAB="   "; [ "$MACT" = "tablet" ] && MARK_TAB=" * "
        MARK_PS2="   "; [ "$MACT" = "ps2" ] && MARK_PS2=" * "

        p "============================================================================"
        p "   Mouse Input Mode (Live QEMU USB Tablet <-> PS/2 Mouselook)"
        p "============================================================================"
        p ""
        p "   Active mode : $MACT   (saved config: MOUSE=$MCFG)"
        p "   Tip: You can also press Ctrl+Alt+M anytime inside Windows XP!"
        p ""
        p "  ${MARK_TAB}1) tablet  - 1:1 Absolute USB HID Tablet (best for XP desktop & point-and-click)"
        p "  ${MARK_PS2}2) ps2     - Relative PS/2 Mouse (required for 360 mouselook in 3D FPS games)"
        p "     T) Toggle immediately ($MACT -> $([ "$MACT" = "tablet" ] && echo ps2 || echo tablet))"
        p ""
        printf '  Select 1, 2, T to toggle (Enter = cancel): '
        read -r MCH
        [ -z "$MCH" ] && return

        NEW_M=$(apply_mouse_mode "$MCH") || {
            p ""
            p "  [!] Invalid choice '$MCH'. Enter 1 (tablet), 2 (ps2), or T (toggle)."
            pause
            continue
        }

        p ""
        p "  [OK] Active mouse mode: $NEW_M (applied live via QMP + saved MOUSE=$NEW_M to wifi.txt)"
        printf '\n  Press Enter for menu, or type X + Enter to switch back to Windows XP now: '
        read -r AFTER_M
        case "$AFTER_M" in
            [XxQq]) chvt 1 ;;
        esac
        return
    done
}

poweroff_stick() {
    printf '\033[2J\033[H\033[?25h'
    p "============================================================================"
    p "   Shut Down Windows XP & Power Off"
    p "============================================================================"
    p ""
    printf '  Shut down Windows XP cleanly and power off the stick? [y/N]: '
    read -r A
    case "$A" in
        [Yy]|[Yy][Ee][Ss]) ;;
        *) return ;;
    esac

    rm -f /run/emmc_install_active /run/emmc_install_hold 2>/dev/null || true
    echo "1" > /run/xp_shutdown_requested 2>/dev/null || true

    if pidof qemu-system-i386 >/dev/null 2>&1; then
        p ""
        p "  [*] Sending ACPI shutdown signal (QMP system_powerdown) to Windows XP..."
        if [ -x /usr/bin/xp3d_hotkeyd ] && [ -S /run/qmp.sock ]; then
            /usr/bin/xp3d_hotkeyd --qmp-powerdown /run/qmp.sock >/dev/null 2>&1 || true
        fi

        SHUT_SECS="${XP_SHUTDOWN_WAIT:-25}"
        TICKS=$((SHUT_SECS * 2))
        i=0
        while [ "$i" -lt "$TICKS" ]; do
            pidof qemu-system-i386 >/dev/null 2>&1 || break
            sleep 0.5
            i=$((i + 1))
        done

        if pidof qemu-system-i386 >/dev/null 2>&1; then
            p "  [*] Windows XP did not power off within ${SHUT_SECS}s; closing QEMU cleanly..."
            if [ -x /usr/bin/xp3d_hotkeyd ] && [ -S /run/qmp.sock ]; then
                /usr/bin/xp3d_hotkeyd --qmp-quit /run/qmp.sock >/dev/null 2>&1 || true
            fi
            for _q in 1 2 3 4 5 6 7 8 9 10; do
                pidof qemu-system-i386 >/dev/null 2>&1 || break
                sleep 0.5
            done
            if pidof qemu-system-i386 >/dev/null 2>&1; then
                killall qemu-system-i386 2>/dev/null || true
                sleep 1
            fi
        fi
    fi

    p "  [*] Flushing disks and powering off..."
    sync
    # Give init_stage2.sh a brief moment to run its own clean unmount + poweroff -f,
    # then force a clean remount-ro + poweroff -f directly so [O] never hangs!
    sleep 2
    swapoff -a 2>/dev/null || true
    sync
    mount -o remount,ro /mnt/esp 2>/dev/null || true
    mount -o remount,ro /mnt/usb 2>/dev/null || true
    exec poweroff -f
}

main() {
    printf '\033[2J'
    while true; do
        if ! active_vt_is_hud; then
            sleep 1
            continue
        fi
        printf '\033[?25l'
        draw
        K=""
        read -r -t 2 -n 1 K
        case "$K" in
            [Ww]) wifi_setup; printf '\033[2J' ;;
            [Ff]) forget_wifi ;;
            [Rr]) resolution_setup; printf '\033[2J' ;;
            [Mm]) mouse_setup; printf '\033[2J' ;;
            [Pp]) change_ssh_pw; printf '\033[2J' ;;
            [Ss]) printf '\033[2J\033[H\033[?25h'; /bin/sh -l; printf '\033[2J' ;;
            [Ee])
                printf '\033[2J\033[H\033[?25h'
                /usr/bin/install-to-emmc
                pause
                printf '\033[2J'
                ;;
            [Cc])
                printf '\033[2J\033[H\033[?25h'
                /usr/bin/clean-emmc
                pause
                printf '\033[2J'
                ;;
            [Oo]) poweroff_stick; printf '\033[2J' ;;
            [XxQq]) chvt 1; printf '\033[2J' ;;
        esac
    done
}

if [ "$1" = "--list-modes" ]; then
    echo "auto"
    list_drm_modes
    exit 0
elif [ "$1" = "--set-resolution" ] && [ -n "$2" ]; then
    OUT_M=$(apply_video_mode "$2") || {
        echo "ERROR: Invalid resolution '$2' (expected auto or WxH, e.g. 1280x720)" >&2
        exit 1
    }
    echo "VIDEO_MODE=$OUT_M"
    exit 0
elif [ "$1" = "--set-mouse" ] && [ -n "$2" ]; then
    OUT_MOUSE=$(apply_mouse_mode "$2") || {
        echo "ERROR: Invalid mouse mode '$2' (expected tablet, ps2, or toggle)" >&2
        exit 1
    }
    echo "MOUSE=$OUT_MOUSE"
    exit 0
elif [ "$1" = "--poweroff" ]; then
    printf 'yes\n' | poweroff_stick
    exit 0
fi

if [ -z "$XP_HUD_SOURCE_ONLY" ]; then
    main
fi
