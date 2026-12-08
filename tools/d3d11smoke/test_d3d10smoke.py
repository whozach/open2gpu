#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""d3d10smoke (the Direct3D 10 variant of d3d11smoke): CPU-only checks, nothing is run.

Source: the device comes from D3D10CreateDevice (never D3D11CreateDevice), shaders are compiled as
vs_4_0 / ps_4_0, and the shader text, the expected-hash function, the ramp function and the result
line formats are the same as d3d11smoke's, so the two programs' hashes compare 1:1.
build.sh: win64 and win32 build d3d10smoke with -ld3d10.
Built exes (bin/d3d10smoke.exe, bin/d3d10smoke32.exe, when present; D3D10SMOKE_REQUIRE_EXE=1 makes them
required): the right PE machine, D3D10CreateDevice imported from d3d10.dll, CreateDXGIFactory1 from
dxgi.dll, and no import of d3d11.dll or d3d10core.dll (the D3D10 path goes d3d10.dll -> d3d10core.dll ->
d3d11.dll inside DXVK, not through the program).

  python3 test_d3d10smoke.py            -> "N checks, F failed"
  python3 test_d3d10smoke.py --mutate   -> every source mutant must fail the checks
"""
import os
import re
import shutil
import struct
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FAIL = 0
CHECKS = 0
QUIET = False


def check(cond, what):
    global FAIL, CHECKS
    CHECKS += 1
    if not cond:
        FAIL += 1
    if not QUIET:
        print(("ok   " if cond else "FAIL ") + what)


def func(src, sig):
    """The text of the function that starts with sig, up to its closing brace at column 0."""
    i = src.find(sig)
    if i < 0:
        return None
    j = src.find("\n}\n", i)
    return src[i:j + 3] if j > 0 else None


def shader(src):
    m = re.search(r'kShaderSrc = R"\((.*?)\)";', src, re.S)
    return m.group(1) if m else None


def rva_to_off(sections, rva):
    for va, vsize, raw, rsize in sections:
        if va <= rva < va + max(vsize, rsize):
            return raw + (rva - va)
    return None


def pe_imports(path):
    """(machine, {dll_lower: set(function names)}) of a PE file."""
    data = open(path, "rb").read()
    if data[:2] != b"MZ":
        return None, {}
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        return None, {}
    machine, nsec = struct.unpack_from("<HH", data, pe + 4)
    optsize = struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    magic = struct.unpack_from("<H", data, opt)[0]
    pe64 = magic == 0x20B
    dd = opt + (112 if pe64 else 96)
    imp_rva = struct.unpack_from("<I", data, dd + 8)[0]
    sec = opt + optsize
    sections = []
    for k in range(nsec):
        vsize, va, rsize, raw = struct.unpack_from("<IIII", data, sec + 40 * k + 8)
        sections.append((va, vsize, raw, rsize))

    def cstr(off):
        return data[off:data.index(b"\0", off)].decode("ascii", "replace")

    out = {}
    d = rva_to_off(sections, imp_rva)
    while d is not None:
        ilt, _, _, name_rva, iat = struct.unpack_from("<IIIII", data, d)
        if not name_rva:
            break
        dll = cstr(rva_to_off(sections, name_rva)).lower()
        names = set()
        t = rva_to_off(sections, ilt or iat)
        step, flag = (8, 1 << 63) if pe64 else (4, 1 << 31)
        while t is not None:
            v = struct.unpack_from("<Q" if pe64 else "<I", data, t)[0]
            if not v:
                break
            if not v & flag:
                names.add(cstr(rva_to_off(sections, v & 0x7FFFFFFF) + 2))
            t += step
        out[dll] = names
        d += 20
    return machine, out


def checks(src_dir):
    s10 = open(os.path.join(src_dir, "d3d10smoke.cpp")).read()
    s11 = open(os.path.join(src_dir, "d3d11smoke.cpp")).read()
    build = open(os.path.join(src_dir, "build.sh")).read()

    check("D3D10CreateDevice(chosen, D3D10_DRIVER_TYPE_HARDWARE" in s10 and "D3D11CreateDevice" not in s10
          and "d3d11.h" not in s10,
          "source: the device comes from D3D10CreateDevice on the chosen adapter (HARDWARE), no D3D11 call or header")
    check('build("vs_main", "vs_4_0", vs) && build("ps_main", "ps_4_0", ps)' in s10,
          "source: shaders compiled as vs_4_0 / ps_4_0")
    check(shader(s10) is not None and shader(s10) == shader(s11),
          "source: the shader text is the same as d3d11smoke's (same image)")
    for sig in ("uint64_t expectedHash(int width, int height, int frame) {", "int loopsFor(const Args& a, int f) {"):
        a, b = func(s10, sig), func(s11, sig)
        check(a is not None and a == b, f"source: {sig.split('(')[0]} is the same as d3d11smoke's")
    fmt = re.compile(r'"(result: (?:adapter|wall_ms|ramp|pixels_bad)=[^"]*)"')
    check(fmt.findall(s10) == fmt.findall(s11) and len(fmt.findall(s10)) == 4,
          "source: the four result line formats are the same as d3d11smoke's (parsers and check-hashes.py)")
    check('"result: api=d3d10 ' in s10, "source: an extra result line names the API")
    m = re.search(r"disjoint->Begin\(\);\n    for \(int f = 0; f < a\.frames; f\+\+\) \{(.*?)\n    \}\n", s10, re.S)
    body = m.group(1) if m else ""
    check("cb->Map(D3D10_MAP_WRITE_DISCARD, 0, &m)" in body and "cb->Unmap();" in body and "dev->Draw(3, 0);" in body,
          "source: every frame maps the constant buffer WRITE_DISCARD (the upload path AFR broadcasts) and draws")
    check("staging->Map(0, D3D10_MAP_READ, 0, &m)" in s10 and "px[2] != lastFrame" in s10,
          "source: the last frame is read back and every pixel checked")
    check("--dump-dxbc" not in s10 and "--dxbc" not in s10, "source: no native-build shader blob options (Windows exe only)")
    for arch, cxx, exe in (("win64", '"$cxx"', "d3d10smoke.exe"), ("win32", '"$cxx32"', "d3d10smoke32.exe")):
        check(f'{cxx} -std=c++17 -O2 -Wall -static -o "$out/{exe}" "$here/d3d10smoke.cpp" \\\n      -ld3d10 -ldxgi -luuid' in build,
              f"build.sh {arch}: builds {exe} with -ld3d10 -ldxgi")

    need = os.environ.get("D3D10SMOKE_REQUIRE_EXE") == "1"
    for exe, want in (("d3d10smoke.exe", 0x8664), ("d3d10smoke32.exe", 0x14C)):
        p = os.path.join(src_dir, "bin", exe)
        if not os.path.exists(p):
            check(not need, f"bin/{exe}: not built" + (" (required)" if need else " (skipped)"))
            continue
        machine, imps = pe_imports(p)
        check(machine == want, f"bin/{exe}: PE machine 0x{(machine or 0):04x} (want 0x{want:04x})")
        check("D3D10CreateDevice" in imps.get("d3d10.dll", set()),
              f"bin/{exe}: imports D3D10CreateDevice from d3d10.dll")
        check("CreateDXGIFactory1" in imps.get("dxgi.dll", set()), f"bin/{exe}: imports CreateDXGIFactory1 from dxgi.dll")
        check("d3d11.dll" not in imps and "d3d10core.dll" not in imps and "d3d10_1.dll" not in imps,
              f"bin/{exe}: no direct import of d3d11.dll, d3d10core.dll or d3d10_1.dll ({sorted(k for k in imps if k.startswith('d3d'))})")


MUTANTS = [
    ("d3d10smoke.cpp", 'build("vs_main", "vs_4_0", vs)', 'build("vs_main", "vs_5_0", vs)'),
    ("d3d10smoke.cpp", "acc += sin(p.x * 12.9898", "acc += cos(p.x * 12.9898"),
    ("d3d10smoke.cpp", "  uint64_t h = 1469598103934665603ull;", "  uint64_t h = 1469598103934665604ull;"),
    ("d3d10smoke.cpp", "  double share = 1.0 / 16.0 +", "  double share = 1.0 / 8.0 +"),
    ("d3d10smoke.cpp", '"result: pixels_bad=%ld rgb_fnv1a', '"result: bad=%ld rgb_fnv1a'),
    ("d3d10smoke.cpp", "D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0, D3D10_SDK_VERSION", "D3D10_DRIVER_TYPE_WARP, nullptr, 0, D3D10_SDK_VERSION"),
    ("d3d10smoke.cpp", "      if (FAILED(cb->Map(D3D10_MAP_WRITE_DISCARD, 0, &m)))", "      if (FAILED(cb->Map(D3D10_MAP_WRITE_NO_OVERWRITE, 0, &m)))"),
    ("d3d10smoke.cpp", "px[2] != lastFrame", "px[2] != 0"),
    ("build.sh", '-o "$out/d3d10smoke.exe" "$here/d3d10smoke.cpp" \\\n      -ld3d10', '-o "$out/d3d10smoke.exe" "$here/d3d10smoke.cpp" \\\n      -ld3d11'),
    ("build.sh", '-o "$out/d3d10smoke32.exe"', '-o "$out/d3d10smoke-32.exe"'),
]


def mutate():
    global QUIET, FAIL, CHECKS
    QUIET = True
    os.environ.pop("D3D10SMOKE_REQUIRE_EXE", None)
    caught = 0
    for f, old, new in MUTANTS:
        tmp = tempfile.mkdtemp(prefix="o2g-d3d10-mut-")
        try:
            for g in ("d3d10smoke.cpp", "d3d11smoke.cpp", "build.sh"):
                shutil.copy2(os.path.join(HERE, g), tmp)
            p = os.path.join(tmp, f)
            s = open(p).read()
            if s.count(old) != 1:
                print(f"MUTANT NOT APPLIED {f}: {old[:60]!r}")
                return 1
            open(p, "w").write(s.replace(old, new))
            FAIL, CHECKS = 0, 0
            checks(tmp)     # no bin/ in the copy: the exe checks are skipped
            ok = FAIL > 0
            caught += ok
            print(("caught   " if ok else "SURVIVED ") + f"{f}: {old.strip()[:70]}")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
    print(f"mutants: {caught}/{len(MUTANTS)} caught")
    return 0 if caught == len(MUTANTS) else 1


if __name__ == "__main__":
    if "--mutate" in sys.argv:
        sys.exit(mutate())
    checks(HERE)
    print(f"d3d10smoke: {CHECKS} checks, {FAIL} failed")
    sys.exit(1 if FAIL else 0)
