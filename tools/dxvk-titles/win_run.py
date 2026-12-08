#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Windows runner for one D3D9 / D3D10 / D3D11 title on our DXVK build: DRY RUN ONLY.

Prints what a run on Windows would do, after every check, and starts nothing. There is no real mode in
this version: real runs on Windows wait for a Windows test PC and the maintainer's go. It runs in any
Python 3.8+ (Windows or Linux), reads files only, creates and changes nothing, touches no GPU.

  win_run.py --dry-run --exe GAME.exe --api d3d9|d3d10|d3d11 [--mode fork1|native] --dlls FORK_OUT
             [--log-dir DIR] [--dxvk-config "dxvk.key = value;..."] [--] [game args...]

  --mode fork1   (default) our DXVK DLLs next to the exe, one GPU: O2G_SINGLE_GPU=1, no O2G_AFR
  --mode native  the control: Windows' own Direct3D, nothing copied, no DXVK variables
  --dlls         the fork's output folder: win64/bin and win32/bin (from the fork's package script) and a
                 SHA256SUMS that names every DLL used (paths relative to the folder); fork1 needs it
  --dxvk-config  DXVK_CONFIG for the run; default "dxvk.enableDescriptorHeap = False" (the project's rule:
                 descriptor heaps off in every DXVK run, so stock and fork use the same descriptor model)

Checks (each refusal names its reason):
  exit 3  refused for good: the exe or a folder up to two levels above it has an anti-cheat marker (the
          app's list, tools/app/o2gapp/safety.py), or the exe is inside a Steam library. Never worked around.
  exit 2  cannot run as asked: no --dry-run, no exe or not a Windows program, a CPU type other than x86 or
          x64, a missing DLL or SHA256SUMS line, a DLL whose sha256 differs, a backup folder of an earlier
          run still in the game folder (restore it first).
  exit 0  the plan below would be carried out.
Per API (DXVK's DLL names): d3d9 = d3d9.dll; d3d10 = d3d10core.dll + d3d11.dll + dxgi.dll (DXVK's D3D10
creates its device through its D3D11); d3d11 = d3d11.dll + dxgi.dll. The DLL bitness follows the exe
(PE32 = win32, PE32+ = win64).
"""
import argparse
import hashlib
import os
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "app"))
from o2gapp.safety import anticheat_marker, in_steam  # noqa: E402  (one anti-cheat list for app and runner)

DLLS = {"d3d9": ("d3d9.dll",), "d3d10": ("d3d10core.dll", "d3d11.dll", "dxgi.dll"),
        "d3d11": ("d3d11.dll", "dxgi.dll")}
MACHINES = {0x14C: "win32", 0x8664: "win64"}
HEAPS_OFF = "dxvk.enableDescriptorHeap = False"
BACKUP = "o2g-backup"


def pe_arch(path):
    """'win32' / 'win64', or (None, why)."""
    try:
        with open(path, "rb") as f:
            head = f.read(4096)
    except OSError as e:
        return None, f"cannot read the exe ({e.strerror})"
    if len(head) < 0x40 or head[:2] != b"MZ":
        return None, "not a Windows program (no MZ header)"
    off = struct.unpack_from("<I", head, 0x3C)[0]
    if off + 6 > len(head) or head[off:off + 4] != b"PE\0\0":
        return None, "not a Windows program (no PE header)"
    machine = struct.unpack_from("<H", head, off + 4)[0]
    if machine not in MACHINES:
        return None, f"CPU type 0x{machine:04x} is not x86 or x64"
    return MACHINES[machine], ""


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def read_sums(path):
    sums = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            parts = line.split()
            if len(parts) == 2:
                sums[parts[1].lstrip("*").lstrip("./")] = parts[0].lower()
    return sums


def dll_kind(path):
    """open2gpu-fork when the version resource says Open2GPU (UTF-16), as tools/d3d11smoke/dxvk-info.sh."""
    data = Path(path).read_bytes()
    return "open2gpu-fork" if "Open2GPU".encode("utf-16-le") in data else "no-open2gpu-marker"


def plan(a):
    """(exit code, lines). Reads files only."""
    out, why = [], []
    exe = Path(a.exe)
    if in_steam(exe):
        return 3, [f"REFUSED: {exe} is inside a Steam library; runs use a copy outside it, nothing is written there"]
    if not exe.is_file():
        return 2, [f"REFUSED: no exe at {exe}"]
    m = anticheat_marker(exe.parent)
    if m:
        return 3, [f"REFUSED: anti-cheat marker '{m}' near the exe: this title is never run with our DLLs "
                   f"(and nothing tries to get around anti-cheat)"]
    arch, bad = pe_arch(exe)
    if not arch:
        return 2, [f"REFUSED: {bad}"]
    game = exe.parent
    out += [f"exe={exe}", f"exe_arch={arch}", f"api={a.api}", f"mode={a.mode}", f"workdir={game}"]
    names = DLLS[a.api]
    env = {}
    copies = []
    if a.mode == "fork1":
        src = Path(a.dlls) / arch / "bin"
        sums_path = Path(a.dlls) / "SHA256SUMS"
        if not sums_path.is_file():
            why.append(f"no SHA256SUMS in {a.dlls} (the DLL set must be pinned)")
            sums = {}
        else:
            sums = read_sums(sums_path)
        for n in names:
            p = src / n
            rel = f"{arch}/bin/{n}"
            if not p.is_file():
                why.append(f"missing {p}")
                continue
            if sums_path.is_file():
                if rel not in sums:
                    why.append(f"{rel} is not in SHA256SUMS")
                    continue
                if sha256(p) != sums[rel]:
                    why.append(f"{rel} does not match SHA256SUMS")
                    continue
            copies.append((p, game / n, dll_kind(p)))
        if (game / BACKUP).exists():
            why.append(f"{game / BACKUP} exists: an earlier run was not restored")
        env = {"DXVK_LOG_LEVEL": "info", "DXVK_LOG_PATH": str(a.log_dir or (game / "o2g-logs")),
               "DXVK_CONFIG": HEAPS_OFF if a.dxvk_config is None else a.dxvk_config, "O2G_SINGLE_GPU": "1"}
    if why:
        return 2, out + [f"REFUSED: {w}" for w in why]
    out.append("dry_run=1 (nothing was created, copied or started)")
    out.append("would:")
    k = 1
    if a.mode == "fork1":
        present = [n for n in names if (game / n).exists()]
        if present:
            out.append(f"  {k}. move the game's own {', '.join(present)} to {game / BACKUP}")
            k += 1
        for p, dst, kind in copies:
            out.append(f"  {k}. copy {p} -> {dst} ({kind}, sha256 {sha256(p)[:16]})")
            k += 1
        if (game / "dxvk.conf").exists():
            out.append(f"  note: {game / 'dxvk.conf'} exists and DXVK reads it too (dxvk.conf in the working "
                       f"folder); it is recorded, not changed")
        if a.api == "d3d9":
            out.append("  note: the fork has no Open2GPU code in D3D9: this measures DXVK's D3D9 path on one GPU")
        out.append(f"  {k}. set " + " ".join(f"{key}={val!r}" for key, val in env.items()) + " (O2G_AFR not set)")
        k += 1
    else:
        out.append(f"  {k}. no DLL copied, no DXVK variable: Windows' own {a.api.upper()} runtime")
        k += 1
    out.append(f"  {k}. start in {game}: {exe.name}" + ("".join(f" {x}" for x in a.args) if a.args else ""))
    k += 1
    if a.mode == "fork1":
        out.append(f"  {k}. after the exit: delete the copied DLLs, move any backup back, write dxvk-info.txt "
                   f"(DLL version and kind, the log's DXVK version, descriptor heap/buffer, binding model, "
                   f"DXVK_CONFIG) next to the logs")
    return 0, out


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--dry-run", action="store_true", help="the only mode in this version")
    p.add_argument("--exe", required=True)
    p.add_argument("--api", required=True, choices=sorted(DLLS))
    p.add_argument("--mode", default="fork1", choices=("fork1", "native"))
    p.add_argument("--dlls", help="fork output folder (win64/bin, win32/bin, SHA256SUMS)")
    p.add_argument("--log-dir")
    p.add_argument("--dxvk-config")
    p.add_argument("args", nargs="*")
    a = p.parse_args(argv)
    if not a.dry_run:
        print("REFUSED: only --dry-run exists in this version; real Windows runs need a Windows test PC "
              "and the maintainer's go", file=sys.stderr)
        return 2
    if a.mode == "fork1" and not a.dlls:
        print("REFUSED: --mode fork1 needs --dlls", file=sys.stderr)
        return 2
    rc, lines = plan(a)
    for line in lines:
        print(line, file=sys.stderr if line.startswith("REFUSED") else sys.stdout)
    return rc


if __name__ == "__main__":
    sys.exit(main())
