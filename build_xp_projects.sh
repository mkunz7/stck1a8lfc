#!/usr/bin/env bash
# ==============================================================================
# build_xp_projects.sh — Master Builder for Both Compute Stick Windows XP Projects
#
# Builds & verifies ALL binaries across both projects:
#   1) compute-stick-vtx-xp/
#        - build/XpVtx.efi         (~423 KB bare-metal UEFI VT-x + EPT hypervisor)
#        - build/BOOTX64.EFI       (standalone UEFI boot copy)
#        - build/test_chipset_host (host virtual PC chipset & VGA unit test suite)
#   2) compute-stick-linux-kvm-xp/
#        - build/BOOTX64.EFI       (~6.5 KB UEFI Dual-Boot Selector menu)
#        - build/xp_fb_viewer      (~66 KB static musl /dev/fb0 + QMP/RFB console)
#        - build/XPLINUX.EFI       (~15 MB Unified EFI-Stub Linux + Stage-1 initrd)
#        - build/xplinux.sqfs      (~34 MB XZ+BCJ Stage-2 SquashFS KVM appliance)
#
# Usage:
#   ./build_xp_projects.sh                         # Auto-detects Docker, local Linux, or $LINUX_BUILD_HOST
#   ./build_xp_projects.sh --docker                # Build Linux artifacts via Docker/OrbStack (zero root)
#   ./build_xp_projects.sh --remote root@HOST      # Build Linux artifacts on a remote x86_64 Linux SSH box
#   ./build_xp_projects.sh --local                 # Build natively on x86_64 Linux (requires root for chroot)
#   ./build_xp_projects.sh --efi-only              # Build only UEFI PE32+ binaries (XpVtx.efi + BOOTX64.EFI)
# ==============================================================================
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VTX_DIR="$ROOT_DIR/compute-stick-vtx-xp"
LNX_DIR="$ROOT_DIR/compute-stick-linux-kvm-xp"

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$@"
    else
        shasum -a 256 "$@"
    fi
}

echo "========================================================================"
echo "  [Project 1/2] Building XpVtx Bare-Metal UEFI VT-x + EPT Hypervisor"
echo "========================================================================"
bash "$VTX_DIR/build_all.sh"

echo ""
echo "========================================================================"
echo "  [Project 2/2] Building XpLinux EFI-Stub KVM Appliance & Boot Chooser"
echo "========================================================================"
bash "$LNX_DIR/build_all.sh" "$@"

echo ""
echo "========================================================================"
echo "  ALL BINARIES BUILT & VERIFIED SUCCESSFULLY"
echo "========================================================================"
ARTIFACTS=(
    "$VTX_DIR/build/XpVtx.efi"
    "$LNX_DIR/build/BOOTX64.EFI"
)
if [[ -f "$LNX_DIR/build/XPLINUX.EFI" ]]; then
    ARTIFACTS+=(
        "$LNX_DIR/build/XPLINUX.EFI"
        "$LNX_DIR/build/xplinux.sqfs"
    )
fi
if [[ -f "$LNX_DIR/build/xp_fb_viewer" ]]; then
    ARTIFACTS+=("$LNX_DIR/build/xp_fb_viewer")
fi

ls -lh "${ARTIFACTS[@]}"
echo ""
echo "=== Combined SHA-256 Artifact Manifest ==="
sha256_file "${ARTIFACTS[@]}"
echo ""
echo "To flash onto a FAT32 USB drive / SSD (e.g. /Volumes/XPVTX):"
echo "  bash \"$LNX_DIR/copy_dualboot_to_usb.sh\" /Volumes/XPVTX"
