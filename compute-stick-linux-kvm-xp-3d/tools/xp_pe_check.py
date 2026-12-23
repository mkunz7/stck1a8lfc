#!/usr/bin/env python3
"""
xp_pe_check.py - Does this Windows PE file load on Windows XP SP3?

  xp_pe_check.py build-exports /path/to/WINDOWS/system32 exports.json
  xp_pe_check.py check exports.json file.exe [more.dll ...]

Checks the OS/subsystem version stamps, every statically imported DLL and every imported function name
against the real export tables harvested from an XP SP3 system32 folder (delay-load imports are listed
separately because they only matter if the code path is hit).
"""
import json
import os
import struct
import sys


class PE:
    def __init__(self, path):
        self.b = open(path, "rb").read()
        b = self.b
        if b[:2] != b"MZ":
            raise ValueError("not a PE file")
        self.pe = struct.unpack_from("<I", b, 0x3C)[0]
        if b[self.pe:self.pe + 4] != b"PE\0\0":
            raise ValueError("bad PE signature")
        self.machine = struct.unpack_from("<H", b, self.pe + 4)[0]
        nsec = struct.unpack_from("<H", b, self.pe + 6)[0]
        optsz = struct.unpack_from("<H", b, self.pe + 20)[0]
        self.opt = self.pe + 24
        self.magic = struct.unpack_from("<H", b, self.opt)[0]
        self.is64 = self.magic == 0x20B
        self.os_ver = struct.unpack_from("<HH", b, self.opt + 40)
        self.sub_ver = struct.unpack_from("<HH", b, self.opt + 48)
        sec = self.opt + optsz
        self.secs = [struct.unpack_from("<IIII", b, sec + i * 40 + 8) for i in range(nsec)]
        self.dd = self.opt + (112 if self.is64 else 96)

    def off(self, rva):
        for vsz, srva, rsz, ptr in self.secs:
            if srva <= rva < srva + max(vsz, rsz):
                return ptr + rva - srva
        return None

    def cstr(self, rva):
        o = self.off(rva)
        return self.b[o:self.b.index(b"\0", o)].decode("ascii", "replace")

    def data_dir(self, idx):
        return struct.unpack_from("<II", self.b, self.dd + idx * 8)

    def _thunks(self, rva):
        o = self.off(rva)
        step = 8 if self.is64 else 4
        fmt = "<Q" if self.is64 else "<I"
        flag = 1 << (63 if self.is64 else 31)
        while o is not None:
            v = struct.unpack_from(fmt, self.b, o)[0]
            if v == 0:
                return
            if v & flag:
                yield "#%d" % (v & 0xFFFF)
            else:
                yield self.cstr((v & 0x7FFFFFFF) + 2)
            o += step

    def imports(self):
        rva, _ = self.data_dir(1)
        out = []
        o = self.off(rva) if rva else None
        while o is not None:
            ilt, _, _, name, iat = struct.unpack_from("<IIIII", self.b, o)
            if not (ilt or name or iat):
                break
            out.append((self.cstr(name), list(self._thunks(ilt or iat))))
            o += 20
        return out

    def delay_imports(self):
        rva, _ = self.data_dir(13)
        out = []
        o = self.off(rva) if rva else None
        while o is not None:
            attrs, name, mod, iat, int_, _, _, _ = struct.unpack_from("<8I", self.b, o)
            if not name:
                break
            if not (attrs & 1):  # pre-VS2002 absolute addresses; skip
                break
            out.append((self.cstr(name), list(self._thunks(int_))))
            o += 32
        return out

    def exports(self):
        rva, _ = self.data_dir(0)
        if not rva:
            return set()
        o = self.off(rva)
        _, nnames, _, names_rva, _ = struct.unpack_from("<IIIII", self.b, o + 20)
        no = self.off(names_rva)
        return {self.cstr(struct.unpack_from("<I", self.b, no + i * 4)[0]) for i in range(nnames)}


def build(sys32, out):
    exp = {}
    for fn in sorted(os.listdir(sys32)):
        if not fn.lower().endswith((".dll", ".exe", ".sys", ".drv", ".ocx", ".cpl")):
            continue
        try:
            exp[fn.lower()] = sorted(PE(os.path.join(sys32, fn)).exports())
        except Exception:
            pass
    json.dump(exp, open(out, "w"))
    print(f"[OK] {len(exp)} XP SP3 system DLLs / {sum(len(v) for v in exp.values())} exported names -> {out}")


def check(exports_json, paths):
    exp = {k: set(v) for k, v in json.load(open(exports_json)).items()}
    worst = 0
    for path in paths:
        try:
            pe = PE(path)
        except Exception as e:
            print(f"SKIP  {path}: {e}")
            continue
        problems, notes = [], []
        if pe.machine == 0x8664:
            problems.append("64-bit (x64) binary - XP 32-bit cannot run it")
        if pe.sub_ver > (5, 1):  # the loader only enforces the subsystem version, not the OS version stamp
            problems.append(f"requires Windows {pe.sub_ver[0]}.{pe.sub_ver[1]}+ (subsystem version)")
        local = {os.path.basename(path).lower()}
        folder = os.path.dirname(path)
        for dll, funcs in pe.imports():
            d = dll.lower()
            if d in exp:
                missing = [f for f in funcs if not f.startswith("#") and f not in exp[d]]
                if missing:
                    problems.append(f"{dll}: {len(missing)} missing on XP: {', '.join(missing[:6])}{'...' if len(missing) > 6 else ''}")
            elif os.path.exists(os.path.join(folder, dll)) or any(os.path.exists(os.path.join(r, dll)) for r in (folder, os.path.dirname(folder))):
                notes.append(f"{dll} (bundled)")
            elif d.startswith("api-ms-win-") or d.startswith("ucrtbase"):
                problems.append(f"{dll}: Universal CRT / API set - not on XP")
            else:
                problems.append(f"{dll}: not found on XP and not bundled")
        for dll, funcs in pe.delay_imports():
            d = dll.lower()
            if d in exp:
                missing = [f for f in funcs if not f.startswith("#") and f not in exp[d]]
                if missing:
                    notes.append(f"delay-load {dll}: {len(missing)} missing ({', '.join(missing[:3])}...)")
            elif not os.path.exists(os.path.join(folder, dll)):
                notes.append(f"delay-load {dll}: not on XP")
        status = "OK   " if not problems else "FAIL "
        worst = max(worst, 1 if problems else 0)
        print(f"{status} {os.path.basename(path)}  ({'x64' if pe.is64 else 'x86'}, subsystem {pe.sub_ver[0]}.{pe.sub_ver[1]})")
        for p in problems:
            print("      !", p)
        for n in notes[:4]:
            print("      ~", n)
    return worst


if __name__ == "__main__":
    if len(sys.argv) >= 4 and sys.argv[1] == "build-exports":
        build(sys.argv[2], sys.argv[3])
    elif len(sys.argv) >= 4 and sys.argv[1] == "check":
        sys.exit(check(sys.argv[2], sys.argv[3:]))
    else:
        sys.exit(__doc__)
