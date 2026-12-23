#!/bin/sh
# ==============================================================================
# build_drivers_xp.sh — Standalone Cross-Platform Windows XP SP3 Driver Builder
#
# Rebuilds the complete `drivers_xp/` guest 3D & 2D acceleration suite and packs
# `build/xp_3dfx_drivers.iso` directly from upstream + local C sources on macOS
# (`brew install mingw-w64 cdrtools`) or Linux (`i686-w64-mingw32-gcc`), without
# needing to build the Linux kernel, Alpine rootfs, Mesa, or QEMU.
#
# Components built & verified from source:
#   1. kjliew/qemu-3dfx guest OpenGL ICD (`OPENGL/opengl32.dll`, `wglinfo.exe`,
#      `DEMO/wglgears.exe`) patched via `patches/patch_wrapgl32_xp3d.py`
#   2. kjliew/qemu-3dfx guest 3dfx Glide 1/2/3 (`GLIDE/glide.dll`, `glide2x.dll`,
#      `glide3x.dll`, `instdrv.exe`, `fxptl.sys`, `fxmemmap.vxd`)
#   3. First-party XP SP3 recovery & windowed 3D test suite (`src/win32_tests/`:
#      `xp3d_unfreeze.exe`, `wgl_window_test.exe`, `d3d7_window_test.exe`,
#      `d3d9_window_test.exe`)
#   4. FunkyFr3sh/cnc-ddraw v7.1.0.0+xp3d (`CNC_DDRAW_2D/ddraw.dll` patched via
#      `patches/cnc-ddraw-starcraft-briefing-palette.patch` + `ddraw*.ini` +
#      `Shaders/`)
#   5. LGPL WineD3D 1.8.7 (`WINED3D_DX/`, SHA-256 verified) + CRLF `.BAT` game
#      installers (`INSTALL_3D_DRIVERS.BAT`, `ENABLE_3D_FOR_GAME.BAT`,
#      `ENABLE_2D_DDRAW_FOR_GAME.BAT`, `DISABLE_3D_FOR_GAME.BAT`,
#      `TEST_3D_GEARS.BAT`, `README_3D.TXT`, `AUTORUN.INF`)
#
# Usage:
#   ./scripts/build_drivers_xp.sh                 # Native macOS/Linux (or Docker fallback)
#   ./scripts/build_drivers_xp.sh --docker        # Build inside alpine:latest container
#   ./scripts/build_drivers_xp.sh --clean         # Rebuild from clean object directories
#   ./scripts/build_drivers_xp.sh --no-iso        # Populate drivers_xp/ without packing ISO
# ==============================================================================
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJ_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"

OUT_DIR="$PROJ_DIR/drivers_xp"
ISO_OUT="$PROJ_DIR/build/xp_3dfx_drivers.iso"
WORK_DIR="${WORK_DIR:-$PROJ_DIR/.work_drivers_xp}"
CACHE_DIR=""
PACK_ISO=1
USE_DOCKER=0
CLEAN_BUILD=0
DISTCLEAN=0

while [ $# -gt 0 ]; do
    case "$1" in
        --out-dir)    OUT_DIR="$2"; shift 2 ;;
        --iso)        ISO_OUT="$2"; shift 2 ;;
        --work-dir)   WORK_DIR="$2"; shift 2 ;;
        --cache-dir)  CACHE_DIR="$2"; shift 2 ;;
        --no-iso)     PACK_ISO=0; shift ;;
        --docker)     USE_DOCKER=1; shift ;;
        --clean)      CLEAN_BUILD=1; shift ;;
        --distclean)  CLEAN_BUILD=1; DISTCLEAN=1; shift ;;
        -h|--help)
            sed -n '2,31p' "$0"
            exit 0
            ;;
        *)
            echo "Unknown option: $1 (try --help)" >&2
            exit 1
            ;;
    esac
done

if [ -z "$CACHE_DIR" ]; then
    CACHE_DIR="$WORK_DIR/cache"
fi

# Upstream source versions & pinned SHA-256 checksums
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

# ------------------------------------------------------------------------------
# Detect local i686-w64-mingw32 toolchain or delegate to Docker if requested
# ------------------------------------------------------------------------------
REAL_MINGW_GCC=$(command -v i686-w64-mingw32-gcc 2>/dev/null || true)
if [ "$USE_DOCKER" = "0" ] && [ -z "$REAL_MINGW_GCC" ]; then
    if command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1; then
        echo "[*] i686-w64-mingw32-gcc not found on host; falling back to Docker (alpine:latest)..."
        USE_DOCKER=1
    else
        echo "ERROR: i686-w64-mingw32-gcc not found (and Docker is unavailable)." >&2
        echo "  macOS         : brew install mingw-w64 cdrtools" >&2
        echo "  Debian/Ubuntu : sudo apt install gcc-mingw-w64-i686 binutils-mingw-w64-i686 genisoimage" >&2
        echo "  Alpine Linux  : apk add build-base i686-mingw-w64-gcc git patch python3 curl cdrkit vim" >&2
        exit 1
    fi
fi

if [ "$USE_DOCKER" = "1" ]; then
    mkdir -p "$PROJ_DIR/.work_drivers_xp/cache" "$PROJ_DIR/build"
    DOCKER_FLAGS=""
    if [ "$PACK_ISO" = "0" ]; then DOCKER_FLAGS="$DOCKER_FLAGS --no-iso"; fi
    if [ "$CLEAN_BUILD" = "1" ]; then DOCKER_FLAGS="$DOCKER_FLAGS --clean"; fi
    exec docker run --rm \
        -v "$PROJ_DIR:/src" \
        alpine:latest \
        sh -ec "apk add --no-cache build-base cdrkit curl git i686-mingw-w64-gcc patch perl python3 xxd >/dev/null && \
                sh /src/scripts/build_drivers_xp.sh --work-dir /var/tmp/xp_drv_work --cache-dir /src/.work_drivers_xp/cache $DOCKER_FLAGS"
fi

for tool in i686-w64-mingw32-dlltool i686-w64-mingw32-windres i686-w64-mingw32-strip i686-w64-mingw32-objdump git make patch python3; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "ERROR: Required build tool '$tool' not found in PATH." >&2
        exit 1
    fi
done

if [ "$DISTCLEAN" = "1" ]; then
    rm -rf "$WORK_DIR"
elif [ "$CLEAN_BUILD" = "1" ]; then
    rm -rf "$WORK_DIR/build" "$WORK_DIR/stage"
fi

BUILD_DIR="$WORK_DIR/build"
STAGE_DIR="$WORK_DIR/stage"
SHIM_BIN="$WORK_DIR/bin"
mkdir -p "$BUILD_DIR" "$CACHE_DIR" "$SHIM_BIN"

fetch_verified() {
    url="$1"
    dest="$2"
    expected_sha="$3"
    if [ -f "$dest" ]; then
        got=$(python3 -c 'import hashlib,sys; print(hashlib.sha256(open(sys.argv[1],"rb").read()).hexdigest())' "$dest")
        if [ "$got" = "$expected_sha" ]; then
            return 0
        fi
        rm -f "$dest"
    fi
    echo "      Downloading $url ..."
    if command -v curl >/dev/null 2>&1; then
        curl -fL --retry 3 "$url" -o "$dest.part"
    elif command -v wget >/dev/null 2>&1; then
        wget -O "$dest.part" "$url"
    else
        echo "ERROR: Neither curl nor wget is installed." >&2
        exit 1
    fi
    got=$(python3 -c 'import hashlib,sys; print(hashlib.sha256(open(sys.argv[1],"rb").read()).hexdigest())' "$dest.part")
    if [ "$got" != "$expected_sha" ]; then
        rm -f "$dest.part"
        echo "ERROR: SHA-256 mismatch for $(basename "$dest"): got $got, expected $expected_sha" >&2
        exit 1
    fi
    mv -f "$dest.part" "$dest"
}

write_crlf() {
    python3 -c '
import sys
data = sys.stdin.read().replace("\r\n", "\n").rstrip("\n") + "\n"
open(sys.argv[1], "wb").write(data.replace("\n", "\r\n").encode("utf-8"))
' "$1"
}

# ------------------------------------------------------------------------------
# Prepare XP SP3 (NT 5.1 + legacy msvcrt.dll) compiler & gendef/shasum shims
# ------------------------------------------------------------------------------
CRT_FLAG="-mcrtdll=msvcrt-os"
if ! printf 'int main(void){return 0;}\n' | "$REAL_MINGW_GCC" -x c - "$CRT_FLAG" -o "$BUILD_DIR/.crt_probe.exe" 2>/dev/null; then
    CRT_FLAG="-mcrtdll=msvcrt"
fi
rm -f "$BUILD_DIR/.crt_probe.exe"

cat > "$SHIM_BIN/i686-w64-mingw32-gcc" << EOF
#!/bin/sh
exec "$REAL_MINGW_GCC" $CRT_FLAG -D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -static-libgcc \\
    -Wl,--major-subsystem-version,5,--minor-subsystem-version,1,--major-os-version,5,--minor-os-version,1 "\$@"
EOF
chmod +x "$SHIM_BIN/i686-w64-mingw32-gcc"

cat > "$SHIM_BIN/gendef" << EOF
#!/bin/sh
exec python3 "$PROJ_DIR/scripts/gendef_pe32.py" "\$@"
EOF
chmod +x "$SHIM_BIN/gendef"

if ! command -v shasum >/dev/null 2>&1; then
    cat > "$SHIM_BIN/shasum" << 'EOF'
#!/bin/sh
exec python3 - "$@" << 'PY'
import hashlib, sys
for p in sys.argv[1:]:
    h = hashlib.sha1(open(p, "rb").read()).hexdigest()
    print(f"{h}  {p}")
PY
EOF
    chmod +x "$SHIM_BIN/shasum"
fi

if ! command -v xxd >/dev/null 2>&1; then
    cat > "$SHIM_BIN/xxd" << 'EOF'
#!/bin/sh
if [ "${1:-}" != "-r" ]; then
    echo "xxd shim only supports -r" >&2
    exit 1
fi
exec python3 - "$2" "$3" << 'PY'
import re, sys
out = bytearray()
for line in open(sys.argv[1], "r", encoding="ascii", errors="ignore"):
    m = re.match(r"^[0-9a-fA-F]+:\s*([0-9a-fA-F ]+?)(?:\s{2,}.*)?$", line.rstrip("\r\n"))
    if m:
        out.extend(bytes.fromhex(m.group(1).replace(" ", "")))
open(sys.argv[2], "wb").write(out)
PY
EOF
    chmod +x "$SHIM_BIN/xxd"
fi

export PATH="$SHIM_BIN:$PATH"

NJOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2)

# ==============================================================================
# [1/5] Build kjliew/qemu-3dfx Guest OpenGL (WRAPGL32) & 3dfx Glide Wrappers
# ==============================================================================
echo "=== [1/5] Building kjliew/qemu-3dfx Guest OpenGL (WRAPGL32) & 3dfx Glide Wrappers ==="
if [ ! -d "$CACHE_DIR/qemu-3dfx/.git" ]; then
    echo "      Cloning https://github.com/kjliew/qemu-3dfx.git ..."
    rm -rf "$CACHE_DIR/qemu-3dfx.tmp"
    git clone --depth 1 https://github.com/kjliew/qemu-3dfx.git "$CACHE_DIR/qemu-3dfx.tmp"
    mv "$CACHE_DIR/qemu-3dfx.tmp" "$CACHE_DIR/qemu-3dfx"
fi

if [ ! -d "$BUILD_DIR/qemu-3dfx/.git" ]; then
    rm -rf "$BUILD_DIR/qemu-3dfx"
    cp -R "$CACHE_DIR/qemu-3dfx" "$BUILD_DIR/qemu-3dfx"
fi

# Reset and re-apply portable Makefile adjustments + XP3D wrapgl32.c patches cleanly
git -C "$BUILD_DIR/qemu-3dfx" checkout -- \
    wrappers/mesa/src/wrapgl32.c \
    wrappers/mesa/src/Makefile.in \
    wrappers/3dfx/src/Makefile.in \
    wrappers/3dfx/drv/Makefile

python3 "$PROJ_DIR/patches/patch_wrapgl32_xp3d.py" \
    "$BUILD_DIR/qemu-3dfx/wrappers/mesa/src/wrapgl32.c"

python3 - "$BUILD_DIR/qemu-3dfx" << 'PY_QFX_MK'
import os, pathlib, re, sys

qfx = pathlib.Path(sys.argv[1])

def prep_makefile(src_in, out_mk):
    txt = src_in.read_text(encoding="utf-8")
    txt = txt.replace("-march=x86-64-v2", "-march=pentium4 -msse2")
    txt = re.sub(r"(?m)^CROSS=.*$", "CROSS=i686-w64-mingw32-", txt)
    txt = re.sub(r"(?m)^RC=(?!\$\(CROSS\))", "RC=$(CROSS)", txt)
    txt = re.sub(r"(?m)^STRIP=(?!\$\(CROSS\))", "STRIP=$(CROSS)", txt)
    txt = re.sub(r"(?m)^DLLTOOL=(?!\$\(CROSS\))", "DLLTOOL=$(CROSS)", txt)
    txt = re.sub(r"(?m)^TOOLS=wglinfo\.exe.*$", "TOOLS=", txt)
    txt = re.sub(r"(?m)^\t@if \[ \"\$\$MSYSTEM\" != \"MINGW32\" \].*\n", "", txt)
    txt = re.sub(r"(?m)^\t@make -C \.\./(?:dxe|ovl).*\n", "", txt)
    txt = txt.replace("$(CROSS)objdump -x", "objdump -x").replace("objdump -x", "$(CROSS)objdump -x")
    txt = txt.replace('@echo -n "  REV $@"', '@printf "  REV %s " "$@"')
    out_mk.parent.mkdir(parents=True, exist_ok=True)
    out_mk.write_text(txt, encoding="utf-8")

drv_mk = qfx / "wrappers/3dfx/drv/Makefile"
drv_txt = drv_mk.read_text(encoding="utf-8").replace("-march=x86-64-v2", "-march=pentium4 -msse2")
drv_mk.write_text(drv_txt, encoding="utf-8")

prep_makefile(qfx / "wrappers/3dfx/src/Makefile.in", qfx / "wrappers/3dfx/build/Makefile")
prep_makefile(qfx / "wrappers/mesa/src/Makefile.in", qfx / "wrappers/mesa/build/Makefile")
PY_QFX_MK

(
    cd "$BUILD_DIR/qemu-3dfx/wrappers/3dfx/build"
    rm -f ./*.o ./*.c ./*.def ./*.a ./*.dll ./*.vxd ./*.sys ./*.exe
    make -j1
    i686-w64-mingw32-strip --strip-unneeded glide.dll glide2x.dll glide3x.dll instdrv.exe
)

(
    cd "$BUILD_DIR/qemu-3dfx/wrappers/mesa/build"
    rm -f ./*.o ./*.c ./*.def ./*.dll ./*.exe
    make -j1
    i686-w64-mingw32-strip --strip-unneeded opengl32.dll

    mkdir -p "$BUILD_DIR/wgl_shim/GL"
    printf '#include <GL/wglext.h>\n' > "$BUILD_DIR/wgl_shim/GL/wgl.h"
    i686-w64-mingw32-gcc -march=pentium4 -msse2 -O2 -s \
        -I"$BUILD_DIR/wgl_shim" ../src/wglinfo.c -o wglinfo.exe -lgdi32 -lopengl32
    i686-w64-mingw32-gcc -march=pentium4 -msse2 -O2 -s \
        -I"$BUILD_DIR/wgl_shim" ../demos/wglgears.c -o wglgears.exe -lgdi32 -lopengl32 -lm
)

# ==============================================================================
# [2/5] Build First-Party XP SP3 Utilities & Windowed 3D Tests (src/win32_tests/)
# ==============================================================================
echo "=== [2/5] Building First-Party XP SP3 Recovery & Windowed 3D Tests (src/win32_tests/) ==="
mkdir -p "$BUILD_DIR/win32_tests_out"
make -C "$PROJ_DIR/src/win32_tests" clean
make -C "$PROJ_DIR/src/win32_tests" -j"$NJOBS" CC="$SHIM_BIN/i686-w64-mingw32-gcc"
for exe in xp3d_unfreeze.exe wgl_window_test.exe d3d7_window_test.exe d3d9_window_test.exe; do
    cp -f "$PROJ_DIR/src/win32_tests/$exe" "$BUILD_DIR/win32_tests_out/$exe"
done
make -C "$PROJ_DIR/src/win32_tests" clean

# ==============================================================================
# [3/5] Fetch WineD3D 1.8.7 & Build Patched cnc-ddraw v7.1.0.0+xp3d
# ==============================================================================
echo "=== [3/5] Staging WineD3D ${WINED3D_VER} & Compiling Patched cnc-ddraw v${CNCDDRAW_VER}+xp3d ==="
fetch_verified "$WINED3D_URL"      "$CACHE_DIR/$WINED3D_ZIP"      "$WINED3D_SHA256"
fetch_verified "$CNCDDRAW_URL"     "$CACHE_DIR/$CNCDDRAW_ZIP"     "$CNCDDRAW_SHA256"
fetch_verified "$CNCDDRAW_SRC_URL" "$CACHE_DIR/$CNCDDRAW_SRC_TAR" "$CNCDDRAW_SRC_SHA256"

rm -rf "$BUILD_DIR/cnc-ddraw-build"
mkdir -p "$BUILD_DIR/cnc-ddraw-build"
tar -xzf "$CACHE_DIR/$CNCDDRAW_SRC_TAR" -C "$BUILD_DIR/cnc-ddraw-build" --strip-components=1
patch -d "$BUILD_DIR/cnc-ddraw-build" -p1 < "$PROJ_DIR/patches/cnc-ddraw-starcraft-briefing-palette.patch"
python3 -c '
import pathlib, re, sys
p = pathlib.Path(sys.argv[1]) / "Makefile"
t = p.read_text(encoding="utf-8")
t = re.sub(r"\$\(shell git [^)]+\)", "xp3d", t)
p.write_text(t, encoding="utf-8")
' "$BUILD_DIR/cnc-ddraw-build"
make -C "$BUILD_DIR/cnc-ddraw-build" -j"$NJOBS" \
    CC="$SHIM_BIN/i686-w64-mingw32-gcc" \
    WINDRES="i686-w64-mingw32-windres" \
    CPPFLAGS="" \
    COMMIT="v${CNCDDRAW_VER}+xp3d" \
    BRANCH="xp3d" \
    CFLAGS="-Iinc -O2 -Wall -std=c99 -march=pentium4 -msse2 $CRT_FLAG" \
    LDFLAGS="-Wl,--enable-stdcall-fixup -s -static -shared $CRT_FLAG -Wl,--major-subsystem-version,5,--minor-subsystem-version,1,--major-os-version,5,--minor-os-version,1"

# ==============================================================================
# [4/5] Assemble Complete Guest Driver Tree & Audit XP SP3 PE Imports
# ==============================================================================
echo "=== [4/5] Assembling Guest Driver Tree ($OUT_DIR) & Auditing XP SP3 PE Imports ==="
rm -rf "$STAGE_DIR"
mkdir -p "$STAGE_DIR/OPENGL" "$STAGE_DIR/GLIDE" "$STAGE_DIR/WINED3D_DX" "$STAGE_DIR/CNC_DDRAW_2D" \
         "$STAGE_DIR/DEMO/OPENGL_WINDOWED" "$STAGE_DIR/DEMO/DIRECTX_WINDOWED"

# Preserve drivers_xp/README.md if present in OUT_DIR or repo drivers_xp/
if [ -f "$OUT_DIR/README.md" ]; then
    cp -f "$OUT_DIR/README.md" "$STAGE_DIR/README.md"
elif [ -f "$PROJ_DIR/drivers_xp/README.md" ]; then
    cp -f "$PROJ_DIR/drivers_xp/README.md" "$STAGE_DIR/README.md"
fi

MESA_BUILD="$BUILD_DIR/qemu-3dfx/wrappers/mesa/build"
GLIDE_BUILD="$BUILD_DIR/qemu-3dfx/wrappers/3dfx/build"
WTEST_OUT="$BUILD_DIR/win32_tests_out"

cp -f "$MESA_BUILD/opengl32.dll"      "$STAGE_DIR/OPENGL/opengl32.dll"
cp -f "$MESA_BUILD/wglinfo.exe"       "$STAGE_DIR/OPENGL/wglinfo.exe"
cp -f "$WTEST_OUT/xp3d_unfreeze.exe"  "$STAGE_DIR/OPENGL/xp3d_unfreeze.exe"

for gf in glide.dll glide2x.dll glide3x.dll fxptl.sys fxmemmap.vxd instdrv.exe; do
    cp -f "$GLIDE_BUILD/$gf" "$STAGE_DIR/GLIDE/$gf"
done

cp -f "$MESA_BUILD/opengl32.dll"      "$STAGE_DIR/DEMO/opengl32.dll"
cp -f "$MESA_BUILD/wglgears.exe"      "$STAGE_DIR/DEMO/wglgears.exe"
cp -f "$MESA_BUILD/wglinfo.exe"       "$STAGE_DIR/DEMO/wglinfo.exe"
cp -f "$WTEST_OUT/xp3d_unfreeze.exe"  "$STAGE_DIR/DEMO/xp3d_unfreeze.exe"

python3 - "$CACHE_DIR/$WINED3D_ZIP" "$STAGE_DIR/WINED3D_DX" << 'PY_UNZIP_WINE'
import os, sys, zipfile
with zipfile.ZipFile(sys.argv[1], "r") as zf:
    zf.extractall(sys.argv[2])
PY_UNZIP_WINE
cp -f "$MESA_BUILD/opengl32.dll"      "$STAGE_DIR/WINED3D_DX/opengl32.dll"

python3 - "$CACHE_DIR/$CNCDDRAW_ZIP" "$STAGE_DIR/CNC_DDRAW_2D" << 'PY_UNZIP_CNC'
import os, pathlib, re, sys, zipfile

zip_path, dst_root = sys.argv[1], pathlib.Path(sys.argv[2])
skip = {"cnc-ddraw config.exe", "Shaders/shader-package.zip"}
with zipfile.ZipFile(zip_path, "r") as zf:
    for info in zf.infolist():
        norm = info.filename.replace("\\", "/")
        if norm in skip or norm.endswith("/"):
            continue
        target = dst_root / norm
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(zf.read(info.filename))

raw = (dst_root / "ddraw.ini").read_bytes().decode("utf-8", "replace").replace("\r\n", "\n")

def patch_key(txt, key, val):
    return re.sub(rf"(?m)^({re.escape(key)}=).*$", rf"\g<1>{val}", txt, count=1)

base = raw
for k, v in [
    ("fullscreen", "true"),
    ("maintas", "true"),
    ("maxfps", "60"),
    ("shader", "Bilinear"),
    ("renderer", "opengl"),
    ("savesettings", "0"),
    ("minfps", "0"),
    ("nonexclusive", "true"),
    ("adjmouse", "true"),
]:
    base = patch_key(base, k, v)
base = re.sub(r"(?m)^renderer=direct3d9$", "renderer=opengl", base)
base = re.sub(
    r"(?m)^\[StarCraft\]\ngame_handles_close=true$",
    "[StarCraft]\ngame_handles_close=true\nrenderer=gdi",
    base,
)

hdr_gl = (
    "; ==========================================================================\n"
    "; XpLinux-3D Verified cnc-ddraw v7.1.0.0+xp3d Configuration -- OpenGL Mode\n"
    "; Target: Windows XP SP3 (i686, NT 5.1) + qemu-3dfx mesapt (OpenGL 4.2 Compat)\n"
    "; Includes fix for cnc-ddraw#415/#510 (StarCraft smackw32 RealizePalette bug)\n"
    "; Note: [StarCraft] overrides renderer=gdi so GDI dialogs stay visible on KMSDRM\n"
    "; ==========================================================================\n\n"
)
hdr_gdi = (
    "; ==========================================================================\n"
    "; XpLinux-3D Verified cnc-ddraw v7.1.0.0+xp3d Configuration -- Pure GDI Mode\n"
    "; Target: Windows XP SP3 (i686, NT 5.1) software Win32 GDI StretchDIBits path\n"
    "; Includes fix for cnc-ddraw#415/#510 (StarCraft smackw32 RealizePalette bug)\n"
    "; - Requires NO opengl32.dll or 3D context; renders via 2D KMSDRM SDL_Renderer\n"
    "; - Preserves 4:3 aspect ratio (maintas=true) and QEMU usb-tablet mouse scaling\n"
    "; ==========================================================================\n\n"
)

gl_txt = hdr_gl + base
gdi_body = patch_key(base, "shader", "None")
gdi_body = re.sub(r"(?m)^renderer=opengl$", "renderer=gdi", gdi_body)
gdi_txt = hdr_gdi + gdi_body

for name, content in [
    ("ddraw_opengl.ini", gl_txt),
    ("ddraw_gdi.ini", gdi_txt),
    ("ddraw.ini", gl_txt),
]:
    (dst_root / name).write_bytes(content.replace("\n", "\r\n").encode("utf-8"))
PY_UNZIP_CNC

cp -f "$BUILD_DIR/cnc-ddraw-build/ddraw.dll" "$STAGE_DIR/CNC_DDRAW_2D/ddraw.dll"
cp -f "$MESA_BUILD/opengl32.dll"             "$STAGE_DIR/CNC_DDRAW_2D/opengl32.dll"

cp -f "$MESA_BUILD/opengl32.dll"             "$STAGE_DIR/DEMO/OPENGL_WINDOWED/opengl32.dll"
cp -f "$WTEST_OUT/wgl_window_test.exe"       "$STAGE_DIR/DEMO/OPENGL_WINDOWED/wgl_window_test.exe"
cp -f "$MESA_BUILD/wglinfo.exe"              "$STAGE_DIR/DEMO/OPENGL_WINDOWED/wglinfo.exe"

for dxf in opengl32.dll wined3d.dll libwine.dll ddraw.dll d3d8.dll d3d9.dll; do
    cp -f "$STAGE_DIR/WINED3D_DX/$dxf" "$STAGE_DIR/DEMO/DIRECTX_WINDOWED/$dxf"
done
cp -f "$WTEST_OUT/d3d9_window_test.exe"      "$STAGE_DIR/DEMO/DIRECTX_WINDOWED/d3d9_window_test.exe"
cp -f "$WTEST_OUT/d3d7_window_test.exe"      "$STAGE_DIR/DEMO/DIRECTX_WINDOWED/d3d7_window_test.exe"

write_crlf "$STAGE_DIR/AUTORUN.INF" << 'EOF'
[autorun]
label=XpLinux-3D Drivers (OpenGL + Glide + Direct3D + 2D DDraw)
open=INSTALL_3D_DRIVERS.BAT
EOF

write_crlf "$STAGE_DIR/TEST_3D_GEARS.BAT" << 'EOF'
@echo off
title XpLinux-3D Hardware OpenGL 3.3 Verification (Mesa Intel HD Graphics Gen7)
echo ============================================================================
echo  XpLinux-3D — Querying Host OpenGL Renderer via qemu-3dfx mesapt...
echo ============================================================================
cd /d "%~dp0DEMO"
wglinfo.exe | findstr /I "GL_VENDOR GL_RENDERER GL_VERSION"
echo.
echo Launching hardware-accelerated 3D OpenGL Gears (close window or press Esc)...
wglgears.exe -info
pause
EOF

write_crlf "$STAGE_DIR/INSTALL_3D_DRIVERS.BAT" << 'EOF'
@echo off
title XpLinux-3D — Windows XP SP3 3Dfx Glide, OpenGL, Direct3D & 2D DirectDraw Setup
echo ============================================================================
echo  Intel Compute Stick (STCK1A8LFC) — XpLinux-3D Guest Driver Setup
echo ============================================================================
echo.
echo [1/3] Installing 3Dfx Glide kernel mapper (FXPTL.SYS) + Glide 1/2/3 DLLs...
copy /Y "%~dp0GLIDE\fxptl.sys"   "%SystemRoot%\system32\drivers\fxptl.sys" >nul
copy /Y "%~dp0GLIDE\glide.dll"   "%SystemRoot%\system32\glide.dll" >nul
copy /Y "%~dp0GLIDE\glide2x.dll" "%SystemRoot%\system32\glide2x.dll" >nul
copy /Y "%~dp0GLIDE\glide3x.dll" "%SystemRoot%\system32\glide3x.dll" >nul
pushd "%~dp0GLIDE"
instdrv.exe
popd
echo.
echo [2/3] Creating C:\3DFX_WRAPPERS helper folder on C:\...
if not exist "C:\3DFX_WRAPPERS\OPENGL_ONLY" mkdir "C:\3DFX_WRAPPERS\OPENGL_ONLY"
if not exist "C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL" mkdir "C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL"
if not exist "C:\3DFX_WRAPPERS\CNC_DDRAW_2D" mkdir "C:\3DFX_WRAPPERS\CNC_DDRAW_2D"
if not exist "C:\3DFX_WRAPPERS\DEMO" mkdir "C:\3DFX_WRAPPERS\DEMO"
if not exist "C:\3DFX_WRAPPERS\DEMO\OPENGL_WINDOWED" mkdir "C:\3DFX_WRAPPERS\DEMO\OPENGL_WINDOWED"
if not exist "C:\3DFX_WRAPPERS\DEMO\DIRECTX_WINDOWED" mkdir "C:\3DFX_WRAPPERS\DEMO\DIRECTX_WINDOWED"
copy /Y "%~dp0OPENGL\opengl32.dll"              "C:\3DFX_WRAPPERS\OPENGL_ONLY\" >nul
copy /Y "%~dp0OPENGL\xp3d_unfreeze.exe"         "C:\3DFX_WRAPPERS\OPENGL_ONLY\" >nul
copy /Y "%~dp0OPENGL\xp3d_unfreeze.exe"         "%SystemRoot%\system32\xp3d_unfreeze.exe" >nul
copy /Y "%~dp0WINED3D_DX\*.dll"                 "C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL\" >nul
copy /Y "%~dp0CNC_DDRAW_2D\ddraw.dll"           "C:\3DFX_WRAPPERS\CNC_DDRAW_2D\" >nul
copy /Y "%~dp0CNC_DDRAW_2D\opengl32.dll"        "C:\3DFX_WRAPPERS\CNC_DDRAW_2D\" >nul
copy /Y "%~dp0CNC_DDRAW_2D\*.ini"               "C:\3DFX_WRAPPERS\CNC_DDRAW_2D\" >nul
if exist "%~dp0CNC_DDRAW_2D\Shaders\*" xcopy /E /I /Y /Q "%~dp0CNC_DDRAW_2D\Shaders" "C:\3DFX_WRAPPERS\CNC_DDRAW_2D\Shaders" >nul
copy /Y "%~dp0DEMO\*.*"                         "C:\3DFX_WRAPPERS\DEMO\" >nul
copy /Y "%~dp0DEMO\OPENGL_WINDOWED\*.*"         "C:\3DFX_WRAPPERS\DEMO\OPENGL_WINDOWED\" >nul
copy /Y "%~dp0DEMO\DIRECTX_WINDOWED\*.*"        "C:\3DFX_WRAPPERS\DEMO\DIRECTX_WINDOWED\" >nul
copy /Y "%~dp0ENABLE_3D_FOR_GAME.BAT"           "C:\3DFX_WRAPPERS\" >nul
copy /Y "%~dp0ENABLE_2D_DDRAW_FOR_GAME.BAT"     "C:\3DFX_WRAPPERS\" >nul
copy /Y "%~dp0DISABLE_3D_FOR_GAME.BAT"          "C:\3DFX_WRAPPERS\" >nul
echo.
echo [3/3] Done! How to accelerate games in Windows XP:
echo   * 3Dfx Glide games : Work system-wide automatically right now!
echo   * OpenGL games     : Copy C:\3DFX_WRAPPERS\OPENGL_ONLY\opengl32.dll
echo                        into the game's .exe folder (do NOT overwrite System32!).
echo   * 3D DirectX 7/8/9 : Drag the game folder, .exe, or Desktop .lnk shortcut
echo                        onto C:\3DFX_WRAPPERS\ENABLE_3D_FOR_GAME.BAT.
echo   * 2D DirectDraw    : Drag 8-bit/16-bit classics (StarCraft, Diablo, C^&C, AoE)
echo                        onto C:\3DFX_WRAPPERS\ENABLE_2D_DDRAW_FOR_GAME.BAT
echo                        (ENABLE_3D_FOR_GAME.BAT also auto-detects these!).
echo.
echo Launching 3D OpenGL Gears test to verify hardware acceleration...
"C:\3DFX_WRAPPERS\DEMO\wglgears.exe" -info
pause
EOF

write_crlf "$STAGE_DIR/ENABLE_3D_FOR_GAME.BAT" << 'EOF'
@echo off
setlocal EnableExtensions
call :parse_flags %*

echo ============================================================================
echo   XpLinux-3D -- Enable 3D Hardware Acceleration (DirectX 7/8/9 / OpenGL)
echo ============================================================================
echo.

set "RAW_ARG=%~1"
if defined RAW_ARG goto :have_input
echo Drag-and-drop a game folder, game .exe, or Desktop .lnk shortcut onto this
echo script, or enter its path below:
set "USER_IN="
set /p USER_IN="Game folder / .exe / .lnk: "
if not defined USER_IN goto :fail_input
set "RAW_ARG=%USER_IN%"

:have_input
call :resolve_target
if errorlevel 1 goto :end_fail

if "%FORCE_WINED3D%"=="1" goto :locate_src

set "DETECTED_2D="
for %%G in (
    "StarCraft.exe"
    "Diablo.exe"
    "hellfire.exe"
    "Warcraft II BNE.exe"
    "war2bne.exe"
    "C&C95.exe"
    "ra95.exe"
    "SUN.EXE"
    "ra2.exe"
    "gamemd.exe"
    "empires.exe"
    "empiresx.exe"
    "empires2.exe"
    "age2_x1.exe"
    "falloutw.exe"
    "fallout2.exe"
    "Baldur.exe"
    "torment.exe"
    "icewind.exe"
    "iwd2.exe"
    "Heroes2W.exe"
    "Heroes3.exe"
    "Heroes3 HD.exe"
) do if /I "%TARGET_EXE%"=="%%~G" set "DETECTED_2D=%%~G"

if defined DETECTED_2D goto :warn_2d_game

for %%G in (
    "StarCraft.exe"
    "Diablo.exe"
    "hellfire.exe"
    "Warcraft II BNE.exe"
    "war2bne.exe"
    "C&C95.exe"
    "ra95.exe"
    "SUN.EXE"
    "ra2.exe"
    "gamemd.exe"
    "empires.exe"
    "empiresx.exe"
    "empires2.exe"
    "age2_x1.exe"
    "falloutw.exe"
    "fallout2.exe"
    "Heroes3.exe"
) do if not defined DETECTED_2D if exist "%TARGET_DIR%\%%~G" set "DETECTED_2D=%%~G"

if not defined DETECTED_2D if exist "%TARGET_DIR%\game.exe" if exist "%TARGET_DIR%\blowfish.dll" set "DETECTED_2D=game.exe (Westwood 2D)"
if not defined DETECTED_2D goto :locate_src

:warn_2d_game
echo.
echo [!] DETECTED 2D DIRECTDRAW CLASSIC GAME: %DETECTED_2D%
echo     Target folder: "%TARGET_DIR%"
echo.
echo     8-bit/16-bit 2D DirectDraw classics (StarCraft, Diablo, C^&C, AoE, Fallout)
echo     work best with cnc-ddraw (ENABLE_2D_DDRAW_FOR_GAME.BAT), NOT WineD3D!
echo     WineD3D is meant for 3D Direct3D 7/8/9 games.
echo.

set "HELPER_2D="
if exist "%~dp0ENABLE_2D_DDRAW_FOR_GAME.BAT" set "HELPER_2D=%~dp0ENABLE_2D_DDRAW_FOR_GAME.BAT"
if not defined HELPER_2D if exist "C:\3DFX_WRAPPERS\ENABLE_2D_DDRAW_FOR_GAME.BAT" set "HELPER_2D=C:\3DFX_WRAPPERS\ENABLE_2D_DDRAW_FOR_GAME.BAT"

if not defined HELPER_2D goto :prompt_wined3d_only
if "%NO_PAUSE%"=="1" goto :delegate_2d

set "ANS="
set /p ANS="Run ENABLE_2D_DDRAW_FOR_GAME.BAT instead? [Y=Recommended / W=Force WineD3D / Q=Cancel] (default=Y): "
if not defined ANS goto :delegate_2d
if /I "%ANS%"=="Y" goto :delegate_2d
if /I "%ANS%"=="W" goto :locate_src
echo [*] Cancelled without modifying "%TARGET_DIR%".
goto :end_ok

:delegate_2d
echo [*] Delegating to "%HELPER_2D%" ...
if "%NO_PAUSE%"=="1" call "%HELPER_2D%" "%TARGET_DIR%" /Y
if not "%NO_PAUSE%"=="1" call "%HELPER_2D%" "%TARGET_DIR%"
exit /b %ERRORLEVEL%

:prompt_wined3d_only
if "%NO_PAUSE%"=="1" goto :end_fail
set "ANS="
set /p ANS="ENABLE_2D_DDRAW_FOR_GAME.BAT not found. Force WineD3D anyway? [W=Force / Q=Cancel]: "
if /I "%ANS%"=="W" goto :locate_src
goto :end_fail

:locate_src
set "SRC_DIR="
if exist "%~dp0DIRECTX_TO_OPENGL\wined3d.dll" if exist "%~dp0DIRECTX_TO_OPENGL\opengl32.dll" set "SRC_DIR=%~dp0DIRECTX_TO_OPENGL"
if not defined SRC_DIR if exist "%~dp0WINED3D_DX\wined3d.dll" if exist "%~dp0WINED3D_DX\opengl32.dll" set "SRC_DIR=%~dp0WINED3D_DX"
if not defined SRC_DIR if exist "C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL\wined3d.dll" if exist "C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL\opengl32.dll" set "SRC_DIR=C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL"
if not defined SRC_DIR goto :err_no_src

echo [*] Source wrappers : "%SRC_DIR%"
echo [*] Target game dir : "%TARGET_DIR%"

if not exist "%TARGET_DIR%\ddraw.ini" goto :copy_3d_files
echo [*] Removing previous cnc-ddraw config (ddraw.ini) from "%TARGET_DIR%"...
attrib -R "%TARGET_DIR%\ddraw.ini" >nul 2>&1
del /f /q "%TARGET_DIR%\ddraw.ini" >nul 2>&1
attrib -R "%TARGET_DIR%\ddraw_opengl.ini" >nul 2>&1
del /f /q "%TARGET_DIR%\ddraw_opengl.ini" >nul 2>&1
attrib -R "%TARGET_DIR%\ddraw_gdi.ini" >nul 2>&1
del /f /q "%TARGET_DIR%\ddraw_gdi.ini" >nul 2>&1

:copy_3d_files
for %%F in (opengl32.dll wined3d.dll ddraw.dll d3d8.dll d3d9.dll) do call :copy_one "%%~F"
if errorlevel 1 goto :end_fail
if exist "%SRC_DIR%\libwine.dll" call :copy_one "libwine.dll"
if errorlevel 1 goto :end_fail

echo.
echo [OK] Hardware 3D wrappers (WineD3D + qemu-3dfx OpenGL) installed in:
echo      "%TARGET_DIR%"
goto :end_ok

:copy_one
if exist "%TARGET_DIR%\%~1" attrib -R "%TARGET_DIR%\%~1" >nul 2>&1
copy /Y "%SRC_DIR%\%~1" "%TARGET_DIR%\%~1" >nul
if errorlevel 1 goto :copy_failed
attrib -R "%TARGET_DIR%\%~1" >nul 2>&1
echo   [+] Installed %~1
exit /b 0

:copy_failed
echo [ERROR] Failed to copy "%~1" to "%TARGET_DIR%".
exit /b 5

:err_no_src
echo [ERROR] Could not locate DIRECTX_TO_OPENGL wrapper files!
echo         Run INSTALL_3D_DRIVERS.BAT from the XP3D_DRIVERS CD-ROM first.
goto :end_fail

:fail_input
echo [ERROR] No path entered.
goto :end_fail

:parse_flags
set "NO_PAUSE=0"
set "FORCE_WINED3D=0"
set "USE_GDI=0"
if /I "%~2"=="/Y" set "NO_PAUSE=1"
if /I "%~2"=="--nopause" set "NO_PAUSE=1"
if /I "%~2"=="--gdi" set "USE_GDI=1"
if /I "%~2"=="/gdi" set "USE_GDI=1"
if /I "%~2"=="--force-wined3d" set "FORCE_WINED3D=1"
if /I "%~3"=="/Y" set "NO_PAUSE=1"
if /I "%~3"=="--nopause" set "NO_PAUSE=1"
if /I "%~3"=="--gdi" set "USE_GDI=1"
if /I "%~3"=="/gdi" set "USE_GDI=1"
if /I "%~3"=="--force-wined3d" set "FORCE_WINED3D=1"
exit /b 0

:resolve_target
set "TARGET_DIR="
set "TARGET_EXE="
set "WAS_LNK=0"
if not defined RAW_ARG goto :err_empty_input
set "RAW_ARG=%RAW_ARG:"=%"
if not defined RAW_ARG goto :err_empty_input

for %%I in ("%RAW_ARG%") do set "ARG_EXT=%%~xI"
if /I not "%ARG_EXT%"==".lnk" goto :after_lnk

if not exist "%RAW_ARG%" goto :err_not_found
set "WAS_LNK=1"
echo [*] Resolving shortcut (.lnk): "%RAW_ARG%"
set "VBS_TMP=%TEMP%\xp3d_lnk_%RANDOM%_%RANDOM%.vbs"
set "VBS_OUT=%TEMP%\xp3d_out_%RANDOM%_%RANDOM%.txt"
> "%VBS_TMP%" echo On Error Resume Next
>>"%VBS_TMP%" echo Set sh = CreateObject("WScript.Shell")
>>"%VBS_TMP%" echo Set sc = sh.CreateShortcut(WScript.Arguments(0))
>>"%VBS_TMP%" echo If Len(sc.TargetPath) ^> 0 Then
>>"%VBS_TMP%" echo   WScript.Echo sc.TargetPath
>>"%VBS_TMP%" echo Else
>>"%VBS_TMP%" echo   WScript.Echo sc.WorkingDirectory
>>"%VBS_TMP%" echo End If

"%SystemRoot%\system32\cscript.exe" //nologo "%VBS_TMP%" "%RAW_ARG%" > "%VBS_OUT%" 2>nul
set "LNK_TARGET="
if exist "%VBS_OUT%" set /p LNK_TARGET=<"%VBS_OUT%"
del /f /q "%VBS_TMP%" "%VBS_OUT%" >nul 2>&1

if not defined LNK_TARGET goto :err_bad_lnk
set "RAW_ARG=%LNK_TARGET:"=%"
echo [*] Shortcut target: "%RAW_ARG%"

:after_lnk
if not exist "%RAW_ARG%" goto :err_not_found
if exist "%RAW_ARG%\*" goto :target_is_dir

for %%F in ("%RAW_ARG%") do set "RAW_DIR=%%~dpF" & set "TARGET_EXE=%%~nxF"
for %%D in ("%RAW_DIR%\.") do set "TARGET_DIR=%%~fD"
goto :validate_safe_dir

:target_is_dir
for %%D in ("%RAW_ARG%\.") do set "TARGET_DIR=%%~fD"

:validate_safe_dir
if not defined TARGET_DIR goto :err_not_found
for %%D in ("%TARGET_DIR%") do if /I "%%~fD"=="%%~dD\" goto :err_unsafe_dir
for %%S in ("%~dp0.") do set "SELF_DIR=%%~fS"
if /I "%TARGET_DIR%"=="%SELF_DIR%" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%SystemRoot%" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%SystemRoot%\system32" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%SystemRoot%\SysWOW64" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%USERPROFILE%\Desktop" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%ALLUSERSPROFILE%\Desktop" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS\OPENGL_ONLY" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS\CNC_DDRAW_2D" goto :err_unsafe_dir

set "WRITE_PROBE=%TARGET_DIR%\.xp3d_write_%RANDOM%.tmp"
> "%WRITE_PROBE%" echo test 2>nul
if not exist "%WRITE_PROBE%" goto :err_read_only
del /f /q "%WRITE_PROBE%" >nul 2>&1
exit /b 0

:err_empty_input
echo [ERROR] No game folder, .exe, or .lnk shortcut was provided.
exit /b 2

:err_not_found
echo [ERROR] Target path does not exist: "%RAW_ARG%"
exit /b 2

:err_bad_lnk
echo [ERROR] Could not resolve .lnk shortcut target via WScript.Shell.
echo         Please pass the installed game folder directly (for example C:\Program Files\Starcraft).
exit /b 2

:err_unsafe_dir
echo [ERROR] Refusing to modify protected/system/wrapper folder: "%TARGET_DIR%"
echo         Pass an installed game folder such as C:\Program Files\YourGame.
exit /b 3

:err_read_only
echo [ERROR] Target folder is not writable (read-only media or CD-ROM?): "%TARGET_DIR%"
echo         Pass the installed game folder on C:\ instead of the CD-ROM drive.
exit /b 4

:end_fail
echo.
if not "%NO_PAUSE%"=="1" pause
exit /b 1

:end_ok
echo.
if not "%NO_PAUSE%"=="1" pause
exit /b 0
EOF

write_crlf "$STAGE_DIR/ENABLE_2D_DDRAW_FOR_GAME.BAT" << 'EOF'
@echo off
setlocal EnableExtensions
call :parse_flags %*

echo ============================================================================
echo   XpLinux-3D -- Enable 2D DirectDraw Wrapper (cnc-ddraw v7.1.0.0)
echo   For StarCraft, Diablo, Command ^& Conquer, Age of Empires, Fallout, etc.
echo ============================================================================
echo.

set "RAW_ARG=%~1"
if defined RAW_ARG goto :have_input
echo Drag-and-drop a 2D game folder, game .exe, or Desktop .lnk shortcut onto
echo this script, or enter its path below:
set "USER_IN="
set /p USER_IN="Game folder / .exe / .lnk: "
if not defined USER_IN goto :fail_input
set "RAW_ARG=%USER_IN%"

:have_input
call :resolve_target
if errorlevel 1 goto :end_fail

set "SRC_DIR="
if exist "%~dp0CNC_DDRAW_2D\ddraw.dll" set "SRC_DIR=%~dp0CNC_DDRAW_2D"
if not defined SRC_DIR if exist "C:\3DFX_WRAPPERS\CNC_DDRAW_2D\ddraw.dll" set "SRC_DIR=C:\3DFX_WRAPPERS\CNC_DDRAW_2D"
if not defined SRC_DIR if exist "%~dp0ddraw.dll" if exist "%~dp0ddraw_opengl.ini" set "SRC_DIR=%~dp0."
if not defined SRC_DIR goto :err_no_src

for %%S in ("%SRC_DIR%\.") do set "SRC_DIR=%%~fS"

set "GL_DLL="
if exist "%SRC_DIR%\opengl32.dll" set "GL_DLL=%SRC_DIR%\opengl32.dll"
if not defined GL_DLL if exist "%~dp0OPENGL_ONLY\opengl32.dll" set "GL_DLL=%~dp0OPENGL_ONLY\opengl32.dll"
if not defined GL_DLL if exist "%~dp0OPENGL\opengl32.dll" set "GL_DLL=%~dp0OPENGL\opengl32.dll"
if not defined GL_DLL if exist "C:\3DFX_WRAPPERS\OPENGL_ONLY\opengl32.dll" set "GL_DLL=C:\3DFX_WRAPPERS\OPENGL_ONLY\opengl32.dll"

echo [*] Source cnc-ddraw : "%SRC_DIR%"
echo [*] Target game dir  : "%TARGET_DIR%"

rem Remove conflicting WineD3D DLLs if ENABLE_3D_FOR_GAME.BAT was previously used here
for %%W in (wined3d.dll libwine.dll d3d8.dll d3d9.dll) do call :remove_stale "%%~W"

call :copy_from "%SRC_DIR%\ddraw.dll" "ddraw.dll"
if errorlevel 1 goto :end_fail

call :copy_from "%SRC_DIR%\ddraw_opengl.ini" "ddraw_opengl.ini"
if errorlevel 1 goto :end_fail

call :copy_from "%SRC_DIR%\ddraw_gdi.ini" "ddraw_gdi.ini"
if errorlevel 1 goto :end_fail

if /I "%TARGET_EXE%"=="StarCraft.exe" set "USE_GDI=1"
if exist "%TARGET_DIR%\StarCraft.exe" set "USE_GDI=1"
if "%USE_GDI%"=="1" goto :install_gdi_mode

if not defined GL_DLL goto :fallback_no_gl
call :copy_from "%GL_DLL%" "opengl32.dll"
if errorlevel 1 goto :end_fail
call :copy_from "%SRC_DIR%\ddraw_opengl.ini" "ddraw.ini"
if errorlevel 1 goto :end_fail
set "ACTIVE_MODE=OpenGL hardware upscaling (renderer=opengl + qemu-3dfx opengl32.dll)"
goto :copy_shaders

:fallback_no_gl
echo [!] Notice: qemu-3dfx opengl32.dll not found alongside CNC_DDRAW_2D;
echo     selecting pure GDI fallback config (ddraw_gdi.ini) automatically.
goto :install_gdi_mode

:install_gdi_mode
if exist "%TARGET_DIR%\opengl32.dll" attrib -R "%TARGET_DIR%\opengl32.dll" >nul 2>&1
if exist "%TARGET_DIR%\opengl32.dll" del /f /q "%TARGET_DIR%\opengl32.dll" >nul 2>&1
call :copy_from "%SRC_DIR%\ddraw_gdi.ini" "ddraw.ini"
if errorlevel 1 goto :end_fail
set "ACTIVE_MODE=Pure Win32 GDI fallback (renderer=gdi, no opengl32.dll)"

:copy_shaders
if not exist "%SRC_DIR%\Shaders\*" goto :finish_2d
xcopy /E /I /Y /Q "%SRC_DIR%\Shaders" "%TARGET_DIR%\Shaders" >nul
if errorlevel 1 goto :err_shaders
attrib -R "%TARGET_DIR%\Shaders\*.*" /S >nul 2>&1
echo   [+] Installed Shaders\

:finish_2d
echo.
echo [OK] cnc-ddraw v7.1.0.0 installed in: "%TARGET_DIR%"
echo      Active mode : %ACTIVE_MODE%
echo      Switch to GDI fallback anytime: copy /Y ddraw_gdi.ini ddraw.ini
goto :end_ok

:remove_stale
if not exist "%TARGET_DIR%\%~1" exit /b 0
attrib -R "%TARGET_DIR%\%~1" >nul 2>&1
del /f /q "%TARGET_DIR%\%~1" >nul 2>&1
echo   [-] Removed conflicting WineD3D file: %~1
exit /b 0

:copy_from
if exist "%TARGET_DIR%\%~2" attrib -R "%TARGET_DIR%\%~2" >nul 2>&1
copy /Y "%~1" "%TARGET_DIR%\%~2" >nul
if errorlevel 1 goto :copy_failed
attrib -R "%TARGET_DIR%\%~2" >nul 2>&1
echo   [+] Installed %~2
exit /b 0

:copy_failed
echo [ERROR] Failed to copy "%~2" into "%TARGET_DIR%".
exit /b 5

:err_shaders
echo [ERROR] Failed to copy Shaders directory into "%TARGET_DIR%\Shaders".
goto :end_fail

:err_no_src
echo [ERROR] Could not locate CNC_DDRAW_2D wrapper files!
echo         Run INSTALL_3D_DRIVERS.BAT from the XP3D_DRIVERS CD-ROM first.
goto :end_fail

:fail_input
echo [ERROR] No path entered.
goto :end_fail

:parse_flags
set "NO_PAUSE=0"
set "FORCE_WINED3D=0"
set "USE_GDI=0"
if /I "%~2"=="/Y" set "NO_PAUSE=1"
if /I "%~2"=="--nopause" set "NO_PAUSE=1"
if /I "%~2"=="--gdi" set "USE_GDI=1"
if /I "%~2"=="/gdi" set "USE_GDI=1"
if /I "%~2"=="--force-wined3d" set "FORCE_WINED3D=1"
if /I "%~3"=="/Y" set "NO_PAUSE=1"
if /I "%~3"=="--nopause" set "NO_PAUSE=1"
if /I "%~3"=="--gdi" set "USE_GDI=1"
if /I "%~3"=="/gdi" set "USE_GDI=1"
if /I "%~3"=="--force-wined3d" set "FORCE_WINED3D=1"
exit /b 0

:resolve_target
set "TARGET_DIR="
set "TARGET_EXE="
set "WAS_LNK=0"
if not defined RAW_ARG goto :err_empty_input
set "RAW_ARG=%RAW_ARG:"=%"
if not defined RAW_ARG goto :err_empty_input

for %%I in ("%RAW_ARG%") do set "ARG_EXT=%%~xI"
if /I not "%ARG_EXT%"==".lnk" goto :after_lnk

if not exist "%RAW_ARG%" goto :err_not_found
set "WAS_LNK=1"
echo [*] Resolving shortcut (.lnk): "%RAW_ARG%"
set "VBS_TMP=%TEMP%\xp3d_lnk_%RANDOM%_%RANDOM%.vbs"
set "VBS_OUT=%TEMP%\xp3d_out_%RANDOM%_%RANDOM%.txt"
> "%VBS_TMP%" echo On Error Resume Next
>>"%VBS_TMP%" echo Set sh = CreateObject("WScript.Shell")
>>"%VBS_TMP%" echo Set sc = sh.CreateShortcut(WScript.Arguments(0))
>>"%VBS_TMP%" echo If Len(sc.TargetPath) ^> 0 Then
>>"%VBS_TMP%" echo   WScript.Echo sc.TargetPath
>>"%VBS_TMP%" echo Else
>>"%VBS_TMP%" echo   WScript.Echo sc.WorkingDirectory
>>"%VBS_TMP%" echo End If

"%SystemRoot%\system32\cscript.exe" //nologo "%VBS_TMP%" "%RAW_ARG%" > "%VBS_OUT%" 2>nul
set "LNK_TARGET="
if exist "%VBS_OUT%" set /p LNK_TARGET=<"%VBS_OUT%"
del /f /q "%VBS_TMP%" "%VBS_OUT%" >nul 2>&1

if not defined LNK_TARGET goto :err_bad_lnk
set "RAW_ARG=%LNK_TARGET:"=%"
echo [*] Shortcut target: "%RAW_ARG%"

:after_lnk
if not exist "%RAW_ARG%" goto :err_not_found
if exist "%RAW_ARG%\*" goto :target_is_dir

for %%F in ("%RAW_ARG%") do set "RAW_DIR=%%~dpF" & set "TARGET_EXE=%%~nxF"
for %%D in ("%RAW_DIR%\.") do set "TARGET_DIR=%%~fD"
goto :validate_safe_dir

:target_is_dir
for %%D in ("%RAW_ARG%\.") do set "TARGET_DIR=%%~fD"

:validate_safe_dir
if not defined TARGET_DIR goto :err_not_found
for %%D in ("%TARGET_DIR%") do if /I "%%~fD"=="%%~dD\" goto :err_unsafe_dir
for %%S in ("%~dp0.") do set "SELF_DIR=%%~fS"
if /I "%TARGET_DIR%"=="%SELF_DIR%" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%SystemRoot%" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%SystemRoot%\system32" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%SystemRoot%\SysWOW64" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%USERPROFILE%\Desktop" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%ALLUSERSPROFILE%\Desktop" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS\OPENGL_ONLY" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS\CNC_DDRAW_2D" goto :err_unsafe_dir

set "WRITE_PROBE=%TARGET_DIR%\.xp3d_write_%RANDOM%.tmp"
> "%WRITE_PROBE%" echo test 2>nul
if not exist "%WRITE_PROBE%" goto :err_read_only
del /f /q "%WRITE_PROBE%" >nul 2>&1
exit /b 0

:err_empty_input
echo [ERROR] No game folder, .exe, or .lnk shortcut was provided.
exit /b 2

:err_not_found
echo [ERROR] Target path does not exist: "%RAW_ARG%"
exit /b 2

:err_bad_lnk
echo [ERROR] Could not resolve .lnk shortcut target via WScript.Shell.
echo         Please pass the installed game folder directly (for example C:\Program Files\Starcraft).
exit /b 2

:err_unsafe_dir
echo [ERROR] Refusing to modify protected/system/wrapper folder: "%TARGET_DIR%"
echo         Pass an installed game folder such as C:\Program Files\YourGame.
exit /b 3

:err_read_only
echo [ERROR] Target folder is not writable (read-only media or CD-ROM?): "%TARGET_DIR%"
echo         Pass the installed game folder on C:\ instead of the CD-ROM drive.
exit /b 4

:end_fail
echo.
if not "%NO_PAUSE%"=="1" pause
exit /b 1

:end_ok
echo.
if not "%NO_PAUSE%"=="1" pause
exit /b 0
EOF

write_crlf "$STAGE_DIR/DISABLE_3D_FOR_GAME.BAT" << 'EOF'
@echo off
setlocal EnableExtensions
call :parse_flags %*

echo ============================================================================
echo   XpLinux-3D -- Remove 2D/3D Wrapper DLLs from a Game Folder
echo ============================================================================
echo.

set "RAW_ARG=%~1"
if defined RAW_ARG goto :have_input
echo Drag-and-drop a game folder, game .exe, or Desktop .lnk shortcut onto this
echo script to remove XpLinux-3D wrapper files, or enter its path below:
set "USER_IN="
set /p USER_IN="Game folder / .exe / .lnk: "
if not defined USER_IN goto :fail_input
set "RAW_ARG=%USER_IN%"

:have_input
call :resolve_target
if errorlevel 1 goto :end_fail

echo [*] Cleaning wrapper DLLs from: "%TARGET_DIR%"
set "REMOVED_ANY=0"

for %%F in (
    opengl32.dll
    wined3d.dll
    libwine.dll
    ddraw.dll
    ddraw.ini
    ddraw_opengl.ini
    ddraw_gdi.ini
    d3d8.dll
    d3d9.dll
    glide.dll
    glide2x.dll
    glide3x.dll
) do call :del_one "%%~F"

if not exist "%TARGET_DIR%\Shaders\interpolation\catmull-rom-bilinear.glsl" goto :done_clean
attrib -R "%TARGET_DIR%\Shaders\*.*" /S >nul 2>&1
rmdir /S /Q "%TARGET_DIR%\Shaders" >nul 2>&1
echo   [-] Removed Shaders\
set "REMOVED_ANY=1"

:done_clean
echo.
if "%REMOVED_ANY%"=="1" echo [OK] Wrapper files removed from "%TARGET_DIR%".
if "%REMOVED_ANY%"=="0" echo [*] No XpLinux-3D wrapper files were present in "%TARGET_DIR%".
goto :end_ok

:del_one
if not exist "%TARGET_DIR%\%~1" exit /b 0
attrib -R "%TARGET_DIR%\%~1" >nul 2>&1
del /f /q "%TARGET_DIR%\%~1" >nul 2>&1
if exist "%TARGET_DIR%\%~1" goto :del_warn
echo   [-] Removed %~1
set "REMOVED_ANY=1"
exit /b 0

:del_warn
echo   [!] Could not delete "%TARGET_DIR%\%~1" (is the game still running?)
exit /b 0

:fail_input
echo [ERROR] No path entered.
goto :end_fail

:parse_flags
set "NO_PAUSE=0"
set "FORCE_WINED3D=0"
set "USE_GDI=0"
if /I "%~2"=="/Y" set "NO_PAUSE=1"
if /I "%~2"=="--nopause" set "NO_PAUSE=1"
if /I "%~2"=="--gdi" set "USE_GDI=1"
if /I "%~2"=="/gdi" set "USE_GDI=1"
if /I "%~2"=="--force-wined3d" set "FORCE_WINED3D=1"
if /I "%~3"=="/Y" set "NO_PAUSE=1"
if /I "%~3"=="--nopause" set "NO_PAUSE=1"
if /I "%~3"=="--gdi" set "USE_GDI=1"
if /I "%~3"=="/gdi" set "USE_GDI=1"
if /I "%~3"=="--force-wined3d" set "FORCE_WINED3D=1"
exit /b 0

:resolve_target
set "TARGET_DIR="
set "TARGET_EXE="
set "WAS_LNK=0"
if not defined RAW_ARG goto :err_empty_input
set "RAW_ARG=%RAW_ARG:"=%"
if not defined RAW_ARG goto :err_empty_input

for %%I in ("%RAW_ARG%") do set "ARG_EXT=%%~xI"
if /I not "%ARG_EXT%"==".lnk" goto :after_lnk

if not exist "%RAW_ARG%" goto :err_not_found
set "WAS_LNK=1"
echo [*] Resolving shortcut (.lnk): "%RAW_ARG%"
set "VBS_TMP=%TEMP%\xp3d_lnk_%RANDOM%_%RANDOM%.vbs"
set "VBS_OUT=%TEMP%\xp3d_out_%RANDOM%_%RANDOM%.txt"
> "%VBS_TMP%" echo On Error Resume Next
>>"%VBS_TMP%" echo Set sh = CreateObject("WScript.Shell")
>>"%VBS_TMP%" echo Set sc = sh.CreateShortcut(WScript.Arguments(0))
>>"%VBS_TMP%" echo If Len(sc.TargetPath) ^> 0 Then
>>"%VBS_TMP%" echo   WScript.Echo sc.TargetPath
>>"%VBS_TMP%" echo Else
>>"%VBS_TMP%" echo   WScript.Echo sc.WorkingDirectory
>>"%VBS_TMP%" echo End If

"%SystemRoot%\system32\cscript.exe" //nologo "%VBS_TMP%" "%RAW_ARG%" > "%VBS_OUT%" 2>nul
set "LNK_TARGET="
if exist "%VBS_OUT%" set /p LNK_TARGET=<"%VBS_OUT%"
del /f /q "%VBS_TMP%" "%VBS_OUT%" >nul 2>&1

if not defined LNK_TARGET goto :err_bad_lnk
set "RAW_ARG=%LNK_TARGET:"=%"
echo [*] Shortcut target: "%RAW_ARG%"

:after_lnk
if not exist "%RAW_ARG%" goto :err_not_found
if exist "%RAW_ARG%\*" goto :target_is_dir

for %%F in ("%RAW_ARG%") do set "RAW_DIR=%%~dpF" & set "TARGET_EXE=%%~nxF"
for %%D in ("%RAW_DIR%\.") do set "TARGET_DIR=%%~fD"
goto :validate_safe_dir

:target_is_dir
for %%D in ("%RAW_ARG%\.") do set "TARGET_DIR=%%~fD"

:validate_safe_dir
if not defined TARGET_DIR goto :err_not_found
for %%D in ("%TARGET_DIR%") do if /I "%%~fD"=="%%~dD\" goto :err_unsafe_dir
for %%S in ("%~dp0.") do set "SELF_DIR=%%~fS"
if /I "%TARGET_DIR%"=="%SELF_DIR%" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%SystemRoot%" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%SystemRoot%\system32" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%SystemRoot%\SysWOW64" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%USERPROFILE%\Desktop" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="%ALLUSERSPROFILE%\Desktop" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS\OPENGL_ONLY" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS\DIRECTX_TO_OPENGL" goto :err_unsafe_dir
if /I "%TARGET_DIR%"=="C:\3DFX_WRAPPERS\CNC_DDRAW_2D" goto :err_unsafe_dir

set "WRITE_PROBE=%TARGET_DIR%\.xp3d_write_%RANDOM%.tmp"
> "%WRITE_PROBE%" echo test 2>nul
if not exist "%WRITE_PROBE%" goto :err_read_only
del /f /q "%WRITE_PROBE%" >nul 2>&1
exit /b 0

:err_empty_input
echo [ERROR] No game folder, .exe, or .lnk shortcut was provided.
exit /b 2

:err_not_found
echo [ERROR] Target path does not exist: "%RAW_ARG%"
exit /b 2

:err_bad_lnk
echo [ERROR] Could not resolve .lnk shortcut target via WScript.Shell.
echo         Please pass the installed game folder directly (for example C:\Program Files\Starcraft).
exit /b 2

:err_unsafe_dir
echo [ERROR] Refusing to modify protected/system/wrapper folder: "%TARGET_DIR%"
echo         Pass an installed game folder such as C:\Program Files\YourGame.
exit /b 3

:err_read_only
echo [ERROR] Target folder is not writable (read-only media or CD-ROM?): "%TARGET_DIR%"
echo         Pass the installed game folder on C:\ instead of the CD-ROM drive.
exit /b 4

:end_fail
echo.
if not "%NO_PAUSE%"=="1" pause
exit /b 1

:end_ok
echo.
if not "%NO_PAUSE%"=="1" pause
exit /b 0
EOF

write_crlf "$STAGE_DIR/README_3D.TXT" << 'EOF'
============================================================================
 XpLinux-3D — Hardware 3D & 2D Acceleration Disc
   * OpenGL (kjliew/qemu-3dfx mesapt)
   * 3Dfx Glide 1/2/3 (glidept + OpenGLide)
   * 3D DirectX 7/8/9 (WineD3D 1.8.7 -> OpenGL)
   * 2D DirectDraw 8-bit/16-bit Classics (cnc-ddraw v7.1.0.0 -> OpenGL/GDI)
============================================================================

This virtual CD-ROM is automatically attached inside Windows XP SP3:

1. INSTANT 3D TEST (no install needed):
   Double-click TEST_3D_GEARS.BAT on this CD drive to print the host Intel
   HD Graphics OpenGL renderer string and run spinning 3D OpenGL gears!

2. ONE-CLICK SYSTEM SETUP:
   Double-click INSTALL_3D_DRIVERS.BAT to install 3Dfx Glide (FXPTL.SYS +
   GLIDE/GLIDE2X/GLIDE3X.DLL) system-wide and copy OpenGL, DirectX 7/8/9,
   and 2D DirectDraw (cnc-ddraw) wrapper kits to C:\3DFX_WRAPPERS\.

3. PER-GAME OPENGL, DIRECTX 7/8/9 & 2D DIRECTDRAW SETUP:
   IMPORTANT: Never replace C:\WINDOWS\system32\opengl32.dll or ddraw.dll!
   * 3D DirectX 7/8/9 games: Drag the game folder, .exe, or Desktop .lnk
     shortcut onto ENABLE_3D_FOR_GAME.BAT.
   * 2D DirectDraw classics (StarCraft, Diablo, C&C, Age of Empires,
     Fallout): Drag the game folder, .exe, or .lnk shortcut onto
     ENABLE_2D_DDRAW_FOR_GAME.BAT (ENABLE_3D_FOR_GAME.BAT also auto-detects
     classic 2D titles and delegates automatically).
   * Remove per-game wrappers anytime via DISABLE_3D_FOR_GAME.BAT.

4. 3D FPS MOUSELOOK TIP:
   Press Ctrl+Alt+M at any time to toggle live between the 1:1 Desktop USB
   Tablet and Relative PS/2 Mouse (ideal for 360-degree FPS mouselook)!
============================================================================
EOF

# Normalize permissions cleanly across all staged files
python3 - "$STAGE_DIR" << 'PY_CHMOD'
import os, sys
for root, dirs, files in os.walk(sys.argv[1]):
    os.chmod(root, 0o755)
    for fn in files:
        fp = os.path.join(root, fn)
        ext = os.path.splitext(fn)[1].lower()
        os.chmod(fp, 0o755 if ext in (".exe", ".dll", ".bat") else 0o644)
PY_CHMOD

# Audit every XP SP3 target PE32 binary against tools/xp_sp3_core_exports.json
# (Note: WINED3D_DX also ships upstream Vista+ d3d10/d3d11 DLLs from Dossena's
#  archive; XP SP3 uses opengl32, wined3d, libwine, ddraw, d3d8, and d3d9.)
if [ -f "$PROJ_DIR/tools/xp_sp3_core_exports.json" ]; then
    python3 "$PROJ_DIR/tools/xp_pe_check.py" check \
        "$PROJ_DIR/tools/xp_sp3_core_exports.json" \
        "$STAGE_DIR/OPENGL/opengl32.dll" \
        "$STAGE_DIR/OPENGL/wglinfo.exe" \
        "$STAGE_DIR/OPENGL/xp3d_unfreeze.exe" \
        "$STAGE_DIR/GLIDE/glide.dll" \
        "$STAGE_DIR/GLIDE/glide2x.dll" \
        "$STAGE_DIR/GLIDE/glide3x.dll" \
        "$STAGE_DIR/GLIDE/instdrv.exe" \
        "$STAGE_DIR/CNC_DDRAW_2D/ddraw.dll" \
        "$STAGE_DIR/WINED3D_DX/opengl32.dll" \
        "$STAGE_DIR/WINED3D_DX/wined3d.dll" \
        "$STAGE_DIR/WINED3D_DX/libwine.dll" \
        "$STAGE_DIR/WINED3D_DX/ddraw.dll" \
        "$STAGE_DIR/WINED3D_DX/d3d8.dll" \
        "$STAGE_DIR/WINED3D_DX/d3d9.dll" \
        "$STAGE_DIR/DEMO/wglgears.exe" \
        "$STAGE_DIR/DEMO/OPENGL_WINDOWED/wgl_window_test.exe" \
        "$STAGE_DIR/DEMO/DIRECTX_WINDOWED/d3d7_window_test.exe" \
        "$STAGE_DIR/DEMO/DIRECTX_WINDOWED/d3d9_window_test.exe"
fi

rm -rf "$OUT_DIR"
mkdir -p "$(dirname "$OUT_DIR")"
mv "$STAGE_DIR" "$OUT_DIR"
echo "[OK] Built complete Windows XP SP3 guest driver tree -> $OUT_DIR"

# ==============================================================================
# [5/5] Pack build/xp_3dfx_drivers.iso (unless --no-iso)
# ==============================================================================
if [ "$PACK_ISO" = "1" ]; then
    echo "=== [5/5] Packing Guest Driver ISO ($ISO_OUT) ==="
    python3 "$PROJ_DIR/scripts/pack_xp_drivers_iso.py" --src "$OUT_DIR" --out "$ISO_OUT"
else
    echo "=== [5/5] Skipped ISO packing (--no-iso) ==="
fi
