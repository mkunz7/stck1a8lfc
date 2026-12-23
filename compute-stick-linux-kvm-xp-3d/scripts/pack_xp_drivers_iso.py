#!/usr/bin/env python3
"""
pack_xp_drivers_iso.py — Pack compute-stick-linux-kvm-xp-3d/drivers_xp/ into build/xp_3dfx_drivers.iso

Allows repacking the auto-mounted Windows XP SP3 guest 3D/2D driver CD-ROM image
(XP3D_DRIVERS) directly from the tracked drivers_xp/ tree on macOS or Linux in <1s,
without running a full Linux kernel / QEMU / SquashFS appliance build.

Usage:
  python3 scripts/pack_xp_drivers_iso.py
  python3 scripts/pack_xp_drivers_iso.py --src drivers_xp --out build/xp_3dfx_drivers.iso
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
PROJ_DIR = os.path.dirname(SCRIPT_DIR)

REQUIRED_REL_PATHS = [
    "AUTORUN.INF",
    "INSTALL_3D_DRIVERS.BAT",
    "ENABLE_3D_FOR_GAME.BAT",
    "ENABLE_2D_DDRAW_FOR_GAME.BAT",
    "DISABLE_3D_FOR_GAME.BAT",
    "TEST_3D_GEARS.BAT",
    "README_3D.TXT",
    "OPENGL/opengl32.dll",
    "OPENGL/wglinfo.exe",
    "OPENGL/xp3d_unfreeze.exe",
    "GLIDE/fxptl.sys",
    "GLIDE/fxmemmap.vxd",
    "GLIDE/glide.dll",
    "GLIDE/glide2x.dll",
    "GLIDE/glide3x.dll",
    "GLIDE/instdrv.exe",
    "WINED3D_DX/opengl32.dll",
    "WINED3D_DX/wined3d.dll",
    "WINED3D_DX/libwine.dll",
    "WINED3D_DX/ddraw.dll",
    "WINED3D_DX/d3d8.dll",
    "WINED3D_DX/d3d9.dll",
    "CNC_DDRAW_2D/ddraw.dll",
    "CNC_DDRAW_2D/opengl32.dll",
    "CNC_DDRAW_2D/ddraw.ini",
    "CNC_DDRAW_2D/ddraw_gdi.ini",
    "CNC_DDRAW_2D/ddraw_opengl.ini",
    "DEMO/wglgears.exe",
    "DEMO/wglinfo.exe",
    "DEMO/xp3d_unfreeze.exe",
    "DEMO/OPENGL_WINDOWED/wgl_window_test.exe",
    "DEMO/DIRECTX_WINDOWED/d3d7_window_test.exe",
    "DEMO/DIRECTX_WINDOWED/d3d9_window_test.exe",
]


def find_iso_tool():
    env_path = os.environ.get("PATH", "")
    extra = "/opt/homebrew/bin:/usr/local/bin"
    search_path = f"{extra}:{env_path}" if env_path else extra
    for tool in ("mkisofs", "genisoimage", "xorrisofs"):
        found = shutil.which(tool, path=search_path)
        if found:
            return found
    return None


def pack_iso(src_dir, out_iso):
    if not os.path.isdir(src_dir):
        sys.exit(f"ERROR: Source directory not found: {src_dir}")

    missing = [rel for rel in REQUIRED_REL_PATHS if not os.path.isfile(os.path.join(src_dir, rel))]
    if missing:
        sys.exit("ERROR: Missing required files in drivers_xp/:\n  - " + "\n  - ".join(missing))

    iso_tool = find_iso_tool()
    if not iso_tool:
        sys.exit(
            "ERROR: Neither mkisofs, genisoimage, nor xorrisofs was found.\n"
            "  macOS : brew install cdrtools\n"
            "  Linux : apt install genisoimage  (or apk add cdrkit)"
        )

    os.makedirs(os.path.dirname(os.path.abspath(out_iso)), exist_ok=True)
    tmp_iso = out_iso + ".part"
    if os.path.exists(tmp_iso):
        os.remove(tmp_iso)

    cmd = [
        iso_tool,
        "-quiet",
        "-J",
        "-R",
        "-joliet-long",
        "-V",
        "XP3D_DRIVERS",
        "-m",
        ".DS_Store",
        "-m",
        "._*",
        "-o",
        tmp_iso,
        src_dir,
    ]
    subprocess.run(cmd, check=True)
    os.replace(tmp_iso, out_iso)

    sha256 = hashlib.sha256(open(out_iso, "rb").read()).hexdigest()
    size_mb = os.path.getsize(out_iso) / (1024.0 * 1024.0)
    print(f"[OK] Packed {out_iso} ({size_mb:.2f} MiB, SHA-256: {sha256})")


def main():
    parser = argparse.ArgumentParser(description="Pack drivers_xp/ into build/xp_3dfx_drivers.iso")
    parser.add_argument(
        "--src",
        default=os.path.join(PROJ_DIR, "drivers_xp"),
        help="Input guest driver tree (default: drivers_xp/)",
    )
    parser.add_argument(
        "--out",
        default=os.path.join(PROJ_DIR, "build", "xp_3dfx_drivers.iso"),
        help="Output ISO path (default: build/xp_3dfx_drivers.iso)",
    )
    args = parser.parse_args()
    pack_iso(args.src, args.out)


if __name__ == "__main__":
    main()
