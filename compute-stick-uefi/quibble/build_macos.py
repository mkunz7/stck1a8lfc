#!/usr/bin/env python3
"""
macOS Clang cross-builder for altered Quibble + ntfs-efi:
  1. Standalone 64-bit X64 UEFI PE32+ (build/quibble.efi + build/drivers/ntfs.efi)
  2. Thunk-less 32-bit IA32 -> 64-bit Win10 UEFI PE32 (build_ia32/quibble_ia32.efi + build_ia32/drivers/ntfs.efi)
"""
import concurrent.futures
import glob
import os
import re
import shutil
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.abspath(__file__))

CLANG = shutil.which("clang") or "/usr/bin/clang"
CLANGXX = shutil.which("clang++") or "/usr/bin/clang++"


def find_pe_linker():
    candidates = [
        shutil.which("lld-link"),
        "/opt/homebrew/opt/llvm/bin/lld-link",
        "/usr/local/opt/llvm/bin/lld-link",
        shutil.which("lld"),
    ]
    try:
        sysroot = subprocess.check_output(["rustc", "--print", "sysroot"], text=True, stderr=subprocess.DEVNULL).strip()
        host = next(
            l.split()[1]
            for l in subprocess.check_output(["rustc", "-vV"], text=True, stderr=subprocess.DEVNULL).splitlines()
            if l.startswith("host:")
        )
        candidates.append(os.path.join(sysroot, "lib", "rustlib", host, "bin", "rust-lld"))
    except Exception:
        pass
    candidates.extend(glob.glob(os.path.expanduser("~/.rustup/toolchains/*/lib/rustlib/*/bin/rust-lld")))
    for c in candidates:
        if c and os.path.isfile(c) and os.access(c, os.X_OK):
            if os.path.basename(c).startswith("lld-link"):
                return [c]
            return [c, "-flavor", "link"]
    sys.exit("ERROR: Could not find lld-link or rust-lld (macOS: brew install llvm | Linux: sudo apt install clang lld).")


def find_mingw_inc():
    for p in [
        os.path.join(ROOT, "mingw-sysroot", "include"),
        "/opt/homebrew/opt/mingw-w64/toolchain-x86_64/x86_64-w64-mingw32/include",
        "/usr/local/opt/mingw-w64/toolchain-x86_64/x86_64-w64-mingw32/include",
        "/usr/x86_64-w64-mingw32/include",
    ]:
        if os.path.isdir(p):
            return p
    sys.exit("ERROR: Missing MinGW headers. Run ./bootstrap_deps.sh or 'brew install mingw-w64' / 'sudo apt install mingw-w64-common'.")


def find_cxx_inc():
    candidates = [
        "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk/usr/include/c++/v1",
        "/opt/homebrew/opt/llvm/include/c++/v1",
        "/usr/lib/llvm-18/include/c++/v1",
        "/usr/include/c++/v1",
    ]
    candidates.extend(sorted(glob.glob("/usr/include/c++/*"), reverse=True))
    for p in candidates:
        if os.path.isdir(p):
            return p
    return "/usr/include/c++/v1"


PE_LINK = find_pe_linker()
SDK_CXX = find_cxx_inc()
CLANG_RES_INC = subprocess.check_output([CLANG, "-print-resource-dir"], text=True).strip() + "/include"
MINGW_INC = find_mingw_inc()
EFI_INC = os.path.join(ROOT, "gnu-efi-headers", "inc")

SYS_INCLUDES_C = [
    "-isystem", CLANG_RES_INC,
    "-isystem", MINGW_INC,
]

SYS_INCLUDES_CXX = [
    "-std=c++20",
    "-fno-exceptions",
    "-fno-rtti",
    "-D_LIBCPP_HAS_NO_THREADS",
    "-D_LIBCPP_DISABLE_AVAILABILITY",
    "-Wno-address-of-packed-member",
    "-Wno-nontrivial-memcall",
    "-isystem", SDK_CXX,
    "-isystem", CLANG_RES_INC,
    "-isystem", MINGW_INC,
]

FT_SRCS = [
    "src/autofit/autofit.c", "src/base/ftbase.c", "src/base/ftbbox.c",
    "src/base/ftbdf.c", "src/base/ftbitmap.c", "src/base/ftcid.c",
    "src/base/ftfstype.c", "src/base/ftgasp.c", "src/base/ftglyph.c",
    "src/base/ftgxval.c", "src/base/ftinit.c", "src/base/ftmm.c",
    "src/base/ftotval.c", "src/base/ftpatent.c", "src/base/ftpfr.c",
    "src/base/ftstroke.c", "src/base/ftsynth.c", "src/base/fttype1.c",
    "src/base/ftwinfnt.c", "src/base/ftdebug.c", "src/bdf/bdf.c",
    "src/cache/ftcache.c", "src/cff/cff.c", "src/cid/type1cid.c",
    "src/pcf/pcf.c", "src/pfr/pfr.c", "src/psaux/psaux.c",
    "src/pshinter/pshinter.c", "src/psnames/psnames.c", "src/raster/raster.c",
    "src/sdf/sdf.c", "src/sfnt/sfnt.c", "src/smooth/smooth.c",
    "src/svg/svg.c", "src/truetype/truetype.c", "src/type1/type1.c",
    "src/type42/type42.c", "src/winfonts/winfnt.c",
]

QUIB_CPP = [
    "src/apiset.cpp", "src/boot.cpp", "src/debug.cpp", "src/hw.cpp",
    "src/mem.cpp", "src/menu.cpp", "src/misc.cpp", "src/peload.cpp",
    "src/reg.cpp", "src/tinymt32.cpp", "src/print.cpp",
    "src/thunkless32to64.cpp",
]

NTFS_SRCS = [
    ("ntfs/src/ntfs.cpp", True),
    ("ntfs/src/misc.cpp", True),
    ("ntfs/src/ebiggers/decompress_common.c", False),
    ("ntfs/src/ebiggers/lzx_common.c", False),
    ("ntfs/src/ebiggers/lzx_decompress.c", False),
    ("ntfs/src/ebiggers/xpress_decompress.c", False),
]


def run(cmd, cwd=None):
    r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write(f"\n[ERROR] Command failed ({r.returncode}): {' '.join(cmd)}\n")
        sys.stderr.write(r.stdout)
        sys.stderr.write(r.stderr)
        sys.exit(r.returncode)
    return r


def compile_one(task):
    compiler, flags, src, obj, cwd, hdr_mtime = task
    os.makedirs(os.path.dirname(obj), exist_ok=True)
    need_mtime = max(os.path.getmtime(src), hdr_mtime)
    if os.path.exists(obj) and os.path.getmtime(obj) >= need_mtime:
        return obj
    run([compiler] + flags + ["-c", src, "-o", obj], cwd=cwd)
    return obj


def verify_pe(path, expected_machine, expected_magic, expected_subsystem):
    with open(path, "rb") as f:
        data = f.read()
    assert data[:2] == b"MZ", f"{path}: missing MZ signature"
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    assert data[pe_off:pe_off + 4] == b"PE\x00\x00", f"{path}: missing PE signature"
    machine, _ = struct.unpack_from("<HH", data, pe_off + 4)
    assert machine == expected_machine, f"{path}: expected Machine={hex(expected_machine)}, got {hex(machine)}"
    opt_off = pe_off + 24
    magic = struct.unpack_from("<H", data, opt_off)[0]
    assert magic == expected_magic, f"{path}: expected Magic={hex(expected_magic)}, got {hex(magic)}"
    subsys = struct.unpack_from("<H", data, opt_off + 68)[0]
    assert subsys == expected_subsystem, f"{path}: expected Subsystem={expected_subsystem}, got {subsys}"
    dd_off = opt_off + (112 if expected_magic == 0x20B else 96)
    _, reloc_sz = struct.unpack_from("<II", data, dd_off + 5 * 8)
    assert reloc_sz > 0, f"{path}: missing .reloc base relocations!"
    kind = "PE32+" if expected_magic == 0x20B else "PE32"
    print(f"[OK] Verified {kind} {os.path.relpath(path, ROOT)} "
          f"({len(data):,} bytes, Machine={hex(machine)}, Subsystem={subsys}, .reloc={reloc_sz} B)")


def prepare_shared_headers(shared_dir):
    os.makedirs(shared_dir, exist_ok=True)
    cfg_path = os.path.join(shared_dir, "config.h")
    cfg_content = (
        '#pragma once\n'
        '#define PROJECT_VER "20230328-baytrail-standalone"\n'
        '#define PROJECT_VERW L"20230328-baytrail-standalone"\n'
    )
    if not os.path.exists(cfg_path) or open(cfg_path).read() != cfg_content:
        with open(cfg_path, "w") as f:
            f.write(cfg_content)

    ft_cfg_dir = os.path.join(shared_dir, "ft_inc", "freetype", "config")
    os.makedirs(ft_cfg_dir, exist_ok=True)
    with open(os.path.join(ROOT, "freetype/include/freetype/config/ftoption.h")) as f:
        ftopt = f.read()
    for macro in [
        "FT_CONFIG_OPTION_SYSTEM_ZLIB",
        "FT_CONFIG_OPTION_USE_ZLIB",
        "FT_CONFIG_OPTION_USE_LZW",
        "FT_CONFIG_OPTION_USE_BZIP2",
        "FT_CONFIG_OPTION_USE_PNG",
        "FT_CONFIG_OPTION_USE_HARFBUZZ",
        "FT_CONFIG_OPTION_USE_BROTLI",
    ]:
        ftopt = re.sub(rf"^(\s*)#\s*define\s+{macro}\b", rf"\1/* #undef {macro} */", ftopt, flags=re.M)
    ftopt_out = os.path.join(ft_cfg_dir, "ftoption.h")
    if not os.path.exists(ftopt_out) or open(ftopt_out).read() != ftopt:
        with open(ftopt_out, "w") as f:
            f.write(ftopt)


def make_arch_plan(arch_name, build_dir, target_triple, arch_defs, efi_arch_subdir, is_ia32, out_quib_name):
    obj_dir = os.path.join(build_dir, "obj")
    drv_dir = os.path.join(build_dir, "drivers")
    os.makedirs(obj_dir, exist_ok=True)
    os.makedirs(drv_dir, exist_ok=True)

    shared_dir = os.path.join(ROOT, "build")
    efi_arch_inc = os.path.join(EFI_INC, efi_arch_subdir)

    common_flags = [
        "-target", target_triple,
        "-O2",
        "-ffreestanding",
        "-fno-stack-protector",
        "-fno-stack-check",
        "-mno-stack-arg-probe",
        "-D_CRTIMP=",
        "-D_CRT_SECURE_NO_WARNINGS",
        "-D_CRT_NONSTDC_NO_WARNINGS",
        "-nostdinc",
    ] + arch_defs

    tasks = []

    ft_flags = common_flags + SYS_INCLUDES_C + [
        "-DFT2_BUILD_LIBRARY",
        "-DFT_CONFIG_OPTION_DISABLE_STREAM_SUPPORT",
        "-I", os.path.join(shared_dir, "ft_inc"),
        "-I", os.path.join(ROOT, "freetype/include"),
    ]
    ft_objs = []
    for s in FT_SRCS:
        src_p = os.path.join(ROOT, "freetype", s)
        obj_p = os.path.join(obj_dir, "freetype", s + ".obj")
        ft_objs.append(obj_p)
        tasks.append((CLANG, ft_flags, src_p, obj_p, ROOT, 0.0))

    hb_src = os.path.join(ROOT, "harfbuzz/src/harfbuzz.cc")
    hb_obj = os.path.join(obj_dir, "harfbuzz/harfbuzz.cc.obj")
    hb_flags = common_flags + SYS_INCLUDES_CXX + [
        "-DHB_TINY",
        "-DHB_NO_MT",
        "-Dhb_malloc_impl=hb_malloc_impl2",
        "-Dhb_calloc_impl=hb_calloc_impl2",
        "-Dhb_realloc_impl=hb_realloc_impl2",
        "-Dhb_free_impl=hb_free_impl2",
        "-Wa,-mbig-obj",
        "-I", os.path.join(ROOT, "harfbuzz/src"),
    ]
    tasks.append((CLANGXX, hb_flags, hb_src, hb_obj, ROOT, 0.0))

    quib_hdr_mtime = max(
        os.path.getmtime(os.path.join(ROOT, "src", f))
        for f in os.listdir(os.path.join(ROOT, "src"))
        if f.endswith(".h")
    )

    quib_flags = common_flags + SYS_INCLUDES_CXX + [
        "-I", shared_dir,
        "-I", os.path.join(ROOT, "src"),
        "-I", EFI_INC,
        "-I", efi_arch_inc,
        "-I", os.path.join(shared_dir, "ft_inc"),
        "-I", os.path.join(ROOT, "freetype/include"),
        "-I", os.path.join(ROOT, "harfbuzz/src"),
    ]
    quib_objs = []
    for s in QUIB_CPP:
        src_p = os.path.join(ROOT, s)
        obj_p = os.path.join(obj_dir, "quibble", s + ".obj")
        quib_objs.append(obj_p)
        tasks.append((CLANGXX, quib_flags, src_p, obj_p, ROOT, quib_hdr_mtime))

    font_obj = os.path.join(obj_dir, "quibble/src/font.s.obj")
    quib_objs.append(font_obj)
    tasks.append((CLANG, ["-target", target_triple], os.path.join(ROOT, "src/font.s"),
                  font_obj, os.path.join(ROOT, "src"), 0.0))

    if is_ia32:
        jump_obj = os.path.join(obj_dir, "quibble/src/jump64.S.obj")
        quib_objs.append(jump_obj)
        tasks.append((CLANG, ["-target", target_triple], os.path.join(ROOT, "src/jump64.S"),
                      jump_obj, ROOT, 0.0))

    ntfs_objs = []
    for s, is_cxx in NTFS_SRCS:
        src_p = os.path.join(ROOT, s)
        obj_p = os.path.join(obj_dir, "ntfs", s + ".obj")
        ntfs_objs.append(obj_p)
        fl = common_flags + (SYS_INCLUDES_CXX if is_cxx else SYS_INCLUDES_C) + [
            "-I", os.path.join(ROOT, "ntfs/src"),
            "-I", EFI_INC,
            "-I", efi_arch_inc,
        ]
        tasks.append((CLANGXX if is_cxx else CLANG, fl, src_p, obj_p, ROOT, 0.0))

    return {
        "arch": arch_name,
        "build_dir": build_dir,
        "drv_dir": drv_dir,
        "is_ia32": is_ia32,
        "tasks": tasks,
        "ft_objs": ft_objs,
        "hb_obj": hb_obj,
        "quib_objs": quib_objs,
        "ntfs_objs": ntfs_objs,
        "out_quib": os.path.join(build_dir, out_quib_name),
        "out_ntfs": os.path.join(drv_dir, "ntfs.efi"),
    }


def link_arch(plan):
    bdir = plan["build_dir"]
    ft_lib = os.path.join(bdir, "freetype.lib")
    hb_lib = os.path.join(bdir, "harfbuzz.lib")
    run(PE_LINK + ["/lib", f"/out:{ft_lib}"] + plan["ft_objs"])
    run(PE_LINK + ["/lib", f"/out:{hb_lib}", plan["hb_obj"]])

    arch_link_flags = ["/machine:x86", "/safeseh:no"] if plan["is_ia32"] else ["/machine:x64"]

    run(PE_LINK + [
        *arch_link_flags,
        "/subsystem:efi_application",
        "/entry:efi_main",
        "/nodefaultlib",
        "/dll",
        f"/out:{plan['out_quib']}",
    ] + plan["quib_objs"] + [ft_lib, hb_lib])

    run(PE_LINK + [
        *arch_link_flags,
        "/subsystem:efi_boot_service_driver",
        "/entry:efi_main",
        "/nodefaultlib",
        "/dll",
        f"/out:{plan['out_ntfs']}",
    ] + plan["ntfs_objs"])

    if plan["is_ia32"]:
        verify_pe(plan["out_quib"], 0x014C, 0x010B, 10)
        verify_pe(plan["out_ntfs"], 0x014C, 0x010B, 11)
    else:
        verify_pe(plan["out_quib"], 0x8664, 0x020B, 10)
        verify_pe(plan["out_ntfs"], 0x8664, 0x020B, 11)


def main():
    prepare_shared_headers(os.path.join(ROOT, "build"))

    plan_x64 = make_arch_plan(
        arch_name="x64-standalone",
        build_dir=os.path.join(ROOT, "build"),
        target_triple="x86_64-w64-mingw32",
        arch_defs=["-D__x86_64__"],
        efi_arch_subdir="x86_64",
        is_ia32=False,
        out_quib_name="quibble.efi",
    )
    plan_ia32 = make_arch_plan(
        arch_name="ia32-to-win64-standalone",
        build_dir=os.path.join(ROOT, "build_ia32"),
        target_triple="i686-w64-mingw32",
        arch_defs=["-DQUIBBLE_32_TO_64"],
        efi_arch_subdir="ia32",
        is_ia32=True,
        out_quib_name="quibble_ia32.efi",
    )

    all_tasks = plan_x64["tasks"] + plan_ia32["tasks"]
    print(f"[*] Compiling {len(all_tasks)} translation units across x64 + ia32->win64 in parallel...")
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 8) as ex:
        list(ex.map(compile_one, all_tasks))

    link_arch(plan_x64)
    link_arch(plan_ia32)


if __name__ == "__main__":
    main()
