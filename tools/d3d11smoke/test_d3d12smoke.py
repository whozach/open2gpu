#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""d3d12smoke (the Direct3D 12 variant of d3d11smoke): CPU-only checks, nothing is run.

Source: the device comes from D3D12CreateDevice on the chosen adapter (no D3D11 call or header),
shaders are compiled as vs_5_0 / ps_5_0, and the shader text, the expected-hash function, the ramp
function and the result line formats are the same as d3d11smoke's, so the programs' hashes compare
1:1. The frame loop is the D3D12 pattern the P4 fork has to handle: two frame slots (the slot's
fence is waited for before its allocator is reset), ONE command list per frame on one direct queue,
each frame's constants written into its own 256-byte slice of a mapped upload buffer and bound as a
root CBV, a fence signal after every frame, Present every frame with --swapchain.
build.sh: win64 and win32 build d3d12smoke with -ld3d12.
Built exes (bin/d3d12smoke.exe, bin/d3d12smoke32.exe, when present; D3D12SMOKE_REQUIRE_EXE=1 makes them
required): the right PE machine, D3D12CreateDevice and D3D12SerializeRootSignature from d3d12.dll,
CreateDXGIFactory1 from dxgi.dll, and no import of d3d12core.dll, d3d11.dll or d3d10*.dll.

  python3 test_d3d12smoke.py            -> "N checks, F failed"
  python3 test_d3d12smoke.py --mutate   -> every source mutant must fail the checks
"""
import os
import re
import shutil
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from test_d3d10smoke import func, pe_imports, shader  # noqa: E402  (same helpers)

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


def checks(src_dir):
    s12 = open(os.path.join(src_dir, "d3d12smoke.cpp")).read()
    s11 = open(os.path.join(src_dir, "d3d11smoke.cpp")).read()
    build = open(os.path.join(src_dir, "build.sh")).read()

    check("D3D12CreateDevice(chosen, D3D_FEATURE_LEVEL_11_0" in s12 and "D3D11CreateDevice" not in s12
          and "d3d11.h" not in s12,
          "source: the device comes from D3D12CreateDevice on the chosen adapter, no D3D11 call or header")
    check('build("vs_main", "vs_5_0", vs) && build("ps_main", "ps_5_0", ps)' in s12,
          "source: shaders compiled as vs_5_0 / ps_5_0")
    check(shader(s12) is not None and shader(s12) == shader(s11),
          "source: the shader text is the same as d3d11smoke's (same image)")
    for sig in ("uint64_t expectedHash(int width, int height, int frame) {", "int loopsFor(const Args& a, int f) {"):
        a, b = func(s12, sig), func(s11, sig)
        check(a is not None and a == b, f"source: {sig.split('(')[0]} is the same as d3d11smoke's")
    fmt = re.compile(r'"(result: (?:adapter|wall_ms|ramp|pixels_bad)=[^"]*)"')
    check(fmt.findall(s12) == fmt.findall(s11) and len(fmt.findall(s12)) == 4,
          "source: the four result line formats are the same as d3d11smoke's (parsers and check-hashes.py)")
    check('"result: api=d3d12 ' in s12 and "lists_per_frame=1" in s12, "source: an extra result line names the API")
    check("constexpr int kSlots = 2;" in s12 and "constexpr UINT kCbSlice = 256;" in s12,
          "source: two frame slots, 256-byte constant slices (D3D12 alignment)")

    m = re.search(r"\n    for \(int f = 0; f < a\.frames; f\+\+\) \{\n      if \(a\.swapchain\) pumpMessages\(\);(.*?)\n    \}\n    if \(failed\) break;",
                  s12, re.S)
    body = m.group(1) if m else ""
    check(body.count("ExecuteCommandLists(") == 1 and "queue->ExecuteCommandLists(1, lists);" in body,
          "frame loop: one ExecuteCommandLists with one command list per frame")
    check("const int s = f % kSlots;\n      waitFence(slotFence[s]);" in body
          and body.index("waitFence(slotFence[s])") < body.index("alloc[s]->Reset()"),
          "frame loop: the slot's fence is waited for before its allocator is reset")
    check("std::memcpy(cbMap + size_t(f) * kCbSlice, fparams, sizeof(fparams));" in body
          and "SetGraphicsRootConstantBufferView(0, cb->GetGPUVirtualAddress() + UINT64(f) * kCbSlice)" in body,
          "frame loop: each frame writes and binds its own slice of the mapped upload buffer (root CBV)")
    check("queue->Signal(fence, ++fenceValue);" in body and "slotFence[s] = fenceValue;" in body,
          "frame loop: a fence signal after every frame, remembered per slot")
    check("if (swapchain && FAILED(swapchain->Present(0, 0)))" in body
          and body.index("ExecuteCommandLists(") < body.index("swapchain->Present("),
          "frame loop: with --swapchain every frame is presented, after its command list")
    check("D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET" in body
          and "D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT" in body,
          "frame loop: back buffers go PRESENT -> RENDER_TARGET -> PRESENT")
    check("CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);" in body and "if (last) {" in body,
          "frame loop: the last frame is copied to the readback buffer")
    check("px[2] != lastFrame" in s12 and "fp.Footprint.RowPitch" in s12,
          "source: the last frame is read back (padded rows) and every pixel checked")
    check("if (fence && fenceEvent && fenceValue) waitFence(fenceValue);" in s12,
          "source: nothing is in flight when objects are released")
    for arch, cxx, exe in (("win64", '"$cxx"', "d3d12smoke.exe"), ("win32", '"$cxx32"', "d3d12smoke32.exe")):
        check(f'{cxx} -std=c++17 -O2 -Wall -static -o "$out/{exe}" "$here/d3d12smoke.cpp" \\\n      -ld3d12 -ldxgi -luuid' in build,
              f"build.sh {arch}: builds {exe} with -ld3d12 -ldxgi")

    need = os.environ.get("D3D12SMOKE_REQUIRE_EXE") == "1"
    for exe, want in (("d3d12smoke.exe", 0x8664), ("d3d12smoke32.exe", 0x14C)):
        p = os.path.join(src_dir, "bin", exe)
        if not os.path.exists(p):
            check(not need, f"bin/{exe}: not built" + (" (required)" if need else " (skipped)"))
            continue
        machine, imps = pe_imports(p)
        check(machine == want, f"bin/{exe}: PE machine 0x{(machine or 0):04x} (want 0x{want:04x})")
        check({"D3D12CreateDevice", "D3D12SerializeRootSignature"} <= imps.get("d3d12.dll", set()),
              f"bin/{exe}: imports D3D12CreateDevice and D3D12SerializeRootSignature from d3d12.dll")
        check("CreateDXGIFactory1" in imps.get("dxgi.dll", set()), f"bin/{exe}: imports CreateDXGIFactory1 from dxgi.dll")
        check(not any(k in imps for k in ("d3d12core.dll", "d3d11.dll", "d3d10.dll", "d3d10core.dll")),
              f"bin/{exe}: no direct import of d3d12core, d3d11 or d3d10 ({sorted(k for k in imps if k.startswith('d3d'))})")


MUTANTS = [
    ("d3d12smoke.cpp", 'build("vs_main", "vs_5_0", vs)', 'build("vs_main", "vs_4_0", vs)'),
    ("d3d12smoke.cpp", "acc += sin(p.x * 12.9898", "acc += cos(p.x * 12.9898"),
    ("d3d12smoke.cpp", "  uint64_t h = 1469598103934665603ull;", "  uint64_t h = 1469598103934665604ull;"),
    ("d3d12smoke.cpp", "  double share = 1.0 / 16.0 +", "  double share = 1.0 / 8.0 +"),
    ("d3d12smoke.cpp", '"result: pixels_bad=%ld rgb_fnv1a', '"result: bad=%ld rgb_fnv1a'),
    ("d3d12smoke.cpp", "constexpr int kSlots = 2;", "constexpr int kSlots = 1;"),
    ("d3d12smoke.cpp", "      waitFence(slotFence[s]);             // the slot's previous frame is done\n", ""),
    ("d3d12smoke.cpp", "std::memcpy(cbMap + size_t(f) * kCbSlice,", "std::memcpy(cbMap,"),
    ("d3d12smoke.cpp", "cb->GetGPUVirtualAddress() + UINT64(f) * kCbSlice)", "cb->GetGPUVirtualAddress())"),
    ("d3d12smoke.cpp", "      queue->Signal(fence, ++fenceValue);\n", ""),
    ("d3d12smoke.cpp", "      if (swapchain && FAILED(swapchain->Present(0, 0))) {", "      if (swapchain && last && FAILED(swapchain->Present(0, 0))) {"),
    ("d3d12smoke.cpp", "px[2] != lastFrame", "px[2] != 0"),
    ("d3d12smoke.cpp", "D3D12CreateDevice(chosen, D3D_FEATURE_LEVEL_11_0", "D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0"),
    ("build.sh", '-o "$out/d3d12smoke.exe" "$here/d3d12smoke.cpp" \\\n      -ld3d12', '-o "$out/d3d12smoke.exe" "$here/d3d12smoke.cpp" \\\n      -ld3d11'),
    ("build.sh", '-o "$out/d3d12smoke32.exe"', '-o "$out/d3d12smoke-32.exe"'),
]


def mutate():
    global QUIET, FAIL, CHECKS
    QUIET = True
    os.environ.pop("D3D12SMOKE_REQUIRE_EXE", None)
    caught = 0
    for f, old, new in MUTANTS:
        tmp = tempfile.mkdtemp(prefix="o2g-d3d12-mut-")
        try:
            for g in ("d3d12smoke.cpp", "d3d11smoke.cpp", "build.sh"):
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
    print(f"d3d12smoke: {CHECKS} checks, {FAIL} failed")
    sys.exit(1 if FAIL else 0)
