#!/usr/bin/env bash
# preinstall_winxp_qemu.sh
#
# Pre-installs 32-bit Windows XP SP3 onto a FAT32-friendly 2.5 GiB raw disk image
# (usb_stage/winxp.img) using the EXACT same SeaBIOS + i440FX + PIIX3 IDE + PIIX4 ACPI
# + Bochs StdVGA hardware topology emulated by XpVtx.efi (plus RTL8139 + AC97 + USB
# so the resulting winxp.img works seamlessly in BOTH XpVtx.efi and XpLinux!).

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
OUT_IMG="$ROOT_DIR/usb_stage/winxp.img"
ISO_PATH=""
QMP_SOCK=""
HEADLESS=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --qmp)      QMP_SOCK="${2:?--qmp requires socket path}"; shift 2 ;;
        --headless) HEADLESS=1; shift ;;
        -h|--help)
            echo "Usage: $0 /path/to/Windows_XP_SP3_x86.iso [output_winxp.img] [--qmp /tmp/qmp_xp_preinstall.sock] [--headless]"
            exit 0
            ;;
        *)
            if [[ -z "$ISO_PATH" ]]; then
                ISO_PATH="$1"
            else
                OUT_IMG="$1"
            fi
            shift
            ;;
    esac
done

export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"

if [[ -z "$ISO_PATH" || ! -f "$ISO_PATH" ]]; then
    echo "Usage: $0 /path/to/Windows_XP_SP3_x86.iso [output_winxp.img] [--qmp /tmp/qmp_xp_preinstall.sock] [--headless]"
    exit 1
fi

QEMU_BIN="$(command -v qemu-system-i386 || true)"
if [[ -z "$QEMU_BIN" ]]; then
    echo "ERROR: qemu-system-i386 not found (macOS: brew install qemu | Linux: sudo apt install qemu-system-x86)." >&2
    exit 1
fi

BIOS_ARG=()
for b in /opt/homebrew/share/qemu/bios-256k.bin /usr/local/share/qemu/bios-256k.bin /usr/share/qemu/bios-256k.bin /usr/share/seabios/bios-256k.bin; do
    if [[ -f "$b" ]]; then
        BIOS_ARG=(-bios "$b")
        break
    fi
done

mkdir -p "$(dirname "$OUT_IMG")"

if [[ ! -f "$OUT_IMG" ]]; then
    echo "[+] Creating 2560 MiB raw ATA hard disk image at $OUT_IMG (FAT32-compatible < 4 GiB)..."
    if command -v qemu-img >/dev/null 2>&1; then
        qemu-img create -f raw "$OUT_IMG" 2560M
    else
        dd if=/dev/zero of="$OUT_IMG" bs=1048576 count=0 seek=2560 status=none
    fi
fi

echo "[+] Launching QEMU with XpVtx/XpLinux-compatible PC hardware (i440FX + PIIX3 + PIIX4 + StdVGA + RTL8139 + AC97)..."
echo "    Complete Windows XP Setup in the QEMU window; once XP reaches the Luna Desktop, shut down XP cleanly."

EXTRA_ARGS=()
if [[ -n "$QMP_SOCK" ]]; then
    rm -f "$QMP_SOCK"
    EXTRA_ARGS+=(-qmp "unix:$QMP_SOCK,server=on,wait=off")
    echo "[+] QMP automation socket active at: $QMP_SOCK"
    echo "    (Tip: run 'python3 ./tools/automate_winxp_setup_qmp.py --qmp $QMP_SOCK' in another terminal)"
fi
if [[ "$HEADLESS" -eq 1 ]]; then
    EXTRA_ARGS+=(-display none)
fi

exec "$QEMU_BIN" \
    -M pc \
    -cpu pentium3 \
    -smp 1 \
    -m 512M \
    "${BIOS_ARG[@]}" \
    -vga std \
    -usb -device usb-tablet \
    -netdev user,id=net0 -device rtl8139,netdev=net0 \
    -audiodev none,id=snd0 -device AC97,audiodev=snd0 \
    -drive "file=$OUT_IMG,format=raw,if=ide,index=0,media=disk" \
    -drive "file=$ISO_PATH,format=raw,if=ide,index=2,media=cdrom" \
    -boot order=dc \
    -rtc base=localtime \
    "${EXTRA_ARGS[@]}"
