#!/usr/bin/env bash
# ==============================================================================
# build_all.sh — Build All Binaries for compute-stick-linux-kvm-xp (XpLinux)
#
# Builds:
#   1. build/BOOTX64.EFI   (6.5 KB PE32+ UEFI Dual-Boot Selector from src/boot_chooser.c)
#   2. build/xp_fb_viewer  (66 KB static musl C Direct-/dev/fb0 + QMP/RFB + evdev console)
#   3. build/XPLINUX.EFI   (15 MB Unified EFI-Stub Linux Kernel + zstd-19 Stage-1 initramfs)
#   4. build/xplinux.sqfs  (34 MB XZ+BCJ Stage-2 SquashFS: KVM, RTL8723BS, LPE Audio, QEMU)
#
# Usage:
#   ./build_all.sh                         # Auto-detects local Linux root, Docker, or $LINUX_BUILD_HOST
#   ./build_all.sh --docker                # Build Linux artifacts inside Docker/OrbStack (macOS/Linux, zero root)
#   ./build_all.sh --remote root@HOST      # Build Linux artifacts on a remote x86_64 Linux box over SSH
#   ./build_all.sh --local                 # Build Linux artifacts natively on x86_64 Linux (requires root for chroot)
#   ./build_all.sh --efi-only              # Only rebuild build/BOOTX64.EFI (UEFI Dual-Boot Selector)
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export PATH="/opt/homebrew/bin:/opt/homebrew/opt/llvm/bin:/usr/local/bin:$PATH"

cd "$SCRIPT_DIR"

MODE="auto"
REMOTE_HOST="${LINUX_BUILD_HOST:-}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --efi-only) MODE="efi-only"; shift ;;
        --docker)   MODE="docker"; shift ;;
        --local)    MODE="local"; shift ;;
        --remote)   MODE="remote"; REMOTE_HOST="${2:?--remote requires user@host}"; shift 2 ;;
        -h|--help)
            sed -n '2,18p' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        *)
            echo "Unknown option: $1 (try --help)" >&2
            exit 1
            ;;
    esac
done

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$@"
    else
        shasum -a 256 "$@"
    fi
}

echo "=== [1/2] Building UEFI Dual-Boot Selector (build/BOOTX64.EFI) ==="
make clean
make all
ls -lh build/BOOTX64.EFI

if [[ "$MODE" == "efi-only" ]]; then
    echo ""
    echo "=== SHA-256 Checksums ==="
    sha256_file build/BOOTX64.EFI
    exit 0
fi

# Auto-select Linux x86_64 appliance build backend
if [[ "$MODE" == "auto" ]]; then
    if [[ -n "$REMOTE_HOST" ]]; then
        MODE="remote"
    elif [[ "$(uname -s)" == "Linux" && "$(uname -m)" == "x86_64" && "$(id -u)" == "0" ]]; then
        MODE="local"
    elif command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1; then
        MODE="docker"
    else
        echo ""
        echo "[!] Cannot build Linux x86_64 UKI/SquashFS automatically on $(uname -s)/$(uname -m) without Docker or LINUX_BUILD_HOST." >&2
        echo "    Choose one of:" >&2
        echo "      1) Install/start Docker or OrbStack and run: ./build_all.sh --docker" >&2
        echo "      2) Point at any x86_64 Linux SSH host:       ./build_all.sh --remote root@<linux-ip>" >&2
        echo "      3) Run directly on x86_64 Linux as root:     sudo ./build_all.sh --local" >&2
        exit 1
    fi
fi

echo ""
echo "=== [2/2] Building XPLINUX.EFI, xplinux.sqfs, and xp_fb_viewer (backend: $MODE) ==="

case "$MODE" in
    local)
        if [[ "$(uname -s)" != "Linux" || "$(uname -m)" != "x86_64" ]]; then
            echo "ERROR: --local requires an x86_64 Linux host (use --docker or --remote on macOS)." >&2
            exit 1
        fi
        if [[ -f /etc/alpine-release ]]; then
            USE_HOST_ALPINE=1 WORK_DIR="$SCRIPT_DIR/.work_alpine" SRC_ROOT="$SCRIPT_DIR" OUT_DIR="$SCRIPT_DIR/build" \
                sh "$SCRIPT_DIR/scripts/build_appliance_remote.sh"
        else
            WORK_DIR="${WORK_DIR:-/var/tmp/xp_efi_appliance}" SRC_ROOT="$SCRIPT_DIR" OUT_DIR="$SCRIPT_DIR/build" \
                sh "$SCRIPT_DIR/scripts/build_appliance_remote.sh"
        fi
        ;;

    docker)
        docker run --rm --platform linux/amd64 \
            -e USE_HOST_ALPINE=1 \
            -e WORK_DIR=/tmp/xp_work \
            -e SRC_ROOT=/src \
            -e OUT_DIR=/src/build \
            -v "$SCRIPT_DIR:/src" \
            alpine:latest \
            sh /src/scripts/build_appliance_remote.sh
        ;;

    remote)
        if [[ -z "$REMOTE_HOST" ]]; then
            echo "ERROR: --remote requires user@host (or set LINUX_BUILD_HOST)." >&2
            exit 1
        fi
        REMOTE_WORK="${REMOTE_WORK:-/root/xp_efi_appliance}"
        echo "[*] Syncing sources to $REMOTE_HOST:$REMOTE_WORK..."
        ssh "$REMOTE_HOST" "mkdir -p '$REMOTE_WORK/include' '$REMOTE_WORK/src'"
        scp "$SCRIPT_DIR/include/vga_font8x16.h" "$REMOTE_HOST:$REMOTE_WORK/include/"
        scp "$SCRIPT_DIR/src/xp_fb_viewer.c"     "$REMOTE_HOST:$REMOTE_WORK/src/"
        scp "$SCRIPT_DIR/scripts/build_appliance_remote.sh" "$REMOTE_HOST:$REMOTE_WORK/build_appliance_remote.sh"
        echo "[*] Executing build_appliance_remote.sh on $REMOTE_HOST..."
        ssh "$REMOTE_HOST" "WORK_DIR='$REMOTE_WORK' SRC_ROOT='$REMOTE_WORK' OUT_DIR='$REMOTE_WORK/out' sh '$REMOTE_WORK/build_appliance_remote.sh'"
        echo "[*] Pulling compiled artifacts into $SCRIPT_DIR/build/..."
        scp "$REMOTE_HOST:$REMOTE_WORK/out/XPLINUX.EFI"  "$SCRIPT_DIR/build/XPLINUX.EFI"
        scp "$REMOTE_HOST:$REMOTE_WORK/out/xplinux.sqfs" "$SCRIPT_DIR/build/xplinux.sqfs"
        scp "$REMOTE_HOST:$REMOTE_WORK/out/xp_fb_viewer" "$SCRIPT_DIR/build/xp_fb_viewer"
        ;;
esac

echo ""
echo "=== XpLinux Build Summary ==="
ls -lh build/BOOTX64.EFI build/XPLINUX.EFI build/xplinux.sqfs build/xp_fb_viewer
echo ""
echo "=== SHA-256 Checksums ==="
sha256_file build/BOOTX64.EFI build/XPLINUX.EFI build/xplinux.sqfs build/xp_fb_viewer
