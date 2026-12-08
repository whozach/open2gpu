#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests of win_run.py (Windows dry-run runner) on fake exes and a fake DLL set. CPU only, nothing started.

  test_win_run.py            the checks
  test_win_run.py --mutate   broken copies of win_run.py; each must fail at least one check
Optional: WIN_RUN_REAL_DLLS=<fork output folder> also checks a real DLL set against its SHA256SUMS.
"""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
RUNNER = HERE / "win_run.py"
FAILS = []
COUNT = [0]


def pe(path, machine=0x8664, mz=True, pe_sig=True):
    head = bytearray(512)
    if mz:
        head[0:2] = b"MZ"
    struct.pack_into("<I", head, 0x3C, 0x80)
    if pe_sig:
        head[0x80:0x84] = b"PE\0\0"
    struct.pack_into("<H", head, 0x84, machine)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(head))
    return path


def dllset(root, marker=True, sums=True, skip=()):
    lines = []
    for arch in ("win32", "win64"):
        for n in ("d3d9.dll", "d3d10core.dll", "d3d11.dll", "dxgi.dll", "d3d8.dll"):
            rel = f"{arch}/bin/{n}"
            if rel in skip:
                continue
            p = root / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            body = f"fake {rel} v3.2-18-g0000000".encode() + (("Open2GPU".encode("utf-16-le")) if marker else b"")
            p.write_bytes(body)
            lines.append(f"{hashlib.sha256(body).hexdigest()}  {rel}")
    if sums:
        (root / "SHA256SUMS").write_text("\n".join(lines) + "\n", encoding="utf-8")
    return root


def run(runner, *args):
    r = subprocess.run([sys.executable, str(runner), *map(str, args)], capture_output=True, text=True, timeout=60)
    return r.returncode, r.stdout, r.stderr


def tree(d):
    return sorted((str(p.relative_to(d)), p.stat().st_mtime_ns) for p in Path(d).rglob("*"))


def check(name, ok, detail=""):
    COUNT[0] += 1
    print(("ok   " if ok else "FAIL ") + name + ("" if ok else f"  ({detail})"))
    if not ok:
        FAILS.append(name)


def cases(runner):
    t = Path(tempfile.mkdtemp(prefix="o2g-winrun-"))
    try:
        dl = dllset(t / "fork")
        g64 = pe(t / "games" / "g64" / "bin" / "game.exe", 0x8664)
        g32 = pe(t / "games" / "g32" / "game.exe", 0x14C)
        before = tree(t)

        rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d11", "--dlls", dl, "--", "-w", "1280")
        check("d3d11 win64: exit 0", rc == 0, e)
        check("d3d11 win64: d3d11.dll and dxgi.dll from win64/bin", "win64/bin/d3d11.dll ->" in o and "win64/bin/dxgi.dll ->" in o, o)
        check("d3d11 win64: no d3d9/d3d10core copied", "d3d9.dll ->" not in o and "d3d10core.dll ->" not in o, o)
        check("d3d11: heaps off, one GPU, logs, no O2G_AFR",
              "DXVK_CONFIG='dxvk.enableDescriptorHeap = False'" in o and "O2G_SINGLE_GPU='1'" in o
              and "DXVK_LOG_LEVEL='info'" in o and "O2G_AFR=" not in o, o)
        check("d3d11: game args passed", "game.exe -w 1280" in o, o)
        check("d3d11: fork marker read", "(open2gpu-fork," in o, o)
        check("dry run: nothing created or changed", tree(t) == before)

        rc, o, e = run(runner, "--dry-run", "--exe", g32, "--api", "d3d9", "--dlls", dl)
        check("d3d9 win32: exit 0, d3d9.dll from win32/bin only",
              rc == 0 and "win32/bin/d3d9.dll ->" in o and "dxgi.dll ->" not in o and "d3d11.dll ->" not in o, o + e)
        check("d3d9: note that the fork has no Open2GPU code there", "no Open2GPU code in D3D9" in o, o)
        check("exe_arch=win32 for PE32", "exe_arch=win32" in o, o)

        rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d10", "--dlls", dl)
        check("d3d10: d3d10core + d3d11 + dxgi",
              rc == 0 and all(f"win64/bin/{n} ->" in o for n in ("d3d10core.dll", "d3d11.dll", "dxgi.dll")), o + e)
        check("d3d10: no D3D9 note", "D3D9" not in o, o)

        rc, o, e = run(runner, "--exe", g64, "--api", "d3d11", "--dlls", dl)
        check("no --dry-run: exit 2, refused", rc == 2 and "only --dry-run" in e, f"{rc} {e}")
        rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d11")
        check("fork1 without --dlls: exit 2", rc == 2 and "needs --dlls" in e, f"{rc} {e}")
        rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d11", "--mode", "afr", "--dlls", dl)
        check("--mode afr does not exist: exit 2", rc == 2, f"{rc}")
        rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d12", "--dlls", dl)
        check("--api d3d12 does not exist: exit 2", rc == 2, f"{rc}")

        rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d11", "--mode", "native")
        check("native: exit 0, nothing copied, no DXVK variable",
              rc == 0 and "copy " not in o and "DXVK_" not in o and "O2G_" not in o and "no DLL copied" in o, o + e)

        rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d11", "--dlls", dl, "--dxvk-config", "dxvk.hud = fps")
        check("--dxvk-config wins over the default", rc == 0 and "DXVK_CONFIG='dxvk.hud = fps'" in o, o)

        for name, mk in (("EasyAntiCheat", "dir"), ("BattlEye", "dir"), ("start_protected_game.exe", "file")):
            gd = t / "ac" / name / "bin"
            exe = pe(gd / "game.exe")
            m = gd.parent / name if mk == "dir" else gd / name
            (m.mkdir(parents=True, exist_ok=True) if mk == "dir" else m.write_bytes(b""))
            rc, o, e = run(runner, "--dry-run", "--exe", exe, "--api", "d3d11", "--dlls", dl)
            check(f"anti-cheat marker {name}: exit 3, refused", rc == 3 and "anti-cheat" in e and "copy" not in o, f"{rc} {e}")
        exe = pe(t / "lib" / "steamapps" / "common" / "x" / "game.exe")
        rc, o, e = run(runner, "--dry-run", "--exe", exe, "--api", "d3d11", "--dlls", dl)
        check("Steam library: exit 3", rc == 3 and "Steam library" in e, f"{rc} {e}")
        exe = pe(t / "ow" / "Overwatch" / "game.exe")
        rc, o, e = run(runner, "--dry-run", "--exe", exe, "--api", "d3d11", "--dlls", dl)
        check("Overwatch folder: exit 3", rc == 3, f"{rc} {e}")

        rc, o, e = run(runner, "--dry-run", "--exe", t / "nope.exe", "--api", "d3d11", "--dlls", dl)
        check("missing exe: exit 2", rc == 2 and "no exe" in e, f"{rc} {e}")
        for nm, kw in (("no MZ", dict(mz=False)), ("no PE", dict(pe_sig=False)), ("ARM64", dict(machine=0xAA64))):
            exe = pe(t / "bad" / nm.replace(" ", "") / "game.exe", **kw)
            rc, o, e = run(runner, "--dry-run", "--exe", exe, "--api", "d3d11", "--dlls", dl)
            check(f"{nm}: exit 2", rc == 2 and "REFUSED" in e, f"{rc} {e}")

        d2 = dllset(t / "fork-nosums", sums=False)
        rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d11", "--dlls", d2)
        check("no SHA256SUMS: exit 2", rc == 2 and "no SHA256SUMS" in e, f"{rc} {e}")
        d3 = dllset(t / "fork-bad")
        (d3 / "win64" / "bin" / "dxgi.dll").write_bytes(b"changed")
        rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d11", "--dlls", d3)
        check("changed DLL: exit 2", rc == 2 and "win64/bin/dxgi.dll does not match" in e, f"{rc} {e}")
        rc, o, e = run(runner, "--dry-run", "--exe", g32, "--api", "d3d11", "--dlls", d3)
        check("changed win64 DLL does not block a win32 run", rc == 0, f"{rc} {e}")
        d4 = dllset(t / "fork-miss", skip=("win32/bin/d3d9.dll",))
        rc, o, e = run(runner, "--dry-run", "--exe", g32, "--api", "d3d9", "--dlls", d4)
        check("missing DLL: exit 2", rc == 2 and "missing" in e, f"{rc} {e}")
        d5 = dllset(t / "fork-unlisted")
        s = (d5 / "SHA256SUMS").read_text(encoding="utf-8").splitlines()
        (d5 / "SHA256SUMS").write_text("\n".join(x for x in s if "win64/bin/d3d11.dll" not in x) + "\n", encoding="utf-8")
        rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d11", "--dlls", d5)
        check("DLL not in SHA256SUMS: exit 2", rc == 2 and "not in SHA256SUMS" in e, f"{rc} {e}")
        d6 = dllset(t / "fork-stock", marker=False)
        rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d11", "--dlls", d6)
        check("stock DLL set is named no-open2gpu-marker", rc == 0 and "(no-open2gpu-marker," in o, o + e)

        gd = g64.parent
        (gd / "dxgi.dll").write_bytes(b"game's own")
        (gd / "dxvk.conf").write_text("dxvk.hud = 1\n", encoding="utf-8")
        before2 = tree(t)
        rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d11", "--dlls", dl)
        check("game's own DLL: moved to the backup first", rc == 0 and "move the game's own dxgi.dll" in o, o + e)
        check("existing dxvk.conf is reported", "dxvk.conf" in o and "DXVK reads it too" in o, o)
        check("dry run with a game DLL: nothing changed", tree(t) == before2)
        (gd / "o2g-backup").mkdir()
        rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d11", "--dlls", dl)
        check("backup of an earlier run: exit 2", rc == 2 and "was not restored" in e, f"{rc} {e}")
        (gd / "o2g-backup").rmdir()

        real = os.environ.get("WIN_RUN_REAL_DLLS")
        if real:
            rc, o, e = run(runner, "--dry-run", "--exe", g64, "--api", "d3d11", "--dlls", real)
            check("real DLL set: exit 0, fork marker", rc == 0 and "(open2gpu-fork," in o, o + e)
            rc, o, e = run(runner, "--dry-run", "--exe", g32, "--api", "d3d9", "--dlls", real)
            check("real DLL set win32 d3d9: exit 0", rc == 0, o + e)
    finally:
        shutil.rmtree(t, ignore_errors=True)


MUTANTS = [
    ("anti-cheat check skipped", "    if m:\n        return 3,", "    if False:\n        return 3,"),
    ("Steam check skipped", "    if in_steam(exe):", "    if False:"),
    ("bitness swapped", 'MACHINES = {0x14C: "win32", 0x8664: "win64"}', 'MACHINES = {0x14C: "win64", 0x8664: "win32"}'),
    ("ARM64 accepted", 'MACHINES = {0x14C: "win32", 0x8664: "win64"}', 'MACHINES = {0x14C: "win32", 0x8664: "win64", 0xAA64: "win64"}'),
    ("d3d10 without d3d10core", '"d3d10": ("d3d10core.dll", "d3d11.dll", "dxgi.dll")', '"d3d10": ("d3d11.dll", "dxgi.dll")'),
    ("d3d11 without dxgi", '"d3d11": ("d3d11.dll", "dxgi.dll")}', '"d3d11": ("d3d11.dll",)}'),
    ("sha256 not compared", "if sha256(p) != sums[rel]:", "if False:"),
    ("no SHA256SUMS accepted", '            why.append(f"no SHA256SUMS in', '            print(f"no SHA256SUMS in'),
    ("unlisted DLL accepted", "                if rel not in sums:\n                    why.append", "                if False:\n                    why.append"),
    ("backup folder ignored", "if (game / BACKUP).exists():", "if False:"),
    ("heaps not off by default", 'HEAPS_OFF = "dxvk.enableDescriptorHeap = False"', 'HEAPS_OFF = ""'),
    ("--dxvk-config ignored", "HEAPS_OFF if a.dxvk_config is None else a.dxvk_config", "HEAPS_OFF"),
    ("one-GPU mode not set", '"O2G_SINGLE_GPU": "1"}', '"O2G_AFR": "afr"}'),
    ("real mode allowed", "    if not a.dry_run:\n", "    if False:\n"),
    ("not a PE accepted", 'head[off:off + 4] != b"PE\\0\\0"', "False"),
    ("game DLL not backed up", "        if present:\n", "        if False:\n"),
    ("d3d9 note dropped", '        if a.api == "d3d9":', '        if False:'),
    ("native copies DLLs", '    if a.mode == "fork1":\n        src', '    if True:\n        src'),
]


def mutate():
    src = RUNNER.read_text(encoding="utf-8")
    caught = 0
    for name, old, new in MUTANTS:
        if old not in src:
            print(f"MUTANT NOT APPLIED: {name}")
            continue
        t = Path(tempfile.mkdtemp(prefix="o2g-winrun-mut-"))
        try:
            (t / "tools" / "dxvk-titles").mkdir(parents=True)
            (t / "tools" / "app").symlink_to(HERE.parent / "app")
            m = t / "tools" / "dxvk-titles" / "win_run.py"
            m.write_text(src.replace(old, new, 1), encoding="utf-8")
            FAILS.clear()
            out = open(os.devnull, "w")
            so = sys.stdout
            sys.stdout = out
            try:
                cases(m)
            finally:
                sys.stdout = so
                out.close()
            ok = bool(FAILS)
            caught += ok
            print(("caught   " if ok else "SURVIVED ") + name + (f" ({FAILS[0]})" if ok else ""))
        finally:
            shutil.rmtree(t, ignore_errors=True)
    print(f"win_run mutants: {caught}/{len(MUTANTS)} caught")
    return 0 if caught == len(MUTANTS) else 1


if __name__ == "__main__":
    if "--mutate" in sys.argv:
        sys.exit(mutate())
    cases(RUNNER)
    print(f"win_run: {COUNT[0]} checks, {len(FAILS)} failed")
    sys.exit(1 if FAILS else 0)
