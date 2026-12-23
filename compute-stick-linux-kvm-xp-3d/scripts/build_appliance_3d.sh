#!/bin/sh
# ==============================================================================
# build_appliance_3d.sh — Self-Bootstrapping Alpine x86_64 Builder for XpLinux-3D
#
# Builds the entire 3D-accelerated Windows XP SP3 KVM appliance from upstream
# sources + Alpine Linux x86_64 packages:
#
#   1. xp3d_hotkeyd & xp_fb_viewer (static musl C KMSDRM hotkey daemon + 2D fallback)
#   2. Patched QEMU 9.2.2 (qemu-system-i386) + kjliew/qemu-3dfx (mesapt & glidept)
#      adapted for zero-X11 SDL2 KMSDRM (mglcntx_sdlgl.c + Mesa crocus EGL/GBM)
#   3. Host libglide2x.so (voyageur/openglide + src/openglide_sdl2_qemu.cpp SDL2 bridge)
#   4. Guest xp_3dfx_drivers.iso (32-bit MinGW-w64 opengl32.dll, glide*.dll, fxptl.sys,
#      instdrv.exe, wglinfo.exe, wglgears.exe + LGPL WineD3D 1.8.7 DX1-9 for XP SP3)
#   5. xplinux3d.sqfs (Stage-2 XZ+BCJ SquashFS: KVM, Mesa Crocus, SDL2 KMSDRM,
#      RTL8723BS Wi-Fi, Bay Trail HDMI LPE Audio, Dropbear SSH, install-to-emmc)
#   6. XPLINUX3D.EFI (Stage-1 Unified EFI-Stub Kernel + zstd-19 initramfs via ukify)
#   7. BOOTIA32.EFI + vmlinuz + initrd.img (32-bit IA32 UEFI mixed-mode support)
# ==============================================================================
set -eu

SCRIPT_SELF_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_GUESS=$(CDPATH= cd -- "$SCRIPT_SELF_DIR/.." && pwd)

WORK="${WORK_DIR:-/var/tmp/xp3d_efi_appliance}"
if [ -f "$WORK/src/xp_fb_viewer.c" ]; then
    SRC_ROOT="${SRC_ROOT:-$WORK}"
else
    SRC_ROOT="${SRC_ROOT:-$REPO_GUESS}"
fi
OUT="${OUT_DIR:-$WORK/out}"
CACHE_DIR="${CACHE_DIR:-$WORK/cache}"
ALPINE_MIRROR="${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine/latest-stable}"
USE_HOST_ALPINE="${USE_HOST_ALPINE:-0}"

QEMU_VER="9.2.2"
QEMU_TARBALL="qemu-${QEMU_VER}.tar.xz"
QEMU_URL="https://download.qemu.org/${QEMU_TARBALL}"
WINED3D_VER="1.8.7"
WINED3D_ZIP="WineD3DForWindows_${WINED3D_VER}.zip"
WINED3D_URL="https://downloads.fdossena.com/Projects/WineD3D/Builds/${WINED3D_ZIP}"
WINED3D_SHA256="1c6faa4c41c8c3a050689d3dc32b8b419fc4ed1bacb22f02b6f6bd1fc77da513"
CNCDDRAW_VER="7.1.0.0"
CNCDDRAW_ZIP="cnc-ddraw-${CNCDDRAW_VER}.zip"
CNCDDRAW_URL="https://github.com/FunkyFr3sh/cnc-ddraw/releases/download/v${CNCDDRAW_VER}/cnc-ddraw.zip"
CNCDDRAW_SHA256="0b13ab89a64c9918189b1dadd449ef6ed3cb3b7b19cabd96d8adbd95505bb908"
CNCDDRAW_SRC_TAR="cnc-ddraw-${CNCDDRAW_VER}-src.tar.gz"
CNCDDRAW_SRC_URL="https://github.com/FunkyFr3sh/cnc-ddraw/archive/refs/tags/v${CNCDDRAW_VER}.tar.gz"
CNCDDRAW_SRC_SHA256="25f910ddee138f3fbed7584ddd88239d1c9bec326cb5a993df3b7a96aa8b57b1"

ALPINE_PKGS="alpine-base alsa-lib-dev alsa-utils bash blkid build-base bzip2 cdrkit cpio \
curl dhcpcd dosfstools dropbear e2fsprogs efibootmgr eudev-dev eudev-libs exfatprogs \
git glib-dev glu glu-dev i686-mingw-w64-gcc iw kmod libdrm libdrm-dev libepoxy \
libepoxy-dev libslirp libslirp-dev linux-firmware-rtlwifi linux-headers linux-lts \
mesa mesa-dev mesa-dri-gallium mesa-egl mesa-gbm mesa-gl mesa-gles meson patch \
pax-utils perl pixman-dev pkgconf py3-distlib py3-packaging py3-pip py3-setuptools \
python3 samurai sdl2 sdl2-dev sgdisk squashfs-tools systemd-efistub ukify unzip \
util-linux-misc wireless-tools wpa_supplicant xxd xz zlib-dev zstd"

run_in_alpine() {
    if [ "$USE_HOST_ALPINE" = "1" ]; then
        "$@"
    else
        chroot "$C" "$@"
    fi
}

fetch_url() {
    if command -v curl >/dev/null 2>&1; then
        curl -fL --retry 3 "$1" -o "$2"
    elif command -v wget >/dev/null 2>&1; then
        wget -O "$2" "$1"
    else
        echo "ERROR: Neither curl nor wget is installed." >&2
        exit 1
    fi
}

CHROOT_MOUNTS_ACTIVE=0
cleanup_chroot_mounts() {
    if [ "$CHROOT_MOUNTS_ACTIVE" = "1" ] && [ -n "${C:-}" ]; then
        umount -l "$C/dev" 2>/dev/null || umount "$C/dev" 2>/dev/null || true
        umount -l "$C/proc" 2>/dev/null || umount "$C/proc" 2>/dev/null || true
        umount -l "$C/sys" 2>/dev/null || umount "$C/sys" 2>/dev/null || true
        CHROOT_MOUNTS_ACTIVE=0
    fi
}
trap cleanup_chroot_mounts EXIT INT TERM

mkdir -p "$WORK" "$CACHE_DIR" "$OUT"

if [ "$USE_HOST_ALPINE" = "1" ]; then
    C=""
    echo "[*] Installing Alpine build & 3D appliance packages..."
    if [ ! -s /etc/apk/repositories ]; then
        cat > /etc/apk/repositories << REPOEOF
${ALPINE_MIRROR}/main
${ALPINE_MIRROR}/community
REPOEOF
    fi
    # shellcheck disable=SC2086
    apk update && apk add --no-cache $ALPINE_PKGS && apk add --no-cache --no-scripts grub grub-efi
else
    C="$WORK/chroot"
    if [ ! -d "$C/lib/modules" ] || [ -z "$(ls -A "$C/lib/modules" 2>/dev/null || true)" ]; then
        echo "[*] Bootstrapping fresh Alpine x86_64 chroot in $C from $ALPINE_MIRROR..."
        mkdir -p "$C/etc/apk" "$C/proc" "$C/dev" "$C/sys" "$C/tmp"
        printf "%s/main\n%s/community\n" "$ALPINE_MIRROR" "$ALPINE_MIRROR" > "$C/etc/apk/repositories"
        cp -L /etc/resolv.conf "$C/etc/resolv.conf" 2>/dev/null || echo "nameserver 8.8.8.8" > "$C/etc/resolv.conf"
        if [ ! -x "$WORK/apk.static" ]; then
            IDX_URL="$ALPINE_MIRROR/main/x86_64/APKINDEX.tar.gz"
            fetch_url "$IDX_URL" "$WORK/APKINDEX.tar.gz"
            APK_VER=$(gzip -dc "$WORK/APKINDEX.tar.gz" | tar -xOf - APKINDEX 2>/dev/null | awk '
                /^P:apk-tools-static$/ {found=1; next}
                found && /^V:/ {sub(/^V:/, ""); print; exit}
            ')
            [ -n "$APK_VER" ] || { echo "ERROR: Could not resolve apk-tools-static" >&2; exit 1; }
            APK_FILE="apk-tools-static-${APK_VER}.apk"
            fetch_url "$ALPINE_MIRROR/main/x86_64/$APK_FILE" "$WORK/$APK_FILE"
            gzip -dc "$WORK/$APK_FILE" | tar -xf - -C "$WORK" sbin/apk.static 2>/dev/null || true
            mv -f "$WORK/sbin/apk.static" "$WORK/apk.static"
            rmdir "$WORK/sbin" 2>/dev/null || true
            chmod +x "$WORK/apk.static"
        fi
        # shellcheck disable=SC2086
        "$WORK/apk.static" \
            -X "$ALPINE_MIRROR/main" \
            -X "$ALPINE_MIRROR/community" \
            -U --allow-untrusted --root "$C" --initdb add $ALPINE_PKGS
        "$WORK/apk.static" \
            -X "$ALPINE_MIRROR/main" \
            -X "$ALPINE_MIRROR/community" \
            --allow-untrusted --no-scripts --root "$C" add grub grub-efi
        touch "$C/.xp3d_pkgs_v4"
    else
        mkdir -p "$C/etc/apk"
        printf "%s/main\n%s/community\n" "$ALPINE_MIRROR" "$ALPINE_MIRROR" > "$C/etc/apk/repositories"
        cp -L /etc/resolv.conf "$C/etc/resolv.conf" 2>/dev/null || true
        if [ ! -f "$C/.xp3d_pkgs_v4" ]; then
            chroot "$C" apk update
            # shellcheck disable=SC2086
            chroot "$C" apk add --no-cache $ALPINE_PKGS
            chroot "$C" apk add --no-cache --no-scripts grub grub-efi
            touch "$C/.xp3d_pkgs_v4"
        fi
    fi
    mkdir -p "$C/proc" "$C/dev" "$C/sys" "$C/tmp"
    mountpoint -q "$C/proc" 2>/dev/null || mount -t proc proc "$C/proc" 2>/dev/null || mount --bind /proc "$C/proc" 2>/dev/null || true
    mountpoint -q "$C/sys"  2>/dev/null || mount -t sysfs sysfs "$C/sys" 2>/dev/null || mount --bind /sys "$C/sys" 2>/dev/null || true
    mountpoint -q "$C/dev"  2>/dev/null || mount --bind /dev "$C/dev" 2>/dev/null || true
    CHROOT_MOUNTS_ACTIVE=1
fi

# Use $BUILD_BASE_REL inside Alpine (defaults to /var/tmp/xp3d_build so disk-backed filesystems don't exhaust RAM tmpfs!)
BUILD_REL="${BUILD_REL_DIR:-/var/tmp/xp3d_build}"
STAGE1_REL="$BUILD_REL/stage1_initrd"
STAGE2_REL="$BUILD_REL/stage2_sqfs"
OUT_REL="$BUILD_REL/out"
SRC_REL="$BUILD_REL/src_copy"
QFX_REL="$BUILD_REL/qfx_work"

STAGE1="$C$STAGE1_REL"
STAGE2="$C$STAGE2_REL"
IN_OUT="$C$OUT_REL"

rm -rf "$STAGE1" "$STAGE2" "$IN_OUT" "$C$SRC_REL"
mkdir -p "$STAGE1" "$STAGE2" "$IN_OUT" "$C$SRC_REL/include" "$C$SRC_REL/src/win32_tests" "$C$SRC_REL/scripts" "$C$SRC_REL/patches" "$C$SRC_REL/tools" "$C$QFX_REL"

cp -f "$SRC_ROOT/include/vga_font8x16.h"         "$C$SRC_REL/include/"
cp -f "$SRC_ROOT/src/xp_fb_viewer.c"             "$C$SRC_REL/src/"
cp -f "$SRC_ROOT/src/xp3d_hotkeyd.c"             "$C$SRC_REL/src/"
cp -f "$SRC_ROOT/src/kms_xrgb_preload.c"         "$C$SRC_REL/src/"
cp -f "$SRC_ROOT/src/openglide_sdl2_qemu.cpp"    "$C$SRC_REL/src/"
cp -f "$SRC_ROOT/src/win32_tests/"*              "$C$SRC_REL/src/win32_tests/"
cp -f "$SRC_ROOT/scripts/install_to_emmc.sh"     "$C$SRC_REL/scripts/"
cp -f "$SRC_ROOT/scripts/clean_emmc.sh"          "$C$SRC_REL/scripts/"
cp -f "$SRC_ROOT/scripts/xp_hud.sh"              "$C$SRC_REL/scripts/"
cp -f "$SRC_ROOT/scripts/gendef_pe32.py"         "$C$SRC_REL/scripts/"
cp -f "$SRC_ROOT/scripts/pack_xp_drivers_iso.py" "$C$SRC_REL/scripts/"
cp -f "$SRC_ROOT/scripts/build_drivers_xp.sh"    "$C$SRC_REL/scripts/"
cp -f "$SRC_ROOT/patches/"*                      "$C$SRC_REL/patches/"
if [ -f "$SRC_ROOT/tools/xp_pe_check.py" ]; then
    cp -f "$SRC_ROOT/tools/xp_pe_check.py"       "$C$SRC_REL/tools/"
fi
if [ -f "$SRC_ROOT/tools/xp_sp3_core_exports.json" ]; then
    cp -f "$SRC_ROOT/tools/xp_sp3_core_exports.json" "$C$SRC_REL/tools/"
fi
if [ -f "$SRC_ROOT/drivers_xp/README.md" ]; then
    mkdir -p "$C$SRC_REL/drivers_xp"
    cp -f "$SRC_ROOT/drivers_xp/README.md"       "$C$SRC_REL/drivers_xp/README.md"
fi

NJOBS=$(run_in_alpine nproc 2>/dev/null || echo 4)
KVER=$(ls "$C/lib/modules" | head -n 1)
echo "[*] Target Alpine LTS Kernel: $KVER (parallel build jobs: $NJOBS)"

# ============================================================================
# 1. Compile static musl helpers + KMSDRM XRGB8888 shim + gendef + shasum
# ============================================================================
echo "[*] [1/7] Compiling KMSDRM hotkey daemon, Gen7 XRGB8888 DRM shim, 2D viewer, and gendef..."
run_in_alpine gcc -O2 -static -Wall -Wextra -I"$SRC_REL/include" \
    "$SRC_REL/src/xp_fb_viewer.c" -o "$OUT_REL/xp_fb_viewer"
run_in_alpine strip --strip-all "$OUT_REL/xp_fb_viewer"

run_in_alpine gcc -O2 -static -Wall -Wextra \
    "$SRC_REL/src/xp3d_hotkeyd.c" -o "$OUT_REL/xp3d_hotkeyd"
run_in_alpine strip --strip-all "$OUT_REL/xp3d_hotkeyd"

if [ "${XP3D_ENABLE_SDL_HUD:-1}" = "1" ]; then
    run_in_alpine gcc -O2 -shared -fPIC -Wall -Wextra -DXP3D_ENABLE_SDL_HUD=1 -I"$SRC_REL/include" \
        $(run_in_alpine pkgconf --cflags libdrm sdl2) \
        "$SRC_REL/src/kms_xrgb_preload.c" -ldl -lpthread -o "$OUT_REL/libxp3d_kms_fix.so"
else
    run_in_alpine gcc -O2 -shared -fPIC -Wall -Wextra -DXP3D_ENABLE_SDL_HUD=0 -I"$SRC_REL/include" \
        $(run_in_alpine pkgconf --cflags libdrm sdl2) \
        "$SRC_REL/src/kms_xrgb_preload.c" -ldl -lpthread -o "$OUT_REL/libxp3d_kms_fix.so"
fi
run_in_alpine strip --strip-unneeded "$OUT_REL/libxp3d_kms_fix.so"

cp -f "$IN_OUT/xp_fb_viewer" "$OUT/xp_fb_viewer"
cp -f "$IN_OUT/xp3d_hotkeyd" "$OUT/xp3d_hotkeyd"
cp -f "$IN_OUT/libxp3d_kms_fix.so" "$OUT/libxp3d_kms_fix.so"

# Ensure shasum & gendef exist inside Alpine for kjliew/qemu-3dfx wrapper Makefiles
if [ ! -x "$C/usr/local/bin/shasum" ]; then
    mkdir -p "$C/usr/local/bin"
    cat > "$C/usr/local/bin/shasum" << 'SHAEOF'
#!/bin/sh
exec sha1sum "$@"
SHAEOF
    chmod +x "$C/usr/local/bin/shasum"
fi

if [ ! -x "$C/usr/local/bin/gendef" ]; then
    mkdir -p "$C$QFX_REL/gendef_src"
    for gf in gendef.c gendef.h gendef_def.c compat_string.c compat_string.h fsredir.c fsredir.h; do
        if [ ! -f "$CACHE_DIR/gendef_$gf" ]; then
            fetch_url "https://raw.githubusercontent.com/mingw-w64/mingw-w64/master/mingw-w64-tools/gendef/src/$gf" "$CACHE_DIR/gendef_$gf"
        fi
        cp -f "$CACHE_DIR/gendef_$gf" "$C$QFX_REL/gendef_src/$gf"
    done
    cat > "$C$QFX_REL/gendef_src/config.h" << 'CFGEOF'
#define VERSION "1.0"
#define PACKAGE_STRING "gendef 1.0"
#define PACKAGE_BUGREPORT ""
CFGEOF
    run_in_alpine gcc -O2 -DHAVE_CONFIG_H -I"$QFX_REL/gendef_src" \
        "$QFX_REL/gendef_src/gendef.c" \
        "$QFX_REL/gendef_src/gendef_def.c" \
        "$QFX_REL/gendef_src/compat_string.c" \
        "$QFX_REL/gendef_src/fsredir.c" \
        -o /usr/local/bin/gendef
fi

mkdir -p "$C$QFX_REL/installed_bins"

if [ "${REBUILD_3DFX:-0}" = "1" ]; then
    rm -f "$C$QFX_REL/installed_bins/qemu-system-i386" \
          "$C$QFX_REL/installed_bins/libglide2x.so" \
          "$C$QFX_REL/installed_bins/xp_3dfx_drivers.iso" \
          "$C$QFX_REL/qemu-3dfx/qemu-${QEMU_VER}/.xp3d_patched"
fi

# Reuse ABI-verified prebuilt 3D binaries from $SRC_ROOT/prebuilt when available (unless REBUILD_3DFX=1)
if [ "${REBUILD_3DFX:-0}" != "1" ] && [ -f "$SRC_ROOT/prebuilt/xplinux3d.sqfs" ] && \
   [ ! -x "$C$QFX_REL/installed_bins/qemu-system-i386" ]; then
    echo "[*] Inspecting prebuilt qemu-3dfx binaries for ABI compatibility with target Alpine root..."
    PRE_EXTRACT="$C$QFX_REL/pre_extract"
    rm -rf "$PRE_EXTRACT"
    cp -f "$SRC_ROOT/prebuilt/xplinux3d.sqfs" "$C$QFX_REL/pre_seed.sqfs"
    if run_in_alpine unsquashfs -f -d "$QFX_REL/pre_extract" "$QFX_REL/pre_seed.sqfs" \
        usr/bin/qemu-system-i386 usr/lib/libglide2x.so usr/share/qemu >/dev/null 2>&1; then
        PRE_QEMU="$QFX_REL/pre_extract/usr/bin/qemu-system-i386"
        PRE_GLIDE="$QFX_REL/pre_extract/usr/lib/libglide2x.so"
        LDD_OUT=$(run_in_alpine /lib/ld-musl-x86_64.so.1 --list "$PRE_QEMU" 2>&1 || true)
        LDD_GL=$(run_in_alpine /lib/ld-musl-x86_64.so.1 --list "$PRE_GLIDE" 2>&1 || true)
        QVER_OUT=$(run_in_alpine "$PRE_QEMU" --version 2>&1 || true)
        case "$LDD_OUT $LDD_GL" in
            *"Error loading"*|*"not found"*)
                echo "    [i] Alpine shared library SONAME changed; recompiling QEMU + OpenGLide from source."
                ;;
            *)
                case "$QVER_OUT" in
                    *"qemu-3dfx@"*)
                        cp -f "$PRE_EXTRACT/usr/bin/qemu-system-i386" "$C$QFX_REL/installed_bins/qemu-system-i386"
                        cp -f "$PRE_EXTRACT/usr/lib/libglide2x.so"    "$C$QFX_REL/installed_bins/libglide2x.so"
                        chmod +x "$C$QFX_REL/installed_bins/qemu-system-i386"
                        if [ -d "$PRE_EXTRACT/usr/share/qemu" ]; then
                            mkdir -p "$C$QFX_REL/qemu-build/pc-bios"
                            cp -af "$PRE_EXTRACT/usr/share/qemu/." "$C$QFX_REL/qemu-build/pc-bios/"
                        fi
                        if [ -f "$SRC_ROOT/prebuilt/xp_3dfx_drivers.iso" ]; then
                            cp -f "$SRC_ROOT/prebuilt/xp_3dfx_drivers.iso" "$C$QFX_REL/installed_bins/xp_3dfx_drivers.iso"
                        fi
                        echo "    [OK] Reusing ABI-verified qemu-system-i386 + libglide2x.so + xp_3dfx_drivers.iso!"
                        ;;
                esac
                ;;
        esac
    fi
    rm -rf "$PRE_EXTRACT" "$C$QFX_REL/pre_seed.sqfs"
fi

# Clone/cache kjliew/qemu-3dfx once for both guest Win32 wrappers and QEMU 9.2.2 host build
if [ ! -x "$C$QFX_REL/installed_bins/qemu-system-i386" ] || [ ! -f "$C$QFX_REL/installed_bins/xp_3dfx_drivers.iso" ]; then
    if [ ! -d "$C$QFX_REL/qemu-3dfx/.git" ]; then
        if [ -d "$CACHE_DIR/qemu-3dfx/.git" ]; then
            cp -a "$CACHE_DIR/qemu-3dfx" "$C$QFX_REL/qemu-3dfx"
        else
            run_in_alpine git clone --depth 1 https://github.com/kjliew/qemu-3dfx.git "$QFX_REL/qemu-3dfx"
            cp -a "$C$QFX_REL/qemu-3dfx" "$CACHE_DIR/qemu-3dfx"
        fi
    fi
fi

# ============================================================================
# 2. Compile Host SDL2 KMSDRM OpenGLide (libglide2x.so) for 3Dfx Glide 2.x
# ============================================================================
if [ ! -f "$C$QFX_REL/installed_bins/libglide2x.so" ]; then
    echo "[*] [2/7] Compiling host SDL2 KMSDRM OpenGLide (libglide2x.so)..."
    rm -rf "$C$QFX_REL/openglide"
    if [ -d "$CACHE_DIR/openglide/.git" ]; then
        cp -a "$CACHE_DIR/openglide" "$C$QFX_REL/openglide"
    else
        run_in_alpine git clone --depth 1 https://github.com/voyageur/openglide.git "$QFX_REL/openglide"
        cp -a "$C$QFX_REL/openglide" "$CACHE_DIR/openglide"
    fi

    cp -f "$C$SRC_REL/src/openglide_sdl2_qemu.cpp" "$C$QFX_REL/openglide/openglide_sdl2_qemu.cpp"

    run_in_alpine sh -c "cd '$QFX_REL/openglide' && \
        g++ -shared -fPIC -O2 -std=gnu++11 -fpermissive \
            -DC_USE_SDL=1 -D__unix__ -D__linux__ -DHAVE_MMX=1 \
            -include GL/glu.h \
            -I. -I./platform/linux \$(pkgconf --cflags sdl2 gl glu) \
            grguDepth.cpp grguMisc.cpp grgu3df.cpp grguDraw.cpp grguSstGlide.cpp \
            grguFog.cpp grguTex.cpp grguLfb.cpp GLRender.cpp OGLFogTables.cpp \
            OGLTextureTables.cpp OGLColorAlphaTables.cpp TexDB.cpp PGUTexture.cpp \
            Glide.cpp GLExtensions.cpp PGTexture.cpp FormatConversion.cpp \
            grguBuffer.cpp grguColorAlpha.cpp GLutil.cpp gsplash.cpp \
            platform/linux/clock.cpp platform/linux/error.cpp \
            openglide_sdl2_qemu.cpp \
            \$(pkgconf --libs sdl2 gl glu) -lm \
            -o '$QFX_REL/installed_bins/libglide2x.so' && \
        strip --strip-unneeded '$QFX_REL/installed_bins/libglide2x.so'"
fi
ls -lh "$C$QFX_REL/installed_bins/libglide2x.so"

# ============================================================================
# 3. Build Windows XP 32-bit Guest Wrappers + WineD3D 1.8.7 -> xp_3dfx_drivers.iso
#    (Delegates to standalone scripts/build_drivers_xp.sh for single source of truth)
# ============================================================================
ISO_STAGE_REL="$BUILD_REL/iso_stage"
DRV_WORK_REL="$QFX_REL/drivers_work"
DRV_CACHE_REL="$QFX_REL/drivers_cache"
ISO_SRC_SHA=$(cat \
    "$SRC_ROOT/scripts/build_drivers_xp.sh" \
    "$SRC_ROOT/scripts/gendef_pe32.py" \
    "$SRC_ROOT/scripts/pack_xp_drivers_iso.py" \
    "$SRC_ROOT"/src/win32_tests/*.c \
    "$SRC_ROOT"/src/win32_tests/Makefile \
    "$SRC_ROOT"/patches/* \
    2>/dev/null | sha256sum | awk '{print $1}')

if [ -f "$C$QFX_REL/installed_bins/xp_3dfx_drivers.iso" ]; then
    OLD_ISO_SHA=$(cat "$C$QFX_REL/installed_bins/.iso_src_sha256" 2>/dev/null || true)
    if [ "$ISO_SRC_SHA" != "$OLD_ISO_SHA" ]; then
        echo "[*] [3/7] Detected updated wrapper/test sources; rebuilding xp_3dfx_drivers.iso..."
        rm -f "$C$QFX_REL/installed_bins/xp_3dfx_drivers.iso"
    fi
fi

if [ -f "$C$QFX_REL/installed_bins/xp_3dfx_drivers.iso" ]; then
    echo "[*] [3/7] Reusing cached xp_3dfx_drivers.iso..."
    cp -f "$C$QFX_REL/installed_bins/xp_3dfx_drivers.iso" "$IN_OUT/xp_3dfx_drivers.iso"
    cp -f "$C$QFX_REL/installed_bins/xp_3dfx_drivers.iso" "$OUT/xp_3dfx_drivers.iso"
else
    echo "[*] [3/7] Cross-compiling Windows XP SP3 guest drivers via scripts/build_drivers_xp.sh..."
    mkdir -p "$C$DRV_CACHE_REL"
    if [ -d "$CACHE_DIR/qemu-3dfx/.git" ] && [ ! -d "$C$DRV_CACHE_REL/qemu-3dfx/.git" ]; then
        cp -a "$CACHE_DIR/qemu-3dfx" "$C$DRV_CACHE_REL/qemu-3dfx"
    fi
    for cf in "$WINED3D_ZIP" "$CNCDDRAW_ZIP" "$CNCDDRAW_SRC_TAR"; do
        if [ -f "$CACHE_DIR/$cf" ] && [ ! -f "$C$DRV_CACHE_REL/$cf" ]; then
            cp -f "$CACHE_DIR/$cf" "$C$DRV_CACHE_REL/$cf"
        fi
    done

    run_in_alpine /bin/sh "$SRC_REL/scripts/build_drivers_xp.sh" \
        --out-dir "$ISO_STAGE_REL" \
        --iso "$OUT_REL/xp_3dfx_drivers.iso" \
        --work-dir "$DRV_WORK_REL" \
        --cache-dir "$DRV_CACHE_REL"

    if [ -d "$C$DRV_CACHE_REL/qemu-3dfx/.git" ] && [ ! -d "$CACHE_DIR/qemu-3dfx/.git" ]; then
        cp -a "$C$DRV_CACHE_REL/qemu-3dfx" "$CACHE_DIR/qemu-3dfx"
    fi
    for cf in "$WINED3D_ZIP" "$CNCDDRAW_ZIP" "$CNCDDRAW_SRC_TAR"; do
        if [ -f "$C$DRV_CACHE_REL/$cf" ] && [ ! -f "$CACHE_DIR/$cf" ]; then
            cp -f "$C$DRV_CACHE_REL/$cf" "$CACHE_DIR/$cf"
        fi
    done

    cp -f "$IN_OUT/xp_3dfx_drivers.iso" "$C$QFX_REL/installed_bins/xp_3dfx_drivers.iso"
    printf '%s\n' "$ISO_SRC_SHA" > "$C$QFX_REL/installed_bins/.iso_src_sha256"
    cp -f "$IN_OUT/xp_3dfx_drivers.iso" "$OUT/xp_3dfx_drivers.iso"
fi
ls -lh "$OUT/xp_3dfx_drivers.iso"

# ============================================================================
# 4. Build Patched QEMU 9.2.2 (qemu-system-i386) with kjliew/qemu-3dfx (KMSDRM)
# ============================================================================
XP3D_QEMU_PATCH_STAMP="xp3d-kmsdrm-v5"
if [ ! -x "$C$QFX_REL/installed_bins/qemu-system-i386" ] && [ ! -d "$C$QFX_REL/qemu-3dfx/.git" ]; then
    if [ -d "$CACHE_DIR/qemu-3dfx/.git" ]; then
        cp -a "$CACHE_DIR/qemu-3dfx" "$C$QFX_REL/qemu-3dfx"
    else
        run_in_alpine git clone --depth 1 https://github.com/kjliew/qemu-3dfx.git "$QFX_REL/qemu-3dfx"
        cp -a "$C$QFX_REL/qemu-3dfx" "$CACHE_DIR/qemu-3dfx"
    fi
fi

if [ "$(cat "$C$QFX_REL/qemu-3dfx/qemu-${QEMU_VER}/.xp3d_patched" 2>/dev/null || true)" != "$XP3D_QEMU_PATCH_STAMP" ]; then
    rm -f "$C$QFX_REL/installed_bins/qemu-system-i386"
fi

if [ ! -x "$C$QFX_REL/installed_bins/qemu-system-i386" ]; then
    echo "[*] [4/7] Fetching & patching QEMU ${QEMU_VER} with kjliew/qemu-3dfx (pure SDL2 KMSDRM)..."
    if [ ! -f "$CACHE_DIR/$QEMU_TARBALL" ]; then
        echo "      Downloading $QEMU_URL ..."
        fetch_url "$QEMU_URL" "$CACHE_DIR/$QEMU_TARBALL.part"
        mv -f "$CACHE_DIR/$QEMU_TARBALL.part" "$CACHE_DIR/$QEMU_TARBALL"
    fi

    if [ "$(cat "$C$QFX_REL/qemu-3dfx/qemu-${QEMU_VER}/.xp3d_patched" 2>/dev/null || true)" != "$XP3D_QEMU_PATCH_STAMP" ]; then
        USE_INC_QPATCH=0
        if [ "${REBUILD_3DFX:-0}" != "1" ] && \
           [ -f "$C$QFX_REL/qemu-build/build.ninja" ] && \
           [ -d "$C$QFX_REL/qemu-3dfx/qemu-${QEMU_VER}/ui" ]; then
            USE_INC_QPATCH=1
            PATCH_BASE_REL="$QFX_REL/qpatch_tmp"
            rm -rf "$C$PATCH_BASE_REL"
            mkdir -p "$C$PATCH_BASE_REL"
            ln -s ../qemu-3dfx/.git "$C$PATCH_BASE_REL/.git"
            ln -s ../qemu-3dfx/qemu-0 "$C$PATCH_BASE_REL/qemu-0"
            ln -s ../qemu-3dfx/qemu-1 "$C$PATCH_BASE_REL/qemu-1"
            ln -s ../qemu-3dfx/00-qemu92x-mesa-glide.patch "$C$PATCH_BASE_REL/00-qemu92x-mesa-glide.patch"
            ln -s ../qemu-3dfx/scripts "$C$PATCH_BASE_REL/scripts"
            cp -f "$CACHE_DIR/$QEMU_TARBALL" "$C$QFX_REL/$QEMU_TARBALL"
            run_in_alpine tar -xf "$QFX_REL/$QEMU_TARBALL" -C "$PATCH_BASE_REL"
            rm -f "$C$QFX_REL/$QEMU_TARBALL"
        else
            PATCH_BASE_REL="$QFX_REL/qemu-3dfx"
            rm -rf "$C$QFX_REL/qemu-3dfx/qemu-${QEMU_VER}" "$C$QFX_REL/qemu-build"
            cp -f "$CACHE_DIR/$QEMU_TARBALL" "$C$QFX_REL/$QEMU_TARBALL"
            run_in_alpine tar -xf "$QFX_REL/$QEMU_TARBALL" -C "$QFX_REL/qemu-3dfx"
            rm -f "$C$QFX_REL/$QEMU_TARBALL"
        fi

        run_in_alpine python3 - "$PATCH_BASE_REL" "$QEMU_VER" "$XP3D_QEMU_PATCH_STAMP" "$USE_INC_QPATCH" "$QFX_REL/qemu-3dfx" << 'PYPATCH'
import filecmp, os, shutil, subprocess, sys

qfx_dir, qver, patch_stamp, use_inc, real_qfx_dir = (
    sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4] == "1", sys.argv[5]
)
qsrc = os.path.join(qfx_dir, f"qemu-{qver}")

for src_sub, dst_sub in [("qemu-0/hw/3dfx", "hw/3dfx"), ("qemu-1/hw/mesa", "hw/mesa")]:
    s = os.path.join(qfx_dir, src_sub)
    d = os.path.join(qsrc, dst_sub)
    if os.path.exists(d):
        shutil.rmtree(d)
    shutil.copytree(s, d)

subprocess.run(["patch", "-p0", "-i", "../00-qemu92x-mesa-glide.patch"], cwd=qsrc, check=True)

mesa_meson = os.path.join(qsrc, "hw/mesa/meson.build")
txt = open(mesa_meson, "r").read()
assert "'mglcntx_linux.c'" in txt, "Expected mglcntx_linux.c in hw/mesa/meson.build"
txt = txt.replace("'mglcntx_linux.c'", "'mglcntx_sdlgl.c'")
open(mesa_meson, "w").write(txt)

# 1. Patch ui/sdl2-2d.c for cross-thread KMSDRM EGLSurface handoff & 3D ownership guard
p2d = os.path.join(qsrc, "ui/sdl2-2d.c")
c2d = open(p2d, "r").read()
old_u = """    if (!scon->texture) {
        return;
    }"""
new_u = """    if (!scon->texture || !scon->real_renderer) {
        return;
    }"""
assert old_u in c2d, "sdl2_2d_update guard not found"
c2d = c2d.replace(old_u, new_u, 1)

old_pres = """    SDL_RenderPresent(scon->real_renderer);
}"""
new_pres = """    SDL_RenderPresent(scon->real_renderer);
#ifdef CONFIG_OPENGL
    if (scon->real_window) {
        SDL_GL_MakeCurrent(scon->real_window, NULL);
    }
#endif
}"""
assert old_pres in c2d, "SDL_RenderPresent block not found"
c2d = c2d.replace(old_pres, new_pres, 1)

old_sw = """    if (!scon->real_window) {
        sdl2_window_create(scon);
    } else if (old_surface &&
               ((surface_width(old_surface)  != surface_width(new_surface)) ||
                (surface_height(old_surface) != surface_height(new_surface)))) {
        sdl2_window_resize(scon);
    }"""
new_sw = """    if (!scon->real_window) {
        sdl2_window_create(scon);
    } else if (!scon->real_renderer) {
        /* 3D pass-through (mesapt/glidept) owns real_window; defer 2D texture/resize */
        return;
    } else if (old_surface &&
               ((surface_width(old_surface)  != surface_width(new_surface)) ||
                (surface_height(old_surface) != surface_height(new_surface)))) {
        sdl2_window_resize(scon);
    }
    if (!scon->real_renderer) {
        return;
    }"""
assert old_sw in c2d, "sdl2_2d_switch block not found"
c2d = c2d.replace(old_sw, new_sw, 1)

old_sw_end = """    sdl2_2d_redraw(scon);
}"""
new_sw_end = """    sdl2_2d_redraw(scon);
#ifdef CONFIG_OPENGL
    if (scon->real_window) {
        SDL_GL_MakeCurrent(scon->real_window, NULL);
    }
#endif
}"""
assert old_sw_end in c2d, "sdl2_2d_switch end not found"
c2d = c2d.replace(old_sw_end, new_sw_end, 1)
open(p2d, "w").write(c2d)

# 2. Patch ui/sdl2.c to keep KMSDRM real_window & EGLConfig invariant across 2D<->3D transitions
psdl = os.path.join(qsrc, "ui/sdl2.c")
csdl = open(psdl, "r").read()

old_wdecl = "void sdl2_window_create(struct sdl2_console *scon)\n{"
new_wdecl = """#include "qemu/main-loop.h"
static pthread_t xp3d_ui_tid;
static int xp3d_have_ui_tid;

void sdl2_window_create(struct sdl2_console *scon)
{
    xp3d_ui_tid = pthread_self();
    xp3d_have_ui_tid = 1;"""
assert old_wdecl in csdl, "sdl2_window_create decl not found"
csdl = csdl.replace(old_wdecl, new_wdecl, 1)

old_wc = """#ifdef CONFIG_OPENGL
    if (scon->opengl) {
        flags |= SDL_WINDOW_OPENGL;
    }
#endif

    scon->real_window = SDL_CreateWindow("", SDL_WINDOWPOS_UNDEFINED,
                                         SDL_WINDOWPOS_UNDEFINED,
                                         surface_width(scon->surface),
                                         surface_height(scon->surface),
                                         flags);
    if (scon->opengl) {
        const char *driver = "opengl";

        if (scon->opts->gl == DISPLAY_GL_MODE_ES) {
            driver = "opengles2";
        }

        SDL_SetHint(SDL_HINT_RENDER_DRIVER, driver);
        SDL_SetHint(SDL_HINT_RENDER_BATCHING, "1");

        scon->winctx = SDL_GL_CreateContext(scon->real_window);
        SDL_GL_SetSwapInterval(0);
    } else {
        /* The SDL renderer is only used by sdl2-2D, when OpenGL is disabled */
        scon->real_renderer = SDL_CreateRenderer(scon->real_window, -1, 0);
    }"""

new_wc = """#ifdef CONFIG_OPENGL
    /* Always enable SDL_WINDOW_OPENGL + Desktop GL 2.1 context profile while
     * keeping SDL2's native color/depth/stencil/MSAA EGLConfig attributes
     * completely invariant across KMSDRM_CreateSurfaces / GL_CreateRenderer! */
    flags |= SDL_WINDOW_OPENGL;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
#endif

    scon->real_window = SDL_CreateWindow("", SDL_WINDOWPOS_UNDEFINED,
                                         SDL_WINDOWPOS_UNDEFINED,
                                         surface_width(scon->surface),
                                         surface_height(scon->surface),
                                         flags);
    if (scon->opengl) {
        const char *driver = "opengl";

        if (scon->opts->gl == DISPLAY_GL_MODE_ES) {
            driver = "opengles2";
        }

        SDL_SetHint(SDL_HINT_RENDER_DRIVER, driver);
        SDL_SetHint(SDL_HINT_RENDER_BATCHING, "1");

        scon->winctx = SDL_GL_CreateContext(scon->real_window);
        SDL_GL_SetSwapInterval(0);
    } else {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, 0);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
        SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
        scon->real_renderer = SDL_CreateRenderer(scon->real_window, -1, 0);
    }"""
assert old_wc in csdl, "sdl2_window_create block not found"
csdl = csdl.replace(old_wc, new_wc, 1)

old_wr = """void sdl2_window_resize(struct sdl2_console *scon)
{
    if (!scon->real_window) {
        return;
    }"""
new_wr = """void sdl2_window_resize(struct sdl2_console *scon)
{
    if (!scon->real_window || gui_fullscreen) {
        return;
    }"""
assert old_wr in csdl, "sdl2_window_resize not found"
csdl = csdl.replace(old_wr, new_wr, 1)

old_restart = "static void sdl_gui_restart(struct sdl2_console *scon, SDL_Surface *icon)"
new_restart = "static G_GNUC_UNUSED void sdl_gui_restart(struct sdl2_console *scon, SDL_Surface *icon)"
assert old_restart in csdl, "sdl_gui_restart not found"
csdl = csdl.replace(old_restart, new_restart, 1)

i_fx0 = csdl.index("static void wndproc_fxui_stat(struct sdl_console_cb *s)")
i_fx1 = csdl.index("void mesa_cursor_define(")
new_fx = """int glwnd_ready(void);
int mesa_has_active_context(void);
void mesa_ensure_2d_released(void);
static void sched_wndproc(void *opaque);

static void xp3d_apply_default_gl_attribs(int alpha, int msaa)
{
    /* Keep KMSDRM EGLConfig attributes (color/depth/stencil/MSAA) untouched so
     * SDL_EGL_CreateSurface -> SDL_EGL_ChooseConfig always selects the exact
     * same EGLConfig across 2D SDL_Renderer and 3D mesapt/glidept contexts. */
    (void)alpha;
    (void)msaa;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
}

void mesa_ensure_2d_released(void)
{
    struct sdl_console_cb *s = &scon_cb;
    if (!s->scon) {
        s->scon = &sdl2_console[0];
    }
    /* Cancel any pending delayed 2D-restore timer (e.g. armed by a prior
     * WineD3D probe context's MGLDeleteContext) so wndproc_fxui_stat cannot
     * recreate SDL_Renderer while a new 3D context is active! */
    if (s->ts && s->res == -1 && !s->render_pause) {
        timer_del(s->ts);
    }
    s->render_pause = 1;
    if (s->scon->dcl.con) {
        graphic_hw_passthrough(s->scon->dcl.con, true);
    }
    if (qatomic_read(&s->scon->real_renderer) != NULL ||
        qatomic_read(&s->scon->texture) != NULL) {
        if (!xp3d_have_ui_tid || pthread_equal(pthread_self(), xp3d_ui_tid)) {
            if (s->scon->texture) {
                SDL_DestroyTexture(s->scon->texture);
                s->scon->texture = NULL;
            }
            if (s->scon->real_renderer) {
                SDL_DestroyRenderer(s->scon->real_renderer);
                s->scon->real_renderer = NULL;
            }
            if (s->scon->real_window) {
                SDL_GL_MakeCurrent(s->scon->real_window, NULL);
            }
        } else {
            /* Never call SDL_DestroyRenderer from a KVM vCPU thread: ask the UI
             * thread to tear down real_renderer and yield BQL briefly until it
             * completes. */
            bool had_bql = bql_locked();
            int64_t deadline;
            s->res = -1;
            if (!s->ts) {
                s->ts = timer_new_ms(QEMU_CLOCK_REALTIME, &sched_wndproc, s);
            }
            timer_mod(s->ts, qemu_clock_get_ms(QEMU_CLOCK_REALTIME));
            qemu_notify_event();
            if (had_bql) {
                bql_unlock();
            }
            deadline = g_get_monotonic_time() + 500000;
            while ((qatomic_read(&s->scon->real_renderer) != NULL ||
                    qatomic_read(&s->scon->texture) != NULL) &&
                   g_get_monotonic_time() < deadline) {
                g_usleep(1000);
            }
            if (had_bql) {
                bql_lock();
            }
        }
    }
}

static void wndproc_fxui_stat(struct sdl_console_cb *s)
{
    if (s->render_pause) {
        if (s->scon->texture) {
            SDL_DestroyTexture(s->scon->texture);
            s->scon->texture = NULL;
        }
        if (s->scon->real_renderer) {
            SDL_DestroyRenderer(s->scon->real_renderer);
            s->scon->real_renderer = NULL;
        }
        if (s->scon->real_window) {
            SDL_GL_MakeCurrent(s->scon->real_window, NULL);
        }
    } else {
        if (s->scon->winctx || mesa_has_active_context()) {
            s->render_pause = 1;
            return;
        }
        if (s->scon->real_window) {
            SDL_GL_MakeCurrent(s->scon->real_window, NULL);
        }
        xp3d_apply_default_gl_attribs(0, 0);
        if (!s->scon->real_renderer && s->scon->real_window) {
            s->scon->real_renderer = SDL_CreateRenderer(s->scon->real_window, -1, 0);
        }
        sdl2_2d_switch(&s->scon->dcl, s->scon->surface);
        if (!gui_fullscreen && s->scon->real_window) {
            SDL_SetWindowPosition(s->scon->real_window, s->scon->x, s->scon->y);
        }
        if (s->scon->real_window) {
            SDL_GL_MakeCurrent(s->scon->real_window, NULL);
        }
    }
}

static void wndproc_fxui_prepare(struct sdl_console_cb *s)
{
    s->render_pause = 1;
    if (s->scon->dcl.con) {
        graphic_hw_passthrough(s->scon->dcl.con, true);
    }
    if (s->scon->texture) {
        SDL_DestroyTexture(s->scon->texture);
        s->scon->texture = NULL;
    }
    if (s->scon->real_renderer) {
        SDL_DestroyRenderer(s->scon->real_renderer);
        s->scon->real_renderer = NULL;
    }
    if (s->scon->real_window) {
        SDL_GL_MakeCurrent(s->scon->real_window, NULL);
    }

    xp3d_apply_default_gl_attribs(s->alpha, s->msaa);
    s->hnwnd = NULL;

    if (s->opaque) {
        if (!s->scon->winctx) {
            s->scon->winctx = SDL_GL_CreateContext(s->scon->real_window);
        }
        if (!s->scon->winctx) {
            error_report("glidept SDL_GL_CreateContext failed: %s", SDL_GetError());
        }
        SDL_GL_MakeCurrent(s->scon->real_window, NULL);
    } else {
        if (s->scon->winctx) {
            SDL_GL_MakeCurrent(s->scon->real_window, NULL);
            SDL_GL_DeleteContext(s->scon->winctx);
            s->scon->winctx = NULL;
        }
        /* NOTE: fn(cwnd_mesagl) sets wnd_ready = 1 so the vCPU thread wakes
         * immediately and creates/binds ctx[0]. Do NOT call SDL_GL_MakeCurrent
         * on real_window after fn() returns! */
        if (s->cwnd_fn) {
            void (*fn)(void *, void *, void *) = s->cwnd_fn;
            s->cwnd_fn = NULL;
            fn(s->scon->real_window, s->hnwnd, s->opaque);
        }
    }
}

static void wndproc_fxui_release(struct sdl_console_cb *s)
{
    if (s->scon->real_window) {
        SDL_GL_MakeCurrent(s->scon->real_window, NULL);
    }
    if (s->scon->winctx) {
        SDL_GL_DeleteContext(s->scon->winctx);
        s->scon->winctx = NULL;
    }
    xp3d_apply_default_gl_attribs(0, 0);
    if (!s->scon->real_renderer && s->scon->real_window) {
        s->scon->real_renderer = SDL_CreateRenderer(s->scon->real_window, -1, 0);
    }
    s->render_pause = 0;
    if (s->scon->dcl.con) {
        graphic_hw_passthrough(s->scon->dcl.con, false);
    }
    sdl2_2d_switch(&s->scon->dcl, s->scon->surface);
    if (s->scon->real_window) {
        SDL_GL_MakeCurrent(s->scon->real_window, NULL);
    }
    if (s->ts) {
        timer_del(s->ts);
        timer_free(s->ts);
        s->ts = NULL;
    }
}

static void sched_wndproc(void *opaque)
{
    struct sdl_console_cb *s = opaque;

    if (s->res == -1) {
        wndproc_fxui_stat(s);
    } else if (s->gui_saved_res) {
        wndproc_fxui_prepare(s);
    } else {
        wndproc_fxui_release(s);
    }
    if (s->res > 0 && !gui_fullscreen && s->scon->real_window) {
        SDL_SetWindowSize(s->scon->real_window, (s->res & 0xFFFFU), (s->res >> 0x10));
    }
    if (s->scon && s->scon->dcl.con) {
        graphic_hw_passthrough(s->scon->dcl.con, s->render_pause);
    }
}

static int sdl_gui_fullscreen(int *sizev, const char *feat)
{
    struct sdl_console_cb *s = &scon_cb;

    sdl_display_valid(feat);
    s->scon = &sdl2_console[0];
    if (sizev) {
        sizev[0] = surface_width(s->scon->surface);
        sizev[1] = surface_height(s->scon->surface);
        if (!memcmp(feat, "mesapt", sizeof("mesapt"))) {
            SDL_GL_GetDrawableSize(s->scon->real_window, &sizev[2], &sizev[3]);
        }
    }
    return gui_fullscreen;
}

static void sdl_renderer_stat(const int activate, const char *feat)
{
    struct sdl_console_cb *s = &scon_cb;

    sdl_display_valid(feat);
    s->scon = &sdl2_console[0];
    s->res = -1;
    s->render_pause = activate;

    if (!s->ts) {
        s->ts = timer_new_ms(QEMU_CLOCK_REALTIME, &sched_wndproc, s);
    }
    if (activate) {
        timer_mod(s->ts, qemu_clock_get_ms(QEMU_CLOCK_REALTIME));
    } else {
        int delay_ms = glwnd_ready() ? 1500 : 350;
        timer_mod(s->ts, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + delay_ms);
    }
}

void glide_prepare_window(uint32_t res, int msaa, void *opaque, void *cwnd_fn)
{
    int scr_w = 0, scr_h = 0;
    struct sdl_console_cb *s = &scon_cb;

    sdl_display_valid("glidept");
    s->scon = &sdl2_console[0];
    s->opaque = opaque;
    s->cwnd_fn = (void (*)(void *, void *, void *))cwnd_fn;
    if (s->render_pause && mesa_has_active_context()) {
        s->glide_on_mesa = 1;
        s->gui_saved_res = 0;
    } else {
        s->glide_on_mesa = 0;
        SDL_GetWindowSize(s->scon->real_window, &scr_w, &scr_h);
        if (scr_w <= 0) {
            scr_w = 640;
        }
        if (scr_h <= 0) {
            scr_h = 480;
        }
        s->gui_saved_res = ((scr_h & 0x7FFFU) << 0x10) | scr_w;
        s->res = res;
        s->msaa = msaa;
        s->alpha = 1;
        if (!s->ts) {
            s->ts = timer_new_ms(QEMU_CLOCK_REALTIME, &sched_wndproc, s);
        }
        timer_mod(s->ts, qemu_clock_get_ms(QEMU_CLOCK_REALTIME));
    }
}

void glide_release_window(void *opaque, void *cwnd_fn)
{
    struct sdl_console_cb *s = &scon_cb;

    sdl_display_valid("glidept");
    s->scon = &sdl2_console[0];
    s->opaque = opaque;
    s->cwnd_fn = (void (*)(void *, void *, void *))cwnd_fn;
}

int glide_window_stat(const int activate)
{
    int stat;
    struct sdl_console_cb *s = &scon_cb;

    if (activate) {
        if (s->scon && s->scon->winctx) {
            int scr_w = 0, scr_h = 0;
            SDL_GetWindowSize(s->scon->real_window, &scr_w, &scr_h);
            if (SDL_GL_MakeCurrent(s->scon->real_window, s->scon->winctx)) {
                fprintf(stderr, "glide_window_stat MakeCurrent: %s\\n", SDL_GetError());
            }
            stat = ((scr_h & 0x7FFFU) << 0x10) | scr_w;
            if (s->cwnd_fn) {
                void (*fn)(void *, void *, void *) = s->cwnd_fn;
                s->cwnd_fn = NULL;
                fn(s->scon->real_window, s->hnwnd, s->opaque);
            }
        } else {
            stat = 1;
        }
    } else {
        if (s->cwnd_fn) {
            void (*fn)(void *, void *, void *) = s->cwnd_fn;
            s->cwnd_fn = NULL;
            fn(s->scon->real_window, s->hnwnd, s->opaque);
            if (s->scon && s->scon->real_window) {
                SDL_GL_MakeCurrent(s->scon->real_window, NULL);
            }
            if (s->glide_on_mesa) {
                s->glide_on_mesa = 0;
                return 0;
            }
            s->res = s->gui_saved_res;
            s->gui_saved_res = 0;
            if (!s->ts) {
                s->ts = timer_new_ms(QEMU_CLOCK_REALTIME, &sched_wndproc, s);
            }
            timer_mod(s->ts, qemu_clock_get_ms(QEMU_CLOCK_REALTIME));
            return 1;
        }
        stat = (s->scon && s->scon->winctx) ? 1 : 0;
    }
    return stat;
}

int glide_gui_fullscreen(int *width, int *height)
{
    int ret, v[2];
    ret = sdl_gui_fullscreen(v, "glidept");
    if (width) {
        *width = v[0];
    }
    if (height) {
        *height = v[1];
    }
    return ret;
}

void glide_renderer_stat(const int activate)
{
    sdl_renderer_stat(activate, "glidept");
}

void mesa_renderer_stat(const int activate)
{
    struct sdl_console_cb *s = &scon_cb;
    sdl_renderer_stat(activate, "mesapt");
    if (s->glide_on_mesa && !activate) {
        glide_renderer_stat(1);
    }
}

void mesa_prepare_window(int msaa, int alpha, int scale_x, void *cwnd_fn)
{
    int scr_w = 0, scr_h = 0;
    struct sdl_console_cb *s = &scon_cb;

    sdl_display_valid("mesapt");
    s->scon = &sdl2_console[0];
    s->msaa = msaa;
    s->alpha = alpha;
    s->opaque = 0;
    s->cwnd_fn = (void (*)(void *, void *, void *))cwnd_fn;

    SDL_GetWindowSize(s->scon->real_window, &scr_w, &scr_h);
    if (scr_w <= 0) {
        scr_w = 640;
    }
    if (scr_h <= 0) {
        scr_h = 480;
    }
    s->gui_saved_res = ((scr_h & 0x7FFFU) << 0x10) | scr_w;
    s->res = (scale_x > 0) ? ((((int)(scale_x * ((1.f * scr_h) / scr_w)) & 0x7FFFU) << 0x10) | scale_x) : 0;

    if (!s->ts) {
        s->ts = timer_new_ms(QEMU_CLOCK_REALTIME, &sched_wndproc, s);
    }
    timer_mod(s->ts, qemu_clock_get_ms(QEMU_CLOCK_REALTIME));
}

void mesa_release_window(void)
{
    struct sdl_console_cb *s = &scon_cb;

    sdl_display_valid("mesapt");
    s->scon = &sdl2_console[0];
    s->res = 0;
    s->opaque = 0;
    s->cwnd_fn = 0;
    s->gui_saved_res = 0;

    if (guest_sprite) {
        SDL_FreeCursor(guest_sprite);
    }
    guest_sprite = SDL_CreateSystemCursor(0);

    if (!s->ts) {
        s->ts = timer_new_ms(QEMU_CLOCK_REALTIME, &sched_wndproc, s);
    }
    timer_mod(s->ts, qemu_clock_get_ms(QEMU_CLOCK_REALTIME));
}

"""
csdl = csdl[:i_fx0] + new_fx + csdl[i_fx1:]
open(psdl, "w").write(csdl)

# 3. Patch hw/mesa/mglcntx_sdlgl.c for zero-X11 KMSDRM + WineD3D context attributes & sharing
sdlgl_path = os.path.join(qsrc, "hw/mesa/mglcntx_sdlgl.c")
sc = open(sdlgl_path, "r").read()
sc = sc.replace("#include <GL/glx.h>\n", "")

old_valid = """#define GL_CONTEXT_VALID() \\
    do { \\
        if (!ctx[0]) { \\
            ctx[0] = SDL_GL_GetCurrentContext(); \\
            if (!ctx[0]) { \\
                ctx[0] = SDL_GL_CreateContext(window); \\
                self_ctx = (ctx[0])? 1:0; \\
            } \\
        } \\"""
new_valid = """void mesa_ensure_2d_released(void);
int mesa_has_active_context(void);
#define GL_CONTEXT_VALID() \\
    do { \\
        if (!ctx[0]) { \\
            mesa_ensure_2d_released(); \\
            ctx[0] = SDL_GL_GetCurrentContext(); \\
            if (!ctx[0]) { \\
                ctx[0] = SDL_GL_CreateContext(window); \\
                self_ctx = (ctx[0])? 1:0; \\
            } \\
        } \\"""
assert old_valid in sc, "GL_CONTEXT_VALID not found"
sc = sc.replace(old_valid, new_valid, 1)

old_start = "#define GL_RENDER_TEXTURE_STR \\\n    \"WGL_ARB_pbuffer"
old_end   = "#endif /* CONFIG_LINUX */"
i0 = sc.index(old_start)
i1 = sc.index(old_end, i0)
pure_sdl_pbuf = """#define GL_RENDER_TEXTURE_STR
#define GL_RENDER_TEXTURE_VAR
#define GL_PBUFFER_CONTEXT(x) { /* Pbuffer unsupported on pure KMSDRM/EGL; FBOs used */ }
#define GL_TEXIMAGE_BIND(x) \\
    (void)PbufferGLBinding(GL_NONE); \\
    (void)PbufferGLAttrib(GL_NONE); \\
    (void)x
#define GL_PBUFFER_CREATE(x) \\
    DPRINTF("Unsupported %s", "wglCreatePbufferARB"); argsp[0] = 0
#define GL_PBUFFER_DESTROY(x) \\
    DPRINTF("Unsupported %s", "wglDestroyPbufferARB"); argsp[0] = 0
#define GL_RESET_BASE_ATTRIBS() \\
    do { \\
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, 0); \\
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2); \\
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1); \\
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0); \\
        SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0); \\
    } while(0)
#define GL_DELETECONTEXT(x) \\
    do { \\
        if (x) { \\
            if (window && SDL_GL_GetCurrentContext() == (x)) \\
                SDL_GL_MakeCurrent(window, NULL); \\
            SDL_GL_DeleteContext(x); \\
            (x) = 0; \\
        } \\
    } while(0)
#define GL_CONTEXTATTRIB(x) \\
    do { \\
        int major, minor, pfmsk, flags; \\
        GL_RESET_BASE_ATTRIBS(); \\
        major = LookupAttribArray((const int *)&argsp[2], WGL_CONTEXT_MAJOR_VERSION_ARB); \\
        minor = LookupAttribArray((const int *)&argsp[2], WGL_CONTEXT_MINOR_VERSION_ARB); \\
        pfmsk = LookupAttribArray((const int *)&argsp[2], WGL_CONTEXT_PROFILE_MASK_ARB); \\
        flags = LookupAttribArray((const int *)&argsp[2], WGL_CONTEXT_FLAGS_ARB); \\
        if (major) { \\
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, major); \\
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, minor); \\
        } \\
        if (pfmsk) \\
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, pfmsk); \\
        if (flags) \\
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, flags); \\
    } while(0)
#define GL_CREATECONTEXT(x) \\
    do { \\
        (x) = SDL_GL_CreateContext(window); \\
    } while(0)
"""
sc = sc[:i0] + pure_sdl_pbuf + sc[i1:]

old_helpers = "int glwnd_ready(void) { return qatomic_read(&wnd_ready); }"
new_helpers = """int glwnd_ready(void) { return qatomic_read(&wnd_ready); }

int mesa_has_active_context(void)
{
    int i;
    for (i = 0; i < MAX_LVLCNTX; i++) {
        if (ctx[i]) {
            return 1;
        }
    }
    return 0;
}"""
assert old_helpers in sc, "glwnd_ready not found"
sc = sc.replace(old_helpers, new_helpers, 1)

i_dr0 = sc.index("void MGLDeleteContext(int level)")
i_dr1 = sc.index("int MGLSwapBuffers(void)")
new_dr = """void MGLDeleteContext(int level)
{
    int n = (level)? ((level % MAX_LVLCNTX)? (level % MAX_LVLCNTX):1):level;
    if (n) {
        GL_DELETECONTEXT(ctx[n]);
    }
    else {
        int i;
        if (window) {
            SDL_GL_MakeCurrent(window, NULL);
        }
        for (i = MAX_LVLCNTX; i > 0;) {
            if (ctx[--i]) {
                GL_DELETECONTEXT(ctx[i]);
            }
        }
        self_ctx = 0;
        CompareAttribArray(NULL);
        GL_RESET_BASE_ATTRIBS();
        MesaBlitFree();
        MGLActivateHandler(0, 0);
    }
}

void MGLWndRelease(void)
{
    if (window) {
        int i;
        SDL_GL_MakeCurrent(window, NULL);
        for (i = MAX_LVLCNTX; i > 0;) {
            if (ctx[--i]) {
                GL_DELETECONTEXT(ctx[i]);
            }
        }
        GL_RESET_BASE_ATTRIBS();
        MesaInitGammaRamp();
        qatomic_set(&wnd_ready, 0);
        mesa_release_window();
        CompareAttribArray(NULL);
        ctx[0] = 0;
        self_ctx = 0;
        window = 0;
    }
}

int MGLCreateContext(uint32_t gDC)
{
    int i, ret;
    i = gDC & (MAX_PBUFFER - 1);
    if (gDC == ((MESAGL_HPBDC & 0xFFFFFFF0U) | i)) {
        ret = 0;
    }
    else {
        mesa_ensure_2d_released();
        if (window) {
            SDL_GL_MakeCurrent(window, NULL);
        }
        for (i = MAX_LVLCNTX; i > 1;) {
            if (ctx[--i]) {
                GL_DELETECONTEXT(ctx[i]);
            }
        }
        if (!ctx[0]) {
            GL_RESET_BASE_ATTRIBS();
            GL_CREATECONTEXT(ctx[0]);
            if (window) {
                SDL_GL_MakeCurrent(window, NULL);
            }
        }
        ret = (ctx[0])? 0:1;
    }
    return ret;
}

int MGLMakeCurrent(uint32_t cntxRC, int level)
{
    int n = (level)? ((level % MAX_LVLCNTX)? (level % MAX_LVLCNTX):1):level;
    uint32_t i = cntxRC & (MAX_PBUFFER - 1);
    if (cntxRC == 0) {
        if (window) {
            SDL_GL_MakeCurrent(window, NULL);
        }
        return 0;
    }
    if (cntxRC == (MESAGL_MAGIC - n)) {
        SDL_GLContext target = ctx[n] ? ctx[n] : ctx[0];
        if (!target || !window) {
            return 1;
        }
        mesa_ensure_2d_released();
        if (SDL_GL_MakeCurrent(window, target)) {
            DPRINTF("SDL_GL_MakeCurrent(lvl=%d) failed: %s", n, SDL_GetError());
            return 1;
        }
        InitMesaGLExt();
        wrContextSRGB(ContextUseSRGB());
        if (ContextVsyncOff()) {
            const int val = 0;
            SDL_GL_SetSwapInterval(val);
        }
        MGLActivateHandler(1, 0);
    }
    if (cntxRC == (((MESAGL_MAGIC & 0xFFFFFFFU) << 4) | i))
        GL_PBUFFER_CONTEXT(i);

    return 0;
}

"""
sc = sc[:i_dr0] + new_dr + sc[i_dr1:]

old_wgl_attr = """    FUNCP_HANDLER("wglCreateContextAttribsARB") {
        do {
            uint32_t i, ret;
            for (i = 0; ((i < MAX_LVLCNTX) && ctx[i]); i++);
            argsp[1] = (argsp[0])? i:0;
            if (argsp[1] == 0) {
                SDL_GL_MakeCurrent(window, NULL);
                if (CompareAttribArray((const int *)&argsp[2])) {
                    GL_DELETECONTEXT(ctx[0]);
                    GL_CONTEXTATTRIB(ctx[0]);
                    GL_CREATECONTEXT(ctx[0]);
                }
                ret = (ctx[0])? 1:0;
            }
            else {
                if (i == MAX_LVLCNTX) {
                    for (i = 1; i < (MAX_LVLCNTX - 1); i++)
                        ctx[i] = ctx[i + 1];
                    argsp[1] = i;
                }
                ret = (ctx[0])? 1:0;
            }
            argsp[0] = ret;
            return;
        } while(0);
    }"""

new_wgl_attr = """    FUNCP_HANDLER("wglCreateContextAttribsARB") {
        do {
            uint32_t i, ret;
            for (i = 0; ((i < MAX_LVLCNTX) && ctx[i]); i++);
            argsp[1] = (argsp[0])? i:0;
            if (argsp[1] == 0) {
                mesa_ensure_2d_released();
                SDL_GL_MakeCurrent(window, NULL);
                if (!ctx[0] || CompareAttribArray((const int *)&argsp[2])) {
                    for (i = MAX_LVLCNTX; i > 0;) {
                        if (ctx[--i]) {
                            GL_DELETECONTEXT(ctx[i]);
                        }
                    }
                    GL_CONTEXTATTRIB(ctx[0]);
                    GL_CREATECONTEXT(ctx[0]);
                    SDL_GL_MakeCurrent(window, NULL);
                }
                ret = (ctx[0])? 1:0;
            }
            else {
                SDL_GLContext prev_ctx = SDL_GL_GetCurrentContext();
                SDL_GLContext share_src;
                mesa_ensure_2d_released();
                if (i == MAX_LVLCNTX) {
                    if (prev_ctx == ctx[1]) {
                        prev_ctx = NULL;
                    }
                    GL_DELETECONTEXT(ctx[1]);
                    for (i = 1; i < (MAX_LVLCNTX - 1); i++)
                        ctx[i] = ctx[i + 1];
                    ctx[MAX_LVLCNTX - 1] = 0;
                    argsp[1] = i;
                }
                share_src = ctx[i - 1] ? ctx[i - 1] : ctx[0];
                if (share_src && window) {
                    SDL_GL_MakeCurrent(window, share_src);
                    GL_CONTEXTATTRIB(ctx[i]);
                    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
                    GL_CREATECONTEXT(ctx[i]);
                    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
                    SDL_GL_MakeCurrent(window, prev_ctx);
                }
                ret = (ctx[i])? 1:0;
            }
            argsp[0] = ret;
            return;
        } while(0);
    }"""
assert old_wgl_attr in sc, "wglCreateContextAttribsARB not found"
sc = sc.replace(old_wgl_attr, new_wgl_attr, 1)
open(sdlgl_path, "w").write(sc)

top_meson = os.path.join(qsrc, "meson.build")
tm = open(top_meson, "r").read()
tm = tm.replace("['-ldl', '-lX11', '-lXxf86vm', '-lGL']", "['-ldl', '-lGL']")
open(top_meson, "w").write(tm)

subprocess.run(["bash", "../scripts/sign_commit"], cwd=qsrc, check=True)
if use_inc:
    real_qsrc = os.path.join(real_qfx_dir, f"qemu-{qver}")
    changed = 0
    for top in ["accel", "hw", "include", "system", "target", "ui"]:
        for root, _, files in os.walk(os.path.join(qsrc, top)):
            rel = os.path.relpath(root, qsrc)
            dst_root = os.path.join(real_qsrc, rel)
            os.makedirs(dst_root, exist_ok=True)
            for fn in files:
                sp = os.path.join(root, fn)
                if os.path.islink(sp):
                    continue
                dp = os.path.join(dst_root, fn)
                if not os.path.exists(dp) or not filecmp.cmp(sp, dp, shallow=False):
                    shutil.copy2(sp, dp)
                    changed += 1
    for fn in ["meson.build"]:
        sp = os.path.join(qsrc, fn)
        dp = os.path.join(real_qsrc, fn)
        if not os.path.exists(dp) or not filecmp.cmp(sp, dp, shallow=False):
            shutil.copy2(sp, dp)
            changed += 1
    open(os.path.join(real_qsrc, ".xp3d_patched"), "w").write(patch_stamp + "\n")
    print(f"[OK] Incrementally synced {changed} changed files into QEMU {qver} ({patch_stamp})!")
else:
    open(os.path.join(qsrc, ".xp3d_patched"), "w").write(patch_stamp + "\n")
    print("[OK] Patched QEMU", qver, f"with zero-X11 SDL2 KMSDRM + WineD3D/Glide lifecycle fixes ({patch_stamp})!")
PYPATCH
        rm -rf "$C$QFX_REL/qpatch_tmp"
    fi

    mkdir -p "$C$QFX_REL/qemu-build"
    if [ ! -f "$C$QFX_REL/qemu-build/build.ninja" ]; then
        echo "[*] Configuring qemu-system-i386 (${NJOBS} threads)..."
        run_in_alpine sh -c "cd '$QFX_REL/qemu-build' && \
            '../qemu-3dfx/qemu-${QEMU_VER}/configure' \
                --prefix=/usr \
                --target-list=i386-softmmu \
                --extra-ldflags='-Wl,-z,stack-size=8388608' \
                --enable-kvm \
                --enable-tcg \
                --enable-sdl \
                --enable-opengl \
                --enable-slirp \
                --enable-vnc \
                --audio-drv-list=alsa \
                --disable-docs \
                --disable-guest-agent \
                --disable-tools \
                --disable-tpm \
                --disable-gtk \
                --disable-vte \
                --disable-curses \
                --disable-iconv \
                --disable-vnc-sasl \
                --disable-vnc-jpeg \
                --disable-png \
                --disable-spice \
                --disable-smartcard \
                --disable-usb-redir \
                --disable-plugins \
                --disable-qom-cast-debug \
                --disable-debug-info"
    fi
    echo "[*] Compiling qemu-system-i386 via Ninja (${NJOBS} threads)..."
    run_in_alpine sh -c "cd '$QFX_REL/qemu-build' && \
        ninja -j${NJOBS} qemu-system-i386 && \
        strip --strip-unneeded qemu-system-i386 && \
        cp -f qemu-system-i386 '$QFX_REL/installed_bins/qemu-system-i386'"
fi
ls -lh "$C$QFX_REL/installed_bins/qemu-system-i386"
run_in_alpine "$QFX_REL/installed_bins/qemu-system-i386" --version

# ============================================================================
# Helper: copy kernel modules and transitive dependencies into a target root
# ============================================================================
copy_mod_tree() {
    DEST_ROOT="$1"
    shift
    for mod in "$@"; do
        PATHS=$(run_in_alpine modprobe -S "$KVER" --show-depends "$mod" 2>/dev/null | awk '/^insmod / {print $2}' || true)
        for p in $PATHS; do
            rel="${p#/}"
            src="$C/$rel"
            if [ -f "$src" ]; then
                dst_dir="$DEST_ROOT/$(dirname "$rel")"
                mkdir -p "$dst_dir"
                case "$src" in
                    *.ko.gz)
                        base_ko=$(basename "${rel%.gz}")
                        run_in_alpine gzip -dc "/$rel" > "$dst_dir/$base_ko"
                        ;;
                    *.ko.zst)
                        base_ko=$(basename "${rel%.zst}")
                        run_in_alpine zstd -dc "/$rel" > "$dst_dir/$base_ko"
                        ;;
                    *)
                        cp -f "$src" "$dst_dir/"
                        ;;
                esac
            fi
        done
    done
}

# ============================================================================
# 5. Build Stage-1 Tiny Initramfs (mounts USB OR 2-partition internal eMMC!)
# ============================================================================
echo "[*] [5/7] Assembling Stage-1 embedded initramfs (USB & 8 GB eMMC discovery)..."
mkdir -p "$STAGE1/bin" "$STAGE1/sbin" "$STAGE1/lib" "$STAGE1/usr/bin" "$STAGE1/usr/sbin" \
         "$STAGE1/proc" "$STAGE1/sys" "$STAGE1/dev" "$STAGE1/run" \
         "$STAGE1/mnt/usb" "$STAGE1/mnt/esp" "$STAGE1/sqfs"

for bin in /bin/busybox /bin/kmod /sbin/blkid; do
    for dep in $(run_in_alpine lddtree -l "$bin" 2>/dev/null | sort -u); do
        mkdir -p "$STAGE1$(dirname "$dep")"
        cp -Lf "$C$dep" "$STAGE1$dep"
    done
done
run_in_alpine /bin/busybox --list | while read -r app; do
    if [ ! -e "$STAGE1/bin/$app" ] && [ ! -e "$STAGE1/sbin/$app" ]; then
        ln -sf busybox "$STAGE1/bin/$app"
    fi
done
ln -sf /bin/kmod "$STAGE1/sbin/modprobe"
ln -sf /bin/kmod "$STAGE1/sbin/depmod"

copy_mod_tree "$STAGE1" \
    ehci-pci ehci-hcd xhci-pci xhci-hcd uhci-hcd ohci-pci \
    usb-storage uas sd_mod sr_mod scsi_mod \
    usbhid hid-generic hid evdev mousedev \
    hid-logitech hid-logitech-dj hid-logitech-hidpp hid-multitouch hid-microsoft hid-apple \
    hid-cherry hid-lenovo hid-kensington hid-razer hid-sony uhid \
    mmc_core mmc_block sdhci sdhci-acpi sdhci-pci sdhci-pltfm \
    virtio_pci virtio_blk virtio_scsi virtio_input \
    vfat fat exfat ext4 nls_cp437 nls_iso8859_1 nls_utf8 nls_ascii \
    efivarfs loop squashfs

cp -f "$C/lib/modules/$KVER/modules.order" "$STAGE1/lib/modules/$KVER/" 2>/dev/null || true
cp -f "$C/lib/modules/$KVER/modules.builtin"* "$STAGE1/lib/modules/$KVER/" 2>/dev/null || true
run_in_alpine depmod -b "$STAGE1_REL" "$KVER"

cat > "$STAGE1/init" << 'EOF'
#!/bin/sh
export PATH=/sbin:/usr/sbin:/bin:/usr/bin

mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev 2>/dev/null || mount -t tmpfs dev /dev
mkdir -p /dev/pts /dev/shm /run /mnt/usb /mnt/esp /sqfs /etc /var/run
mount -t devpts devpts /dev/pts
mount -t tmpfs -o size=32M tmpfs /run
echo 3 > /proc/sys/kernel/printk 2>/dev/null || true

echo "[XpLinux-3D] Loading USB, Bay Trail eMMC, Input, and FAT32/exFAT/SquashFS drivers..."
for m in ehci-pci xhci-pci uhci-hcd usb-storage uas sd_mod mmc_block sdhci-acpi sdhci-pci \
         virtio_pci virtio_blk virtio_input usbhid hid-generic evdev \
         nls_cp437 nls_iso8859_1 nls_utf8 vfat exfat ext4 efivarfs loop squashfs; do
    modprobe "$m" 2>/dev/null || true
done

if [ -d /sys/firmware/efi/efivars ]; then
    mount -t efivarfs efivarfs /sys/firmware/efi/efivars 2>/dev/null || true
fi

find /sys/devices -name modalias -exec cat {} + 2>/dev/null | sort -u | xargs modprobe -a -q 2>/dev/null || true

tolower_str() {
    printf '%s' "$1" | tr 'A-Z' 'a-z'
}

get_cmdline_val() {
    key="$1"
    for tok in $(cat /proc/cmdline 2>/dev/null); do
        case "$tok" in
            "$key"=*)
                printf '%s' "${tok#*=}"
                return 0
                ;;
        esac
    done
    return 0
}

parent_disk_of() {
    bname=$(basename "$1")
    sysp=$(readlink -f "/sys/class/block/$bname" 2>/dev/null || true)
    if [ -f "/sys/class/block/$bname/partition" ] && [ -n "$sysp" ]; then
        echo "/dev/$(basename "$(dirname "$sysp")")"
    else
        echo "/dev/$bname"
    fi
}

disk_bus_of() {
    bname=$(basename "$1")
    sysp=$(readlink -f "/sys/class/block/$bname" 2>/dev/null || true)
    case "$sysp" in
        *usb*) echo "usb" ;;
        *mmc*) echo "mmc" ;;
        *)     echo "" ;;
    esac
}

try_mount_rw() {
    mount -t exfat -o rw,noatime "$1" "$2" 2>/dev/null || \
    mount -t vfat  -o rw,noatime,shortname=mixed "$1" "$2" 2>/dev/null || \
    mount -o rw,noatime "$1" "$2" 2>/dev/null
}

probe_dev_ids() {
    DEV_PARTUUID=""
    DEV_UUID=""
    DEV_LBA=""
    bname=$(basename "$1")
    if [ -r "/sys/class/block/$bname/start" ] && [ -r "/sys/class/block/$bname/size" ]; then
        DEV_LBA="$(cat "/sys/class/block/$bname/start" 2>/dev/null):$(cat "/sys/class/block/$bname/size" 2>/dev/null)"
    fi
    BLK_OUT=$(blkid -o export "$1" 2>/dev/null || true)
    OLD_IFS="$IFS"
    IFS='
'
    for kv in $BLK_OUT; do
        case "$kv" in
            PARTUUID=*) DEV_PARTUUID=$(tolower_str "${kv#PARTUUID=}") ;;
            UUID=*)     DEV_UUID=$(tolower_str "${kv#UUID=}") ;;
        esac
    done
    IFS="$OLD_IFS"
}

list_candidate_devs() {
    for d in /dev/sd[a-z][1-9]* /dev/sd[a-z] /dev/vd[a-z][1-9]* /dev/vd[a-z] \
             /dev/nvme[0-9]n[1-9]p[1-9]* /dev/mmcblk[0-9]p[1-9]*; do
        [ -b "$d" ] || continue
        case "$d" in
            *boot*|*rpmb*) continue ;;
        esac
        echo "$d"
    done
}

# Read booted ESP identity from kernel cmdline, volatile XpLinux3dBootEsp efivar, or systemd LoaderDevicePartUUID
BOOT_ESP_PARTUUID=$(tolower_str "$(get_cmdline_val xplinux_esp_partuuid)")
BOOT_ESP_UUID=$(tolower_str "$(get_cmdline_val xplinux_esp_uuid)")
BOOT_ESP_LBA=$(get_cmdline_val xplinux_esp_lba)
BOOT_BUS=$(tolower_str "$(get_cmdline_val xplinux_boot_bus)")

for evar in /sys/firmware/efi/efivars/XpLinux3dBootEsp-*; do
    [ -e "$evar" ] || continue
    elines=$(dd if="$evar" bs=1 skip=4 2>/dev/null | tr -d '\000\r' || true)
    chattr -i "$evar" 2>/dev/null || true
    rm -f "$evar" 2>/dev/null || true
    for el in $elines; do
        case "$el" in
            PARTUUID=*) [ -n "$BOOT_ESP_PARTUUID" ] || BOOT_ESP_PARTUUID=$(tolower_str "${el#PARTUUID=}") ;;
            UUID=*)     [ -n "$BOOT_ESP_UUID" ]     || BOOT_ESP_UUID=$(tolower_str "${el#UUID=}") ;;
            LBA=*)      [ -n "$BOOT_ESP_LBA" ]      || BOOT_ESP_LBA="${el#LBA=}" ;;
            BUS=*)      [ -n "$BOOT_BUS" ]          || BOOT_BUS=$(tolower_str "${el#BUS=}") ;;
        esac
    done
done

if [ -z "$BOOT_ESP_PARTUUID" ]; then
    for lvar in /sys/firmware/efi/efivars/LoaderDevicePartUUID-4a67b082-*; do
        [ -e "$lvar" ] || continue
        lp=$(dd if="$lvar" bs=1 skip=4 2>/dev/null | tr -d '\000\r\n ' | tr 'A-Z' 'a-z' || true)
        if [ -n "$lp" ]; then
            BOOT_ESP_PARTUUID="$lp"
            break
        fi
    done
fi

HAVE_BOOT_HINT=0
if [ -n "$BOOT_ESP_PARTUUID" ] || [ -n "$BOOT_ESP_UUID" ] || [ -n "$BOOT_ESP_LBA" ]; then
    HAVE_BOOT_HINT=1
    echo "[XpLinux-3D] Waiting for booted ESP (partuuid=${BOOT_ESP_PARTUUID:-none} uuid=${BOOT_ESP_UUID:-none} lba=${BOOT_ESP_LBA:-none} bus=${BOOT_BUS:-auto})..."
else
    echo "[XpLinux-3D] Searching USB & internal eMMC volumes for xplinux3d.sqfs..."
fi

FOUND_DEV=""
SQFS_PATH=""
ESP_MOUNTED_DEV=""

mount_boot_disk_from_esp() {
    esp_dev="$1"
    bdisk=$(parent_disk_of "$esp_dev")
    bdisk_bn=$(basename "$bdisk")

    # 1. Check sibling data partitions on the EXACT same physical disk first (2-partition ESP + Data layout)
    for sys_sib in "/sys/class/block/$bdisk_bn/${bdisk_bn}"*; do
        [ -f "$sys_sib/partition" ] || continue
        sib_bn=$(basename "$sys_sib")
        case "$sib_bn" in
            *boot*|*rpmb*) continue ;;
        esac
        sib_dev="/dev/$sib_bn"
        [ "$sib_dev" = "$esp_dev" ] && continue
        [ -b "$sib_dev" ] || mdev -s 2>/dev/null || true
        [ -b "$sib_dev" ] || continue
        if try_mount_rw "$sib_dev" /mnt/usb; then
            cand_sqfs=$(find /mnt/usb -maxdepth 3 -iname "xplinux3d.sqfs" 2>/dev/null | head -n 1)
            if [ -n "$cand_sqfs" ] && [ -f "$cand_sqfs" ]; then
                FOUND_DEV="$sib_dev"
                SQFS_PATH="$cand_sqfs"
                if try_mount_rw "$esp_dev" /mnt/esp; then
                    ESP_MOUNTED_DEV="$esp_dev"
                fi
                return 0
            fi
            umount /mnt/usb 2>/dev/null || true
        fi
    done

    # 2. Check the booted ESP itself (single-partition USB stick layout)
    if try_mount_rw "$esp_dev" /mnt/usb; then
        cand_sqfs=$(find /mnt/usb -maxdepth 3 -iname "xplinux3d.sqfs" 2>/dev/null | head -n 1)
        if [ -n "$cand_sqfs" ] && [ -f "$cand_sqfs" ]; then
            FOUND_DEV="$esp_dev"
            SQFS_PATH="$cand_sqfs"
            ESP_MOUNTED_DEV="$esp_dev"
            return 0
        fi
        umount /mnt/usb 2>/dev/null || true
    fi

    return 1
}

scan_fallback_volumes() {
    allow_mmc="$1"
    for dev in $(list_candidate_devs); do
        if [ "$allow_mmc" = "0" ]; then
            case "$dev" in
                /dev/mmcblk*) continue ;;
            esac
        fi
        if try_mount_rw "$dev" /mnt/usb; then
            cand_sqfs=$(find /mnt/usb -maxdepth 3 -iname "xplinux3d.sqfs" 2>/dev/null | head -n 1)
            if [ -n "$cand_sqfs" ] && [ -f "$cand_sqfs" ]; then
                FOUND_DEV="$dev"
                SQFS_PATH="$cand_sqfs"
                return 0
            fi
            umount /mnt/usb 2>/dev/null || true
        fi
    done
    return 1
}

for attempt in $(seq 1 40); do
    mdev -s 2>/dev/null || true
    if [ "$HAVE_BOOT_HINT" = "1" ]; then
        for dev in $(list_candidate_devs); do
            dev_bus=$(disk_bus_of "$dev")
            if [ -n "$BOOT_BUS" ] && [ -n "$dev_bus" ] && [ "$dev_bus" != "$BOOT_BUS" ] && [ "$attempt" -le 24 ]; then
                continue
            fi
            probe_dev_ids "$dev"
            IS_ESP_MATCH=0
            if [ -n "$BOOT_ESP_PARTUUID" ] && [ "$DEV_PARTUUID" = "$BOOT_ESP_PARTUUID" ]; then
                if [ -z "$BOOT_ESP_UUID" ] || [ -z "$DEV_UUID" ] || [ "$DEV_UUID" = "$BOOT_ESP_UUID" ]; then
                    IS_ESP_MATCH=1
                fi
            elif [ -z "$BOOT_ESP_PARTUUID" ] && [ -n "$BOOT_ESP_UUID" ] && [ "$DEV_UUID" = "$BOOT_ESP_UUID" ]; then
                IS_ESP_MATCH=1
            elif [ -n "$BOOT_ESP_UUID" ] && [ -z "$DEV_PARTUUID" ] && [ "$DEV_UUID" = "$BOOT_ESP_UUID" ]; then
                IS_ESP_MATCH=1
            elif [ -z "$BOOT_ESP_PARTUUID" ] && [ -z "$BOOT_ESP_UUID" ] && [ -n "$BOOT_ESP_LBA" ] && [ "$DEV_LBA" = "$BOOT_ESP_LBA" ]; then
                IS_ESP_MATCH=1
            fi
            if [ "$IS_ESP_MATCH" = "1" ] && mount_boot_disk_from_esp "$dev"; then
                break 2
            fi
        done
    else
        ALLOW_MMC=1
        if [ "$attempt" -le 12 ] && ls /sys/bus/usb/devices/usb* >/dev/null 2>&1; then
            ALLOW_MMC=0
        fi
        if scan_fallback_volumes "$ALLOW_MMC"; then
            break
        fi
    fi
    sleep 0.25
done

if [ -z "$FOUND_DEV" ] && [ "$HAVE_BOOT_HINT" = "1" ]; then
    echo "[XpLinux-3D] WARNING: Booted ESP hint did not match after 10s; falling back to volume scan..."
    scan_fallback_volumes 1 || true
fi

if [ -z "$FOUND_DEV" ]; then
    echo "[!] FATAL: Could not locate volume with EFI/LINUX3D/xplinux3d.sqfs!"
    ls -la /dev/sd* /dev/vd* /dev/mmc* 2>/dev/null || true
    exec /bin/sh
fi

# If fallback mode mounted a 2-partition disk without ESP_MOUNTED_DEV yet, mount Partition 1 on the SAME parent disk
if [ -z "$ESP_MOUNTED_DEV" ]; then
    ESP_CAND=""
    case "$FOUND_DEV" in
        /dev/mmcblk*p2|/dev/nvme*p2) ESP_CAND="${FOUND_DEV%p2}p1" ;;
        /dev/sd[a-z]2|/dev/vd[a-z]2) ESP_CAND="${FOUND_DEV%2}1"  ;;
    esac
    if [ -n "$ESP_CAND" ] && [ -b "$ESP_CAND" ] && try_mount_rw "$ESP_CAND" /mnt/esp; then
        ESP_MOUNTED_DEV="$ESP_CAND"
    else
        ESP_MOUNTED_DEV="$FOUND_DEV"
    fi
fi

BOOT_DISK=$(parent_disk_of "$FOUND_DEV")
echo "$BOOT_DISK" > /run/boot_disk
echo "$FOUND_DEV" > /run/boot_data_dev
echo "$ESP_MOUNTED_DEV" > /run/boot_esp_dev
echo "[XpLinux-3D] Mounted boot disk $BOOT_DISK (ESP=$ESP_MOUNTED_DEV, data=$FOUND_DEV, runtime=$SQFS_PATH)"

mount -t squashfs -o loop,ro "$SQFS_PATH" /sqfs

# Overlay /sqfs/usr, /sqfs/lib/modules, /sqfs/lib/firmware, and shared libraries (0 MB RAM copy!)
rm -rf /usr
ln -sf /sqfs/usr /usr
for f in /sqfs/lib/*; do
    bn=$(basename "$f")
    if [ "$bn" = "modules" ]; then
        rm -rf /lib/modules
        ln -sf /sqfs/lib/modules /lib/modules
    elif [ "$bn" = "firmware" ]; then
        rm -rf /lib/firmware
        ln -sf /sqfs/lib/firmware /lib/firmware
    elif [ ! -e "/lib/$bn" ]; then
        ln -sf "$f" "/lib/$bn"
    fi
done
for f in /sqfs/sbin/*; do
    bn=$(basename "$f")
    [ -e "/sbin/$bn" ] || ln -sf "$f" "/sbin/$bn"
done
cp -af /sqfs/etc/* /etc/ 2>/dev/null || true
echo "nameserver 8.8.8.8" > /etc/resolv.conf

exec /sqfs/init_stage2.sh
EOF
chmod +x "$STAGE1/init"

run_in_alpine sh -c "cd '$STAGE1_REL' && find . -print0 | cpio --null -o -H newc | zstd -19 -T0 > '$OUT_REL/initrd.img'"
cp -f "$IN_OUT/initrd.img" "$OUT/initrd.img"
ls -lh "$OUT/initrd.img"

# ============================================================================
# 6. Build Stage-2 SquashFS (xplinux3d.sqfs: Mesa Crocus + SDL2 KMSDRM + qemu-3dfx)
# ============================================================================
echo "[*] [6/7] Assembling Stage-2 SquashFS (xplinux3d.sqfs)..."
mkdir -p "$STAGE2/bin" "$STAGE2/sbin" "$STAGE2/lib/firmware" "$STAGE2/usr/bin" \
         "$STAGE2/usr/sbin" "$STAGE2/usr/lib/dri" "$STAGE2/usr/share/qemu" \
         "$STAGE2/usr/share/alsa" "$STAGE2/usr/share/glvnd/egl_vendor.d" "$STAGE2/etc"

cp -f "$IN_OUT/xp_fb_viewer"                      "$STAGE2/usr/bin/xp_fb_viewer"
cp -f "$IN_OUT/xp3d_hotkeyd"                      "$STAGE2/usr/bin/xp3d_hotkeyd"
cp -f "$IN_OUT/libxp3d_kms_fix.so"                "$STAGE2/usr/lib/libxp3d_kms_fix.so"
cp -f "$C$QFX_REL/installed_bins/qemu-system-i386" "$STAGE2/usr/bin/qemu-system-i386"
cp -f "$C$QFX_REL/installed_bins/libglide2x.so"   "$STAGE2/usr/lib/libglide2x.so"
ln -sf libglide2x.so                              "$STAGE2/usr/lib/libglide3x.so"
cp -f "$IN_OUT/xp_3dfx_drivers.iso"               "$STAGE2/usr/share/qemu/xp_3dfx_drivers.iso"
cp -f "$C$SRC_REL/scripts/install_to_emmc.sh"     "$STAGE2/usr/bin/install-to-emmc"
chmod +x "$STAGE2/usr/bin/install-to-emmc"
cp -f "$C$SRC_REL/scripts/clean_emmc.sh"          "$STAGE2/usr/bin/clean-emmc"
chmod +x "$STAGE2/usr/bin/clean-emmc"
ln -sf clean-emmc                                 "$STAGE2/usr/bin/wipe-emmc"
cp -f "$C$SRC_REL/scripts/xp_hud.sh"             "$STAGE2/usr/bin/xp_hud.sh"
chmod +x "$STAGE2/usr/bin/xp_hud.sh"

# Copy binaries + EVERY dynamically dlopen()'d SDL2 KMSDRM / Mesa / GBM / EGL / udev library!
copy_with_deps() {
    target_path="$1"
    [ -e "$C$target_path" ] || return 0
    for dep in $(run_in_alpine lddtree -l "$target_path" 2>/dev/null | sort -u); do
        mkdir -p "$STAGE2$(dirname "$dep")"
        [ -f "$STAGE2$dep" ] || cp -Lf "$C$dep" "$STAGE2$dep"
    done
}

# Copy our custom binaries into /tmp inside Alpine momentarily so lddtree resolves all deps cleanly
cp -f "$STAGE2/usr/bin/qemu-system-i386" "$C/usr/local/bin/qemu-system-i386-3dfx"
cp -f "$STAGE2/usr/lib/libglide2x.so"    "$C/usr/local/lib/libglide2x.so" 2>/dev/null || \
    (mkdir -p "$C/usr/local/lib" && cp -f "$STAGE2/usr/lib/libglide2x.so" "$C/usr/local/lib/libglide2x.so")

for b in \
    /usr/local/bin/qemu-system-i386-3dfx \
    /usr/local/lib/libglide2x.so \
    /sbin/wpa_supplicant \
    /usr/sbin/iw \
    /usr/bin/amixer \
    /usr/bin/aplay \
    /sbin/dhcpcd \
    /bin/kmod \
    /usr/sbin/dropbear \
    /usr/bin/dropbearkey \
    /usr/bin/sgdisk \
    /sbin/sfdisk \
    /sbin/wipefs \
    /sbin/blkdiscard \
    /usr/sbin/blkdiscard \
    /sbin/partx \
    /usr/bin/partx \
    /sbin/blockdev \
    /sbin/blkid \
    /sbin/mkfs.vfat \
    /usr/sbin/mkfs.exfat \
    /sbin/mkfs.ext4 \
    /usr/sbin/efibootmgr \
    /usr/bin/fallocate \
    /usr/lib/libSDL2-2.0.so.0 \
    /usr/lib/libEGL.so.1 \
    /usr/lib/libGL.so.1 \
    /usr/lib/libGLESv2.so.2 \
    /usr/lib/libGLU.so.1 \
    /usr/lib/libgbm.so.1 \
    /usr/lib/libdrm.so.2 \
    /usr/lib/libdrm_intel.so.1 \
    /usr/lib/libudev.so.1; do
    copy_with_deps "$b"
done

# Remove temporary helper copies from /usr/local inside $STAGE2 (already at /usr/bin & /usr/lib!)
rm -f "$STAGE2/usr/local/bin/qemu-system-i386-3dfx" "$STAGE2/usr/local/lib/libglide2x.so"
rmdir "$STAGE2/usr/local/bin" "$STAGE2/usr/local/lib" "$STAGE2/usr/local" 2>/dev/null || true

# Copy Mesa Gallium DRI drivers (preserving hardlinks/symlinks to unified libgallium_dri.so!)
# Includes crocus_dri.so (Intel Bay Trail Gen7!), iris_dri.so, i915_dri.so, virtio_gpu_dri.so,
# kms_swrast_dri.so, and swrast_dri.so, plus all transitive libgallium / libLLVM shared libraries!
for dri in "$C"/usr/lib/dri/libgallium_dri.so \
           "$C"/usr/lib/dri/crocus_dri.so \
           "$C"/usr/lib/dri/iris_dri.so \
           "$C"/usr/lib/dri/i915_dri.so \
           "$C"/usr/lib/dri/virtio_gpu_dri.so \
           "$C"/usr/lib/dri/kms_swrast_dri.so \
           "$C"/usr/lib/dri/swrast_dri.so; do
    [ -e "$dri" ] || continue
    bn=$(basename "$dri")
    cp -af "$dri" "$STAGE2/usr/lib/dri/$bn"
done

# Pull transitive shared libs for Mesa DRI driver & EGL/GBM backends (libgallium, libLLVM, libglapi, etc.)
FIRST_DRI=$(find "$C/usr/lib/dri" -maxdepth 1 -name '*_dri.so' | head -n 1 || true)
if [ -n "$FIRST_DRI" ]; then
    copy_with_deps "${FIRST_DRI#$C}"
fi
for egl_extra in "$C"/usr/lib/libEGL_mesa.so* "$C"/usr/lib/libGLX_mesa.so* "$C"/usr/lib/libglapi.so* "$C"/usr/lib/gbm/*; do
    [ -e "$egl_extra" ] || continue
    rel_e="${egl_extra#$C}"
    mkdir -p "$STAGE2$(dirname "$rel_e")"
    cp -af "$egl_extra" "$STAGE2$rel_e"
    if [ -f "$egl_extra" ] && [ ! -L "$egl_extra" ]; then
        copy_with_deps "$rel_e"
    fi
done
cp -af "$C"/usr/share/glvnd/egl_vendor.d/* "$STAGE2/usr/share/glvnd/egl_vendor.d/" 2>/dev/null || true
cp -af "$C"/usr/share/drirc.d "$STAGE2/usr/share/" 2>/dev/null || true

# Copy QEMU BIOS/VGABIOS/ROM blobs from compiled qemu-build/pc-bios (fallback to system /usr/share/qemu)
for rom_dir in "$C$QFX_REL/qemu-build/pc-bios" "$C$QFX_REL/qemu-3dfx/qemu-${QEMU_VER}/pc-bios" "$C/usr/share/qemu"; do
    [ -d "$rom_dir" ] || continue
    cp -Lf "$rom_dir"/*.bin "$STAGE2/usr/share/qemu/" 2>/dev/null || true
    cp -Lf "$rom_dir"/*rtl8139*.rom "$rom_dir"/*e1000*.rom "$rom_dir"/*pxe*.rom "$STAGE2/usr/share/qemu/" 2>/dev/null || true
    if [ -d "$rom_dir/keymaps" ]; then
        cp -rf "$rom_dir/keymaps" "$STAGE2/usr/share/qemu/" 2>/dev/null || true
    fi
done

cp -rf "$C/usr/share/alsa/"* "$STAGE2/usr/share/alsa/" 2>/dev/null || true

run_in_alpine sh -c "find '$STAGE2_REL' -type f \\( -name '*.so*' -o -perm -111 \\) -exec strip --strip-unneeded {} + 2>/dev/null || true"

mkdir -p "$STAGE2/usr/share/udhcpc"
cat > "$STAGE2/usr/share/udhcpc/default.script" << 'EOF'
#!/bin/sh
case "$1" in
    deconfig)
        ip addr flush dev "$interface" 2>/dev/null || ifconfig "$interface" 0.0.0.0
        ;;
    bound|renew)
        ifconfig "$interface" "$ip" ${subnet:+netmask "$subnet"}
        if [ -n "$router" ]; then
            while route del default gw 0.0.0.0 dev "$interface" 2>/dev/null; do :; done
            for r in $router; do route add default gw "$r" dev "$interface"; done
        fi
        if [ -n "$dns" ]; then
            : > /etc/resolv.conf
            for d in $dns; do echo "nameserver $d" >> /etc/resolv.conf; done
        fi
        ;;
esac
exit 0
EOF
chmod +x "$STAGE2/usr/share/udhcpc/default.script"

copy_mod_tree "$STAGE2" \
    ehci-pci ehci-hcd xhci-pci xhci-hcd uhci-hcd ohci-pci \
    usb-storage uas sd_mod sr_mod scsi_mod \
    usbhid hid-generic hid evdev mousedev \
    hid-logitech hid-logitech-dj hid-logitech-hidpp hid-multitouch hid-microsoft hid-apple \
    hid-cherry hid-lenovo hid-kensington hid-razer hid-sony uhid \
    mmc_core mmc_block sdhci sdhci-acpi sdhci-pci sdhci-pltfm \
    virtio_pci virtio_blk virtio_net virtio_input virtio-gpu bochs \
    vfat fat exfat ext4 nls_cp437 nls_iso8859_1 nls_utf8 nls_ascii \
    efivarfs loop squashfs zram lzo lzo-rle lz4 \
    kvm kvm-intel \
    af_packet mac80211 r8723bs cfg80211 libarc4 ccm gcm ctr cmac rfkill \
    aesni-intel ghash-clmulni-intel \
    i2c-designware-core i2c-designware-platform axp20x axp20x-i2c regmap-i2c \
    pwm-lpss pwm-lpss-platform dw_dmac dw_dmac_core lpc_ich \
    r8152 ax88179_178a asix cdc_ether cdc_ncm rndis_host usbnet mii \
    e1000 e1000e \
    i915 drm drm_kms_helper snd-hdmi-lpe-audio snd-usb-audio \
    snd-intel8x0 snd-ac97-codec snd-ens1370 \
    snd-hda-intel snd-hda-codec snd-hda-codec-generic snd-hda-codec-hdmi \
    snd-hrtimer snd-timer snd-pcm snd soundcore

cp -f "$C/lib/modules/$KVER/modules.order" "$STAGE2/lib/modules/$KVER/" 2>/dev/null || true
cp -f "$C/lib/modules/$KVER/modules.builtin"* "$STAGE2/lib/modules/$KVER/" 2>/dev/null || true

# Patch upstream staging r8723bs.ko NULL-pointer race in GetDeltaSwingTable_8723B
# (u16 rate = *(pDM_Odm->pForcedDataRate) when RTW_CMD_THREAD fires before ndo_open finishes hooking ForcedDataRate)
R8723_KO_REL="$STAGE2_REL/lib/modules/$KVER/kernel/drivers/staging/rtl8723bs/r8723bs.ko"
if [ -f "$C$R8723_KO_REL" ]; then
    run_in_alpine python3 - "$R8723_KO_REL" << 'PYR8723'
import struct, sys
p = sys.argv[1]
b = open(p, "rb").read()
# Unique 28-byte signature inside GetDeltaSwingTable_8723B:
#   48 8b 80 c8 43 00 00  mov rax, [rax+0x43c8]
#   0f b6 40 10           movzx eax, byte ptr [rax+0x10] (CurrentChannel)
#   83 e8 01 3c 0d 77 5f  if (1 <= channel <= 14)
#   48 8b 87 00 01 00 00  mov rax, [rdi+0x100] (pDM_Odm->pForcedDataRate — NULL during boot race!)
#   0f b7 00              movzx eax, word ptr [rax] -> replace 10 bytes with xor eax,eax + 8-byte NOP!
prefix = bytes.fromhex("488b80c84300000fb6401083e8013c0d775f")
old_deref = bytes.fromhex("488b87000100000fb700")
new_safe  = bytes.fromhex("31c00f1f840000000000")
needle = prefix + old_deref
if b.count(needle) == 1:
    b = b.replace(needle, prefix + new_safe, 1)
    # Strip appended PKCS#7 module signature trailer (~Module signature appended~\n)
    # so CONFIG_MODULE_SIG (with sig_enforce=N) accepts the patched module instead of -EKEYREJECTED!
    sig_magic = b"~Module signature appended~\n"
    if b.endswith(sig_magic):
        msig = b[-(len(sig_magic) + 12):-len(sig_magic)]
        _, _, _, signer_len, key_id_len, _, _, _, sig_len = struct.unpack(">BBBBBBBBI", msig)
        trailer_len = signer_len + key_id_len + sig_len + 12 + len(sig_magic)
        b = b[:-trailer_len]
    open(p, "wb").write(b)
    print("[OK] Patched r8723bs.ko GetDeltaSwingTable_8723B NULL race & stripped stale PKCS#7 trailer!")
else:
    print(f"[note] r8723bs.ko pattern count={b.count(needle)} (skipped)")
PYR8723
fi

run_in_alpine depmod -b "$STAGE2_REL" "$KVER"

# Copy & decompress Realtek RTL8723BS Wi-Fi firmware
mkdir -p "$STAGE2/lib/firmware/rtlwifi"
for fw in "$C"/lib/firmware/rtlwifi/rtl8723*; do
    [ -e "$fw" ] || continue
    bn=$(basename "$fw")
    cp -Lf "$fw" "$STAGE2/lib/firmware/rtlwifi/$bn"
    case "$bn" in
        *.zst)
            raw="${bn%.zst}"
            run_in_alpine zstd -d -f "$STAGE2_REL/lib/firmware/rtlwifi/$bn" -o "$STAGE2_REL/lib/firmware/rtlwifi/$raw"
            ;;
    esac
done

# Background Wi-Fi + Wired Network Manager
cat > "$STAGE2/usr/bin/net_manager.sh" << 'EOF'
#!/bin/sh
CFG=""
for base in /mnt/esp /mnt/usb; do
    [ -d "$base" ] || continue
    c=$(find "$base" -maxdepth 1 -iname "wifi.txt" 2>/dev/null | head -n 1)
    if [ -n "$c" ] && [ -f "$c" ]; then
        CFG="$c"
        break
    fi
done
[ -n "$CFG" ] || CFG="/mnt/usb/wifi.txt"

SSID=""
PSK=""
load_cfg() {
    CFG=""
    for base in /mnt/esp /mnt/usb; do
        [ -d "$base" ] || continue
        c=$(find "$base" -maxdepth 1 -iname "wifi.txt" 2>/dev/null | head -n 1)
        if [ -n "$c" ] && [ -f "$c" ]; then
            CFG="$c"
            break
        fi
    done
    SSID=""
    PSK=""
    if [ -n "$CFG" ]; then
        SSID=$(sed -n 's/^[[:space:]]*SSID=\(.*\)/\1/p' "$CFG" | tr -d '\r' | head -n 1)
        PSK=$(sed -n 's/^[[:space:]]*PSK=\(.*\)/\1/p' "$CFG" | tr -d '\r' | head -n 1)
    fi
}
load_cfg

ifconfig lo 127.0.0.1 up 2>/dev/null || true

WPA_STARTED=0
DHCP_ETH_DONE=0

get_if_ip() {
    ip -4 addr show dev "$1" 2>/dev/null | sed -n 's/.*inet \([0-9.]*\).*/\1/p' | head -n 1
}

while true; do
    # HUD (Ctrl+Alt+F12 -> W) edits wifi.txt and drops /run/wifi_reload: reconnect with the new credentials
    if [ -f /run/wifi_reload ]; then
        rm -f /run/wifi_reload
        killall wpa_supplicant 2>/dev/null || true
        sleep 1
        load_cfg
        WPA_STARTED=0
        for i in $(ls /sys/class/net 2>/dev/null); do
            [ -d "/sys/class/net/$i/wireless" ] && ip addr flush dev "$i" 2>/dev/null
        done
    fi
    for iface in $(ls /sys/class/net 2>/dev/null); do
        [ "$iface" = "lo" ] && continue
        if [ ! -d "/sys/class/net/$iface/wireless" ]; then
            ifconfig "$iface" up 2>/dev/null || true
            IP=$(get_if_ip "$iface")
            if [ -z "$IP" ] && [ "$DHCP_ETH_DONE" -eq 0 ]; then
                udhcpc -n -q -t 3 -i "$iface" -s /usr/share/udhcpc/default.script >/dev/null 2>&1 && DHCP_ETH_DONE=1 || true
            fi
        fi
    done

    WIFACE=""
    for iface in $(ls /sys/class/net 2>/dev/null); do
        if [ -d "/sys/class/net/$iface/wireless" ]; then
            WIFACE="$iface"
            break
        fi
    done

    if [ -n "$WIFACE" ] && [ -n "$SSID" ] && [ "$WPA_STARTED" -eq 0 ]; then
        rfkill unblock all 2>/dev/null || true
        ifconfig "$WIFACE" up 2>/dev/null || true
        sleep 2
        if [ -n "$PSK" ]; then
            cat > /run/wpa.conf << WPAEOF
ctrl_interface=/run/wpa_supplicant
ap_scan=1
network={
    ssid="$SSID"
    psk="$PSK"
    scan_ssid=1
}
WPAEOF
        else
            cat > /run/wpa.conf << WPAEOF
ctrl_interface=/run/wpa_supplicant
ap_scan=1
network={
    ssid="$SSID"
    key_mgmt=NONE
    scan_ssid=1
}
WPAEOF
        fi
        wpa_supplicant -B -i "$WIFACE" -c /run/wpa.conf >/run/wpa.log 2>&1 && WPA_STARTED=1 || true
    fi

    if [ -n "$WIFACE" ] && [ "$WPA_STARTED" -eq 1 ]; then
        WIP=$(get_if_ip "$WIFACE")
        if [ -z "$WIP" ]; then
            udhcpc -n -q -t 2 -i "$WIFACE" -s /usr/share/udhcpc/default.script >/dev/null 2>&1 || true
        fi
    fi

    ACTIVE_NET="No Net (Ctrl+Alt+F12 = HUD: set up Wi-Fi)"
    if [ -n "$WIFACE" ] && [ -z "$SSID" ]; then
        ACTIVE_NET="Wi-Fi Ready ($WIFACE: set up in HUD)"
    elif [ -n "$WIFACE" ]; then
        WIP=$(get_if_ip "$WIFACE")
        if [ -n "$WIP" ]; then
            ACTIVE_NET="Wi-Fi: $SSID ($WIP)"
        else
            ACTIVE_NET="Wi-Fi: Connecting to $SSID..."
        fi
    fi
    for iface in $(ls /sys/class/net 2>/dev/null); do
        [ "$iface" = "lo" ] && continue
        [ "$iface" = "$WIFACE" ] && continue
        EIP=$(get_if_ip "$iface")
        if [ -n "$EIP" ]; then
            ACTIVE_NET="LAN $iface ($EIP)"
            break
        fi
    done

    KVM_ST="TCG"
    [ -c /dev/kvm ] && KVM_ST="KVM+EPT"
    RSHOW=$(cat /run/xp_ram_mb 2>/dev/null || echo "512")
    ASHOW=$(cat /run/xp_audio_tag 2>/dev/null || echo "")
    VSHOW=$(cat /run/xp_video_mode 2>/dev/null || echo "3D:KMSDRM")
    MRAW=$(cat /run/xp_mouse_mode 2>/dev/null || echo "tablet")
    MSHOW="M:Tab"
    [ "$MRAW" = "ps2" ] && MSHOW="M:PS2"
    echo "XpLinux-3D $KVM_ST (${RSHOW}M, $VSHOW) | ${ACTIVE_NET}${ASHOW} | $MSHOW | SSH:22 | [F12:HUD Ctrl+Alt+F12:Menu F10:Shell]" > /run/appliance_status.tmp
    mv -f /run/appliance_status.tmp /run/appliance_status.txt
    sleep 1
done
EOF
chmod +x "$STAGE2/usr/bin/net_manager.sh"

cat > "$STAGE2/usr/bin/xp" << 'EOF'
#!/bin/sh
exec chvt 1
EOF
chmod +x "$STAGE2/usr/bin/xp"

cat > "$STAGE2/usr/bin/hv_shell.sh" << 'EOF'
#!/bin/sh
export PATH=/sbin:/usr/sbin:/bin:/usr/bin
export HOME=/root
export TERM=linux
export PS1='\[\033[1;36m\]xplinux3d-hv\[\033[0m\]:\[\033[1;34m\]\w\[\033[0m\]# '
cd /root 2>/dev/null || cd /
printf '\033[?25h\033[?0c'
echo ""
echo "============================================================================"
echo "  XpLinux-3D Micro-Hypervisor Root Shell ($(uname -sr))"
echo "============================================================================"
echo "  Return to Windows XP 3D : Press F10 (or Ctrl+Alt+F1), or run: xp"
echo "  Install to 8 GB eMMC    : Run: install-to-emmc"
echo "  Clean / Wipe 8 GB eMMC  : Run: clean-emmc  (or: clean-emmc --zero)"
echo "  Boot / Data Volume      : /mnt/usb ($(awk '$2=="/mnt/usb"{print $1}' /proc/mounts 2>/dev/null))"
echo "  3D / Video Mode         : $(cat /run/xp_video_mode 2>/dev/null || echo 'checking...')"
echo "  Network / IP            : $(ip -4 -o addr show scope global 2>/dev/null | awk '{print $2 "=" $4}' | tr '\n' ' ')"
echo "  Memory & Swap           : $(free -m | awk '/^Mem:/ {printf "RAM %d/%d MiB", $3, $2} /^Swap:/ {printf " | Swap %d/%d MiB", $3, $2}')"
echo "============================================================================"
echo ""
exec /bin/sh -l
EOF
chmod +x "$STAGE2/usr/bin/hv_shell.sh"

# Stage-2 Main Appliance Orchestrator (/sqfs/init_stage2.sh)
cat > "$STAGE2/init_stage2.sh" << 'EOF'
#!/bin/sh
export PATH=/sbin:/usr/sbin:/bin:/usr/bin

CFG=""
for base in /mnt/esp /mnt/usb; do
    [ -d "$base" ] || continue
    c=$(find "$base" -maxdepth 1 -iname "wifi.txt" 2>/dev/null | head -n 1)
    if [ -n "$c" ] && [ -f "$c" ]; then
        CFG="$c"
        break
    fi
done
[ -n "$CFG" ] || CFG="/mnt/usb/wifi.txt"

get_cfg() {
    local key="$1" c="" val=""
    for c in "$CFG" /mnt/esp/wifi.txt /mnt/usb/wifi.txt; do
        [ -n "$c" ] && [ -f "$c" ] || continue
        val=$(sed -n "s/^[[:space:]]*${key}=\\(.*\\)/\\1/p" "$c" | tr -d '\r' | sed 's/[[:space:]]*$//' | head -n 1)
        if [ -n "$val" ]; then
            printf '%s\n' "$val"
            return 0
        fi
    done
    return 0
}

RAM_MB=""
SAFE_VIDEO="0"
VIDEO_MODE="auto"
SSH_PASS="xp"
MOUSE_MODE="tablet"
if [ -f "$CFG" ]; then
    RAM_MB=$(sed -n 's/^[[:space:]]*RAM_MB=\([0-9]*\).*/\1/p' "$CFG" | head -n 1)
    SV=$(sed -n 's/^[[:space:]]*SAFE_VIDEO=\([0-9]*\).*/\1/p' "$CFG" | head -n 1)
    VM=$(sed -n 's/^[[:space:]]*VIDEO_MODE=\([A-Za-z0-9xX_-]*\).*/\1/p' "$CFG" | tr 'A-Z' 'a-z' | head -n 1)
    SP=$(sed -n 's/^[[:space:]]*SSH_PASS=\(.*\)/\1/p' "$CFG" | tr -d '\r' | head -n 1)
    MM=$(sed -n 's/^[[:space:]]*MOUSE=\([A-Za-z0-9_-]*\).*/\1/p' "$CFG" | tr 'A-Z' 'a-z' | head -n 1)
    [ -n "$SV" ] && SAFE_VIDEO="$SV"
    [ -n "$SP" ] && SSH_PASS="$SP"
    case "$VM" in
        auto|native|preferred|"") VIDEO_MODE="auto" ;;
        [0-9]*x[0-9]*) VIDEO_MODE="$VM" ;;
    esac
    case "$MM" in
        ps2|rel|relative) MOUSE_MODE="ps2" ;;
        tablet|usb|usb-tablet|abs|absolute) MOUSE_MODE="tablet" ;;
    esac
fi

mkdir -p /root /etc /var/log /var/tmp /tmp /run
chmod 1777 /tmp /var/tmp 2>/dev/null || true
echo "init_stage2 start     : uptime $(cut -d' ' -f1 /proc/uptime)s" > /run/boot_timing.log

# Pre-read the big Mesa / LLVM / QEMU libraries out of the XZ SquashFS in the background while the rest of
# init runs (audio probe, Wi-Fi, ...). Otherwise QEMU's first start has to decompress ~100+ MB on the Atom CPU
# and the screen sits on the text console for a long time before Windows XP appears.
(
    for f in /usr/bin/qemu-system-i386 /usr/lib/libgallium*.so* /usr/lib/dri/*_dri.so /usr/lib/libLLVM*.so* \
             /usr/lib/libEGL*.so* /usr/lib/libgbm*.so* /usr/lib/libSDL2*.so* /usr/lib/libglide2x.so \
             /usr/lib/libdrm*.so* /usr/lib/libGL.so* /usr/lib/libGLESv2.so* /usr/lib/libxp3d_kms_fix.so; do
        [ -f "$f" ] && cat "$f" > /dev/null 2>&1
    done
    echo "library prewarm done  : uptime $(cut -d' ' -f1 /proc/uptime)s" >> /run/boot_timing.log
) &
echo "$MOUSE_MODE" > /run/xp_mouse_mode
hostname xplinux3d 2>/dev/null || true

cat > /etc/passwd << 'PWEOF'
root:x:0:0:root:/root:/bin/sh
nobody:x:65534:65534:nobody:/:/sbin/nologin
PWEOF
cat > /etc/group << 'GREOF'
root:x:0:root
tty:x:5:root
audio:x:18:root
video:x:27:root
render:x:105:root
kvm:x:34:root
input:x:104:root
nobody:x:65534:
GREOF
cat > /etc/shadow << 'SHEOF'
root::19000:0:99999:7:::
nobody:*:19000:0:99999:7:::
SHEOF
echo "/bin/sh" > /etc/shells
echo "root:${SSH_PASS}" | chpasswd 2>/dev/null || true

for vt in 2 3; do
    (
        while true; do
            setsid getty -n -l /usr/bin/hv_shell.sh 38400 "tty${vt}" linux 2>/dev/null || sleep 2
        done
    ) &
done

# HUD / Wi-Fi setup page on tty4 (Ctrl+Alt+F12 from Windows XP)
(
    while true; do
        setsid getty -n -l /usr/bin/xp_hud.sh 38400 tty4 linux 2>/dev/null || sleep 2
    done
) &

# Check if UEFI Boot Menu Option [2] (eMMC Installer) was chosen via cmdline OR volatile EFI var!
INSTALL_EMMC_MODE=0
if grep -qw "xplinux_install_emmc=1" /proc/cmdline 2>/dev/null; then
    INSTALL_EMMC_MODE=1
fi
for evar in /sys/firmware/efi/efivars/XpLinux3dInstall-*; do
    if [ -e "$evar" ]; then
        INSTALL_EMMC_MODE=1
        chattr -i "$evar" 2>/dev/null || true
        rm -f "$evar" 2>/dev/null || true
    fi
done

if [ "$INSTALL_EMMC_MODE" = "1" ]; then
    printf '\033[?25h' > /dev/tty1 2>/dev/null || true
    chvt 1 2>/dev/null || true
    AUTO_FLAG=""
    grep -qw "xplinux_install_auto=1" /proc/cmdline 2>/dev/null && AUTO_FLAG="--yes"
    TARGET_OVR=$(sed -n 's/.*xplinux_install_target=\([^ ]*\).*/\1/p' /proc/cmdline 2>/dev/null | head -n 1)
    if [ -n "$TARGET_OVR" ]; then
        setsid sh -c "exec </dev/tty1 >/dev/tty1 2>&1; /usr/bin/install-to-emmc $AUTO_FLAG --target-disk '$TARGET_OVR'" || INSTALL_RC=$?
    else
        setsid sh -c "exec </dev/tty1 >/dev/tty1 2>&1; /usr/bin/install-to-emmc $AUTO_FLAG" || INSTALL_RC=$?
    fi
    if [ "${INSTALL_RC:-0}" = "0" ] && [ -n "$AUTO_FLAG" ]; then
        sync
        poweroff -f
    fi
    setsid sh -c 'exec </dev/tty1 >/dev/tty1 2>&1; echo ""; printf "Press Enter to power off (or Ctrl+Alt+F2 for root shell)... "; read -r _x; sync; poweroff -f'
    exit 0
fi

# 1. Tune 2 MiB EPT THP (madvise), overcommit, KSM, and 768 MiB zstd zram0 swap
if [ -f /sys/kernel/mm/transparent_hugepage/enabled ]; then
    echo madvise > /sys/kernel/mm/transparent_hugepage/enabled 2>/dev/null || true
fi
if [ -f /sys/kernel/mm/transparent_hugepage/defrag ]; then
    echo madvise > /sys/kernel/mm/transparent_hugepage/defrag 2>/dev/null || true
fi
echo 1  > /proc/sys/vm/overcommit_memory 2>/dev/null || true
echo 80 > /proc/sys/vm/swappiness 2>/dev/null || true
if [ -d /sys/kernel/mm/ksm ]; then
    echo 200 > /sys/kernel/mm/ksm/pages_to_scan 2>/dev/null || true
    echo 50  > /sys/kernel/mm/ksm/sleep_millisecs 2>/dev/null || true
    echo 1   > /sys/kernel/mm/ksm/run 2>/dev/null || true
fi

if modprobe zram 2>/dev/null && [ -b /dev/zram0 ]; then
    echo zstd > /sys/block/zram0/comp_algorithm 2>/dev/null || true
    echo $((768 * 1024 * 1024)) > /sys/block/zram0/disksize 2>/dev/null || true
    mkswap /dev/zram0 >/dev/null 2>&1 && swapon -p 100 /dev/zram0 2>/dev/null || \
        swapon /dev/zram0 2>/dev/null || true
fi

(
    SWAP_FILE="/mnt/usb/xpswap.bin"
    if [ ! -f "$SWAP_FILE" ]; then
        FREE_MB=$(df -m /mnt/usb 2>/dev/null | awk 'NR==2 {print $4}')
        if [ "${FREE_MB:-0}" -ge 650 ]; then
            dd if=/dev/zero of="$SWAP_FILE" bs=1M count=512 >/dev/null 2>&1 || rm -f "$SWAP_FILE"
        elif [ "${FREE_MB:-0}" -ge 300 ]; then
            dd if=/dev/zero of="$SWAP_FILE" bs=1M count=256 >/dev/null 2>&1 || rm -f "$SWAP_FILE"
        fi
    fi
    if [ -f "$SWAP_FILE" ]; then
        SL=$(losetup -f 2>/dev/null || true)
        if [ -n "$SL" ] && losetup "$SL" "$SWAP_FILE" 2>/dev/null; then
            echo "$SL" > /run/xpswap_loop
            swapon -p 10 "$SL" 2>/dev/null || (mkswap "$SL" >/dev/null 2>&1 && swapon -p 10 "$SL" 2>/dev/null) || true
        fi
    fi
) >/dev/null 2>&1 &

# 2. Load KVM, Input, Bay Trail i915 KMSDRM, HDMI LPE Audio, and RTL8723BS Wi-Fi
modprobe -a -q kvm kvm-intel \
    mousedev evdev usbhid hid-generic hid-logitech hid-logitech-dj hid-logitech-hidpp \
    hid-multitouch hid-microsoft hid-apple hid-cherry hid-lenovo \
    af_packet i2c-designware-platform axp20x-i2c pwm-lpss-platform dw_dmac \
    sdhci-acpi cfg80211 mac80211 libarc4 ccm gcm ctr cmac rfkill r8723bs \
    r8152 ax88179_178a asix cdc_ether virtio_net e1000 e1000e \
    snd soundcore snd-timer snd-hrtimer snd-pcm \
    snd-usb-audio snd-intel8x0 snd-ens1370 snd-hda-intel 2>/dev/null || true
[ -c /dev/input/mice ] || (mkdir -p /dev/input && mknod /dev/input/mice c 13 63 2>/dev/null || true)

if [ "$SAFE_VIDEO" != "1" ]; then
    find /sys/devices -name modalias -exec cat {} + 2>/dev/null | sort -u | xargs modprobe -a -q 2>/dev/null || true
    for _d in 1 2 3 4 5 6; do
        ls /dev/dri/card[0-9]* >/dev/null 2>&1 && break
        sleep 0.2
    done
else
    find /sys/devices -name modalias -exec cat {} + 2>/dev/null | grep -vi "8086.*0F31" | sort -u | xargs modprobe -a -q 2>/dev/null || true
fi

# 3. Probe ALSA 48 kHz stereo audio (Bay Trail snd-hdmi-lpe-audio 80ms/20ms verified path)
modprobe -a -q snd-timer snd-hrtimer snd-hdmi-lpe-audio \
    snd-hda-intel snd-hda-codec-hdmi snd-hda-codec-generic snd-intel8x0 2>/dev/null || true

for _w in 1 2 3 4 5 6; do
    ls /dev/snd/pcmC*D*p >/dev/null 2>&1 && break
    sleep 0.25
done
if grep -qi "HdmiLpeAudio" /proc/asound/cards 2>/dev/null; then
    for _w in 1 2 3 4; do
        amixer -c 0 contents 2>/dev/null | grep -A2 "HDMI/DP,pcm=" | grep -q "values=on" && break
        sleep 0.25
    done
fi

CAND_LIST=""
add_cand() {
    case " $CAND_LIST " in
        *" $1 "*) ;;
        *) CAND_LIST="$CAND_LIST $1" ;;
    esac
}

if [ -r /proc/asound/cards ]; then
    for uc in $(awk '/USB-Audio/ {print $1}' /proc/asound/cards); do
        for p in /dev/snd/pcmC${uc}D*p; do
            [ -c "$p" ] || continue
            d="${p#/dev/snd/pcmC${uc}D}"; d="${d%p}"
            add_cand "${uc}:${d}"
        done
    done
    for hc in $(awk '/HdmiLpeAudio|HDMI/ {print $1}' /proc/asound/cards); do
        for on_d in $(amixer -c "$hc" contents 2>/dev/null | awk '
            /HDMI\/DP,pcm=[0-9]+ Jack/ { sub(/.*pcm=/, ""); sub(/ .*/, ""); cur=$0 }
            /values=on/ && cur != "" { print cur; cur="" }
        '); do
            [ -c "/dev/snd/pcmC${hc}D${on_d}p" ] && add_cand "${hc}:${on_d}"
        done
        for d in 0 1 2; do
            [ -c "/dev/snd/pcmC${hc}D${d}p" ] && add_cand "${hc}:${d}"
        done
    done
fi
for p in /dev/snd/pcmC*D*p; do
    [ -c "$p" ] || continue
    rest="${p#/dev/snd/pcmC}"
    c="${rest%%D*}"
    d="${rest#*D}"; d="${d%p}"
    add_cand "${c}:${d}"
done

AUDIO_ARGS="-audiodev none,id=snd0 -device AC97,audiodev=snd0"
CHOSEN_SLAVE="none"
echo " | Aud:Mute" > /run/xp_audio_tag
{
    echo "=== XpLinux-3D Audio Probe ($(date 2>/dev/null || true)) ==="
    cat /proc/asound/cards 2>/dev/null || echo "(no /proc/asound/cards)"
    ls -la /dev/snd/ 2>/dev/null || echo "(no /dev/snd)"
    echo "Candidates:$CAND_LIST"
} > /mnt/usb/xplinux3d_audio.log 2>&1 || true

for cand in $CAND_LIST; do
    c="${cand%%:*}"
    d="${cand#*:}"
    [ -c "/dev/snd/pcmC${c}D${d}p" ] || continue

    amixer -c "$c" -q sset Master 95% unmute 2>/dev/null || true
    amixer -c "$c" -q sset PCM 95% unmute 2>/dev/null || true
    amixer -c "$c" -q sset Headphone 95% unmute 2>/dev/null || true
    amixer -c "$c" -q sset Speaker 95% unmute 2>/dev/null || true
    amixer -c "$c" -q sset IEC958 unmute 2>/dev/null || true

    SLAVES="hw:${c},${d}"
    IS_HDMI=0
    if grep -E "^[[:space:]]*${c}[[:space:]]*\[.*(Hdmi|HDMI)" /proc/asound/cards >/dev/null 2>&1; then
        SLAVES="hdmi:${c},${d} dmix_hdmi:${c},${d} hw:${c},${d}"
        IS_HDMI=1
    fi

    for slv in $SLAVES; do
        if [ "${slv#dmix_hdmi:}" != "$slv" ]; then
            amixer -c "$c" -q cset "iface=PCM,name='IEC958 Playback Default',device=${d}" 4,130,0,2 2>/dev/null || true
            cat > /etc/asound.conf << ASEOF
pcm.xpdmix {
    type dmix
    ipc_key 48001
    ipc_perm 0666
    slave {
        pcm "hw:${c},${d}"
        format S32_LE
        rate 48000
        channels 2
        period_size 1024
        buffer_size 4096
        periods 4
    }
}
pcm.xpout {
    type plug
    slave.pcm "xpdmix"
}
pcm.!default "xpout"
ctl.!default {
    type hw
    card ${c}
}
ASEOF
        elif [ "$IS_HDMI" -eq 1 ]; then
            cat > /etc/asound.conf << ASEOF
pcm.xpout {
    type plug
    slave {
        pcm "${slv}"
        format S32_LE
        rate 48000
        channels 2
    }
}
pcm.!default "xpout"
ctl.!default {
    type hw
    card ${c}
}
ASEOF
        else
            cat > /etc/asound.conf << ASEOF
pcm.xpout {
    type plug
    slave.pcm "${slv}"
}
pcm.!default "xpout"
ctl.!default {
    type hw
    card ${c}
}
ASEOF
        fi

        if dd if=/dev/zero bs=15360 count=1 2>/dev/null | \
           aplay -q -D xpout --buffer-time=80000 --period-time=20000 -t raw -f S16_LE -c 2 -r 48000 >/dev/null 2>>/mnt/usb/xplinux3d_audio.log; then
            CHOSEN_SLAVE="$slv"
            AUDIO_ARGS="-audiodev alsa,id=snd0,in.voices=0,out.dev=xpout,out.frequency=48000,out.channels=2,out.format=s16,out.buffer-length=80000,out.period-length=20000 -device AC97,audiodev=snd0"
            echo " | Aud:${c},${d}" > /run/xp_audio_tag
            echo "[OK] Verified 48kHz stereo (buf=80000us, per=20000us) on xpout -> ${slv}" >> /mnt/usb/xplinux3d_audio.log 2>&1 || true
            break 2
        else
            echo "[skip] 80000us/20000us probe failed on ${slv}" >> /mnt/usb/xplinux3d_audio.log 2>&1 || true
        fi
    done
done

if [ "$CHOSEN_SLAVE" = "none" ]; then
    rm -f /etc/asound.conf
    echo "[FALLBACK] Using -audiodev none timer backend so AC97 DMA never stalls." >> /mnt/usb/xplinux3d_audio.log 2>&1 || true
fi

/usr/bin/net_manager.sh >/run/net_manager.log 2>&1 &
(
    mkdir -p /mnt/usb/EFI/LINUX3D 2>/dev/null || true
    HOSTKEY="/mnt/usb/EFI/LINUX3D/dropbear_ed25519_host_key"
    if [ ! -f "$HOSTKEY" ]; then
        HOSTKEY="/run/dropbear_ed25519_host_key"
        dropbearkey -t ed25519 -f "$HOSTKEY" >/dev/null 2>&1 || true
        cp -f "$HOSTKEY" /mnt/usb/EFI/LINUX3D/dropbear_ed25519_host_key 2>/dev/null || true
    fi
    # Foreground dropbear in a respawn loop so SSH (root@<ip>:22) always comes back
    while true; do
        dropbear -F -R -p 22 -r "$HOSTKEY" >>/run/dropbear.log 2>&1
        sleep 2
    done
) &

# Default to 512 MiB guest RAM on 1 GB RAM sticks so Mesa Crocus 3D textures have ~255 MiB physical headroom!
MEM_KB=$(awk '/^MemTotal:/ {print $2}' /proc/meminfo)
if [ -z "$RAM_MB" ]; then
    if [ "${MEM_KB:-1000000}" -ge 1500000 ]; then
        RAM_MB=768
    else
        RAM_MB=512
    fi
fi
echo "$RAM_MB" > /run/xp_ram_mb

HDD_IMG=$(find /mnt/usb -maxdepth 1 -iname "winxp.img" 2>/dev/null | head -n 1)
if [ -z "$HDD_IMG" ] || [ ! -f "$HDD_IMG" ]; then
    echo "[!] FATAL: /mnt/usb/winxp.img not found!"
    exec /bin/sh
fi

ACCEL_ARGS="-accel tcg -cpu pentium3"
if [ -c /dev/kvm ]; then
    ACCEL_ARGS="-enable-kvm -cpu host"
fi

# Always attach our bundled qemu-3dfx + WineD3D 3D Driver Disc (preferring \xp_3dfx_drivers.iso on USB if updated);
# if user also placed \cdrom.iso, attach user's cdrom.iso as Primary Slave (D:) and xp_3dfx_drivers.iso as Secondary Master (E:)!
DRV_ISO="/usr/share/qemu/xp_3dfx_drivers.iso"
if [ -f /mnt/usb/xp_3dfx_drivers.iso ]; then
    DRV_ISO="/mnt/usb/xp_3dfx_drivers.iso"
fi
CD_ARGS=""
if [ -f /mnt/usb/cdrom.iso ]; then
    CD_ARGS="-drive file=/mnt/usb/cdrom.iso,format=raw,if=ide,index=1,media=cdrom,readonly=on"
    if [ -f "$DRV_ISO" ]; then
        CD_ARGS="$CD_ARGS -drive file=$DRV_ISO,format=raw,if=ide,index=2,media=cdrom,readonly=on"
    fi
elif [ -f "$DRV_ISO" ]; then
    CD_ARGS="-drive file=$DRV_ISO,format=raw,if=ide,index=1,media=cdrom,readonly=on"
fi

MOUSE_ARGS="-usb -device usb-tablet,id=xp_tablet0"
if [ "$MOUSE_MODE" = "ps2" ]; then
    MOUSE_ARGS="-usb"
fi

rm -f /run/qemu_vnc.sock /run/qmp.sock
cd /run

# Determine whether KMSDRM 3D mode (/dev/dri/cardN — note Linux 6.8+/7.x evicts EFI simpledrm card0
# and registers i915 / virtio-gpu as /dev/dri/card1!) is available with an active connected output:
USE_KMSDRM=0
KMS_CARD=""
if [ "$SAFE_VIDEO" != "1" ]; then
    for cand_card in /dev/dri/card[0-9]*; do
        [ -c "$cand_card" ] || continue
        KMS_CARD="$cand_card"
        break
    done
fi
if [ -n "$KMS_CARD" ]; then
    KMS_BN=$(basename "$KMS_CARD")
    KMS_IDX="${KMS_BN#card}"
    if grep -q "^connected$" /sys/class/drm/${KMS_BN}-*/status 2>/dev/null || \
       ! ls /sys/class/drm/${KMS_BN}-*/status >/dev/null 2>&1; then
        USE_KMSDRM=1
        export SDL_KMSDRM_DEVICE_INDEX="$KMS_IDX"
        [ -e /dev/dri/card0 ] || ln -sf "$KMS_BN" /dev/dri/card0 2>/dev/null || true
    fi
fi

# Force Mesa Crocus specifically when Intel Bay Trail Valleyview Gen7 (8086:0f31) is detected
if grep -qi "0x0f31" /sys/bus/pci/devices/*/device 2>/dev/null; then
    export MESA_LOADER_DRIVER_OVERRIDE=crocus
fi

while true; do
    rm -f /run/xp_shutdown_requested /run/qmp.sock /run/qemu_vnc.sock
    LAUNCHED_OK=0
    QEMU_RC=0

    if [ "$USE_KMSDRM" = "1" ]; then
        echo "$KMS_BN" > /run/xp_kms_card
        echo "$VIDEO_MODE" > /run/xp_target_res
        echo "3D:KMSDRM(${KMS_BN})" > /run/xp_video_mode
        [ -f /run/xp_show_hud ] || echo "1 0" > /run/xp_show_hud
        echo "[XpLinux-3D] Launching Windows XP SP3 with SDL2 KMSDRM (/dev/dri/${KMS_BN}, mode=${VIDEO_MODE}) + Mesa OpenGL + qemu-3dfx (${RAM_MB}M RAM)..."
        /usr/bin/xp3d_hotkeyd /run/qmp.sock "$MOUSE_MODE" >/run/hotkeyd.log 2>&1 &
        HK_PID=$!

        export SDL_VIDEODRIVER=kmsdrm
        export SDL_RENDER_DRIVER=opengl
        export SDL_VIDEO_MINIMIZE_ON_FOCUS_LOSS=0
        export SDL_NO_SIGNAL_HANDLERS=1
        export vblank_mode=1
        # Persist compiled GPU shaders on the data volume so later boots skip shader compilation
        export MESA_SHADER_CACHE_DIR=/mnt/usb/.xp3d_mesa_cache
        export MESA_SHADER_CACHE_MAX_SIZE=64M
        echo "launching QEMU/SDL    : uptime $(cut -d' ' -f1 /proc/uptime)s" >> /run/boot_timing.log
        cp -f /run/boot_timing.log /mnt/usb/xplinux3d_boot_timing.log 2>/dev/null || true

        chvt 1 2>/dev/null || true
        setsid sh -c "exec </dev/tty1 >/dev/tty1 2>>/mnt/usb/xplinux3d_qemu.log
            exec env LD_PRELOAD=/usr/lib/libxp3d_kms_fix.so /usr/bin/qemu-system-i386 \
                $ACCEL_ARGS \
                -M pc \
                -smp 2 \
                -m '${RAM_MB}M' \
                -rtc base=localtime,clock=host \
                -drive 'file=$HDD_IMG,format=raw,if=ide,index=0,media=disk,cache=writeback' \
                $CD_ARGS \
                -netdev user,id=net0 \
                -device rtl8139,netdev=net0,romfile= \
                $AUDIO_ARGS \
                $MOUSE_ARGS \
                -serial none -parallel none -monitor none \
                -vga std \
                -display sdl,full-screen=on \
                -qmp unix:/run/qmp.sock,server=on,wait=off" &
        QEMU_PID=$!
        echo -500 > "/proc/$QEMU_PID/oom_score_adj" 2>/dev/null || true

        # Wait 2.5s to verify SDL2 KMSDRM initialized cleanly; if KMSDRM exited early (e.g. headless VM),
        # fall back seamlessly to Safe-2D /dev/fb0 viewer!
        sleep 2.5
        if kill -0 "$QEMU_PID" 2>/dev/null; then
            LAUNCHED_OK=1
            QEMU_RC=0
            wait "$QEMU_PID" 2>/dev/null || QEMU_RC=$?
        else
            wait "$QEMU_PID" 2>/dev/null || true
            echo "[XpLinux-3D] SDL2 KMSDRM exited early; falling back automatically to Safe-2D /dev/fb0 viewer..." >> /mnt/usb/xplinux3d_qemu.log 2>&1 || true
        fi
        kill "$HK_PID" 2>/dev/null || true
        wait "$HK_PID" 2>/dev/null || true
    fi

    if [ "$LAUNCHED_OK" != "1" ]; then
        echo "2D:SafeFB" > /run/xp_video_mode
        unset SDL_VIDEODRIVER SDL_RENDER_DRIVER
        rm -f /run/qemu_vnc.sock /run/qmp.sock
        echo "[XpLinux-3D] Starting Safe-2D Framebuffer Mode (${RAM_MB}M RAM, $ACCEL_ARGS)..." >> /mnt/usb/xplinux3d_qemu.log 2>&1 || true
        /usr/bin/qemu-system-i386 \
            $ACCEL_ARGS \
            -M pc \
            -smp 2 \
            -m "${RAM_MB}M" \
            -rtc base=localtime,clock=host \
            -drive "file=$HDD_IMG,format=raw,if=ide,index=0,media=disk,cache=writeback" \
            $CD_ARGS \
            -netdev user,id=net0 \
            -device rtl8139,netdev=net0,romfile= \
            $AUDIO_ARGS \
            $MOUSE_ARGS \
            -serial none -parallel none -monitor none \
            -vga std \
            -vnc unix:/run/qemu_vnc.sock \
            -qmp unix:/run/qmp.sock,server=on,wait=off \
            >>/mnt/usb/xplinux3d_qemu.log 2>&1 &
        QEMU_PID=$!
        echo -500 > "/proc/$QEMU_PID/oom_score_adj" 2>/dev/null || true

        /usr/bin/xp_fb_viewer /run/qemu_vnc.sock /run/qmp.sock "$MOUSE_MODE" >/run/viewer.log 2>&1 || true

        for _i in $(seq 1 30); do
            kill -0 "$QEMU_PID" 2>/dev/null || break
            sleep 0.5
        done
        if kill -0 "$QEMU_PID" 2>/dev/null; then
            kill "$QEMU_PID" 2>/dev/null || true
            wait "$QEMU_PID" 2>/dev/null || true
            QEMU_RC=0
        else
            QEMU_RC=0
            wait "$QEMU_PID" 2>/dev/null || QEMU_RC=$?
        fi
    fi

    # If install-to-emmc / clean-emmc stopped QEMU from tty2/tty4 or SSH,
    # do NOT unmount /mnt/usb or power off behind the maintenance script!
    HAD_MAINT_HOLD=0
    while [ -f /run/emmc_install_active ] || [ -f /run/emmc_install_hold ]; do
        HAD_MAINT_HOLD=1
        sleep 1
    done

    # Clean guest shutdown (rc=0) or explicit user poweroff (Ctrl+Alt+F11 / Menu [O]):
    if [ -f /run/xp_shutdown_requested ] || [ "$QEMU_RC" = "0" ] || [ "$HAD_MAINT_HOLD" = "1" ]; then
        break
    fi

    # Unexpected non-zero QEMU exit (e.g. SIGSEGV/SIGABRT/OOM): do NOT yank power!
    # Restore tty1 text console + keyboard, persist diagnostics to xplinux3d_qemu.log,
    # and offer clean recovery instead of abruptly powering off the Compute Stick.
    /usr/bin/xp3d_hotkeyd --restore-tty /dev/tty1 >/dev/null 2>&1 || true
    echo "$QEMU_RC" > /run/xp_last_crash_rc
    {
        echo ""
        echo "============================================================================"
        echo "[XpLinux-3D] UNEXPECTED QEMU EXIT (code=$QEMU_RC) at $(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null || cat /proc/uptime)"
        echo "--- Host memory (free -m) ---"
        free -m 2>/dev/null || true
        echo "--- Recent kernel log (dmesg | tail -n 30) ---"
        dmesg 2>/dev/null | tail -n 30 || true
        echo "============================================================================"
    } >> /mnt/usb/xplinux3d_qemu.log 2>&1 || true
    sync

    if [ -f /run/xp_crash_hold ]; then
        while [ -f /run/xp_crash_hold ]; do
            sleep 1
        done
        [ -f /run/xp_shutdown_requested ] && break
        continue
    fi

    # Force a real kernel VT switch (tty1 -> tty2 -> tty1) + fb0 unblank so
    # i915drmfb (fbcon) immediately reclaims the HDMI CRTC scanout plane from
    # any crashed KMSDRM GBM buffer instead of leaving the last 3D frame frozen
    # until the user presses Ctrl+Alt+F12.
    echo 0 > /sys/class/graphics/fb0/blank 2>/dev/null || true
    chvt 2 2>/dev/null || true
    sleep 0.15
    chvt 1 2>/dev/null || true
    echo 0 > /sys/class/graphics/fb0/blank 2>/dev/null || true
    {
        printf '\033[2J\033[H\033[?25h'
        echo "============================================================================"
        echo "   XpLinux-3D Recovery: QEMU exited unexpectedly (exit code: $QEMU_RC)"
        echo "============================================================================"
        echo ""
        echo "   Power-off was prevented so you can inspect logs or relaunch Windows XP."
        echo "   Diagnostic log saved to: /mnt/usb/xplinux3d_qemu.log"
        echo "   (Press Ctrl+Alt+F2 for tty2 root shell, or Ctrl+Alt+F12 for setup menu.)"
        echo ""
        echo "   [Enter / R] Relaunch Windows XP"
        echo "   [2]         Relaunch Windows XP in Safe-2D mode"
        echo "   [S]         Open root shell here"
        echo "   [O]         Unmount disks cleanly and power off"
        echo ""
        printf "   Choice [R/2/S/O]: "
    } >/dev/tty1 2>/dev/null || true

    REC_ACT=""
    read -r REC_ACT </dev/tty1 2>/dev/null || sleep 5
    case "$REC_ACT" in
        [Oo])
            break
            ;;
        2)
            USE_KMSDRM=0
            ;;
        [Ss])
            setsid sh -c 'exec </dev/tty1 >/dev/tty1 2>&1; exec /bin/sh -l' || true
            ;;
        *)
            VIDEO_MODE=$(get_cfg VIDEO_MODE)
            [ -n "$VIDEO_MODE" ] || VIDEO_MODE="auto"
            MOUSE_RAW=$(get_cfg MOUSE)
            case "$MOUSE_RAW" in
                ps2|PS2|rel|relative) MOUSE_MODE="ps2"; MOUSE_ARGS="" ;;
                *) MOUSE_MODE="tablet"; MOUSE_ARGS="-usb -device usb-tablet,id=xp_tablet0" ;;
            esac
            ;;
    esac
done

SWAP_LOOP=$(cat /run/xpswap_loop 2>/dev/null || true)
if [ -n "$SWAP_LOOP" ]; then
    swapoff "$SWAP_LOOP" 2>/dev/null || true
    losetup -d "$SWAP_LOOP" 2>/dev/null || true
fi
sync
umount /sqfs 2>/dev/null || true
umount /mnt/esp 2>/dev/null || true
sync
mount -o remount,ro /mnt/usb 2>/dev/null || umount /mnt/usb 2>/dev/null || true
poweroff -f
EOF
chmod +x "$STAGE2/init_stage2.sh"

run_in_alpine mksquashfs "$STAGE2_REL" "$OUT_REL/xplinux3d.sqfs" -comp xz -Xbcj x86 -b 1M -noappend -quiet
cp -f "$IN_OUT/xplinux3d.sqfs" "$OUT/xplinux3d.sqfs"

# ============================================================================
# 7. Build Unified EFI-Stub Kernel (XPLINUX3D.EFI) + 32-bit IA32 BOOTIA32.EFI
# ============================================================================
echo "[*] [7/7] Building Unified EFI-Stub Kernel (XPLINUX3D.EFI) & 32-bit BOOTIA32.EFI..."
cp -f "$C/boot/vmlinuz-lts" "$OUT/vmlinuz"

run_in_alpine ukify build \
    --linux=/boot/vmlinuz-lts \
    --initrd="$OUT_REL/initrd.img" \
    --cmdline="console=tty0 quiet loglevel=3 vt.global_cursor_default=0 intel_idle.max_cstate=1 transparent_hugepage=madvise i915.fastboot=1" \
    --efi-arch=x64 \
    --stub=/usr/lib/systemd/boot/efi/linuxx64.efi.stub \
    --output="$OUT_REL/XPLINUX3D.EFI"
cp -f "$IN_OUT/XPLINUX3D.EFI" "$OUT/XPLINUX3D.EFI"

# Fetch 32-bit x86 grub-efi modules to produce standalone BOOTIA32.EFI (so Windows 32-bit BIOS mode works too!)
if [ ! -d "$C/usr/lib/grub/i386-efi" ]; then
    IA32_IDX="$ALPINE_MIRROR/main/x86/APKINDEX.tar.gz"
    fetch_url "$IA32_IDX" "$WORK/APKINDEX_x86.tar.gz"
    GVER=$(gzip -dc "$WORK/APKINDEX_x86.tar.gz" | tar -xOf - APKINDEX 2>/dev/null | awk '
        /^P:grub-efi$/ {found=1; next}
        found && /^V:/ {sub(/^V:/, ""); print; exit}
    ')
    if [ -n "$GVER" ]; then
        fetch_url "$ALPINE_MIRROR/main/x86/grub-efi-${GVER}.apk" "$WORK/grub-efi-ia32.apk"
        mkdir -p "$WORK/ia32_grub"
        gzip -dc "$WORK/grub-efi-ia32.apk" | tar -xf - -C "$WORK/ia32_grub" 2>/dev/null || \
            tar -xzf "$WORK/grub-efi-ia32.apk" -C "$WORK/ia32_grub" 2>/dev/null || true
        if [ -d "$WORK/ia32_grub/usr/lib/grub/i386-efi" ]; then
            mkdir -p "$C/usr/lib/grub"
            cp -a "$WORK/ia32_grub/usr/lib/grub/i386-efi" "$C/usr/lib/grub/"
        fi
        rm -rf "$WORK/ia32_grub" "$WORK/grub-efi-ia32.apk" "$WORK/APKINDEX_x86.tar.gz"
    fi
fi

if [ -d "$C/usr/lib/grub/i386-efi" ]; then
    GRUB_CAND_MODS="part_gpt part_msdos fat exfat ext2 normal configfile probe search search_fs_uuid search_fs_file search_label linux boot efi_gop all_video gfxterm font echo test ls reboot halt"
    GRUB_MODS=""
    for gm in $GRUB_CAND_MODS; do
        [ -f "$C/usr/lib/grub/i386-efi/${gm}.mod" ] && GRUB_MODS="$GRUB_MODS $gm"
    done
    # shellcheck disable=SC2086
    run_in_alpine grub-mkimage -O i386-efi -d /usr/lib/grub/i386-efi \
        -o "$OUT_REL/BOOTIA32.EFI" -p /EFI/BOOT $GRUB_MODS
    cp -f "$IN_OUT/BOOTIA32.EFI" "$OUT/BOOTIA32.EFI"
fi

rm -rf "$STAGE1" "$STAGE2" "$ISO_STAGE" "$C$SRC_REL"

echo "=== XpLinux-3D BUILD COMPLETE ==="
ls -lh "$OUT/XPLINUX3D.EFI" "$OUT/xplinux3d.sqfs" "$OUT/xp_3dfx_drivers.iso" \
       "$OUT/xp_fb_viewer" "$OUT/xp3d_hotkeyd" "$OUT/BOOTIA32.EFI" 2>/dev/null || true
