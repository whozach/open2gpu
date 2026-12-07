#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Open2GPU: check the patch series in patches/ (hosting option B; patches/README.md).

    scripts/check-patches.py [--repo DIR] [--blocklist FILE]

Each folder in patches/ is one fork's series, as scripts/export-fork-patches.sh writes it, plus the
upstream LICENSE. Checks, per folder: a known fork with its licence (KNOWN); exactly the expected files;
SHA256SUMS matches; `series` lists every patch once, in order; BASE names two full commits and the
patch count; README.txt names the upstream URL, the base commit and the fork's licence; LICENSE is that
licence's text; each patch is a format-patch file with the zero commit id, from a GitHub noreply author;
no home path, no other e-mail address and no private blocklist pattern in a patch's header or added
lines. An empty patches/ (only README.md) passes. Exit 0 ok, 1 problems (listed), 2 usage.
"""
import argparse
import hashlib
import re
import subprocess
import sys
from pathlib import Path

KNOWN = {
    "dxvk": {"license": "zlib", "upstream": "https://github.com/doitsujin/dxvk",
             "text": ("This software is provided 'as-is'", "Altered source versions must be plainly marked")},
    "vkd3d-proton": {"license": "LGPL-2.1-or-later", "upstream": "https://github.com/HansKristian-Work/vkd3d-proton",
                     "text": ("GNU LESSER GENERAL PUBLIC LICENSE", "Version 2.1")},
}
FIXED = {"series", "BASE", "README.txt", "SHA256SUMS", "LICENSE"}
PATCH = re.compile(r"\d{4}-[A-Za-z0-9._-]+\.patch")
ZERO_FROM = "From 0000000000000000000000000000000000000000 Mon Sep 17 00:00:00 2001"
NOREPLY = r"[0-9]+\+[A-Za-z0-9-]+@users\.noreply\.github\.com"
AUTHOR = re.compile(r"From: .* <(" + NOREPLY + r")>")
EMAIL = re.compile(r"[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}")
HOME = re.compile(r"/home/[A-Za-z0-9._-]+/|/Users/[A-Za-z0-9._-]+/|[A-Za-z]:\\{1,2}Users\\")
HEX40 = re.compile(r"[0-9a-f]{40}")


def blocklist(path):
    out = []
    if path and Path(path).is_file():
        for line in Path(path).read_text(encoding="utf-8", errors="replace").splitlines():
            if not line or line.startswith("#") or "\t" not in line:
                continue
            label, rx = line.split("\t", 1)
            if rx:
                out.append((label, re.compile(rx)))
    return out


def ours(lines):
    """(line number, text) of a patch's header and its added lines: the text we wrote. Context and removed
    lines are upstream's own, already public."""
    body = False
    for n, line in enumerate(lines, 1):
        if line.startswith("diff --git "):
            body = True
        if not body or (line.startswith("+") and not line.startswith("+++ ")):
            yield n, line


def check_patch(f, block):
    errs = []
    raw = f.read_bytes()
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError:
        return [f"{f.name}: not UTF-8 text"]
    lines = text.split("\n")
    if lines[0] != ZERO_FROM:
        errs.append(f"{f.name}: first line is not '{ZERO_FROM[:45]}…' (export with --zero-commit)")
    authors = [line for line in lines[:40] if line.startswith("From: ")]
    if len(authors) != 1 or not AUTHOR.fullmatch(authors[0]):
        errs.append(f"{f.name}: the author is not a GitHub noreply address")
    if "diff --git " not in text:
        errs.append(f"{f.name}: holds no diff")
    for n, line in ours(lines):
        if HOME.search(line):
            errs.append(f"{f.name}:{n}: home path")
        for m in EMAIL.finditer(line):
            if not re.fullmatch(NOREPLY, m.group(0)):
                errs.append(f"{f.name}:{n}: e-mail address")
        clean = re.sub(r"[A-Za-z0-9._-]+ <" + NOREPLY + ">", "", line)
        clean = re.sub(NOREPLY, "", clean)
        for label, rx in block:
            if rx.search(clean):
                errs.append(f"{f.name}:{n}: blocklist {label}")
    return errs


def check_series(d, block):
    errs = []
    name = d.name
    if name not in KNOWN:
        return [f"{name}/: not a known fork ({', '.join(KNOWN)}); add it to KNOWN in scripts/check-patches.py with its licence"]
    k = KNOWN[name]
    files = {p.name for p in d.iterdir()}
    for p in d.iterdir():
        if p.is_symlink() or not p.is_file():
            errs.append(f"{name}/{p.name}: not a regular file")
    for want in sorted(FIXED - files):
        errs.append(f"{name}/{want}: missing")
    patches = sorted(f for f in files if PATCH.fullmatch(f))
    for extra in sorted(files - FIXED - set(patches)):
        errs.append(f"{name}/{extra}: not part of a series")
    if errs:
        return errs
    series = [s for s in (d / "series").read_text(encoding="utf-8").split("\n") if s]
    if series != patches or len(set(series)) != len(series):
        errs.append(f"{name}/series: does not list each patch once, in order")
    base = (d / "BASE").read_text(encoding="utf-8").split("\n")
    fields = dict(line.split(" ", 1) for line in base if " " in line)
    if not (HEX40.fullmatch(fields.get("base", "")) and HEX40.fullmatch(fields.get("head", ""))):
        errs.append(f"{name}/BASE: needs 'base <full commit>' and 'head <full commit>'")
    if fields.get("commits") != str(len(patches)):
        errs.append(f"{name}/BASE: 'commits {fields.get('commits')}' but {len(patches)} patches")
    readme = (d / "README.txt").read_text(encoding="utf-8")
    if f"upstream commit {fields.get('base', '?')} of {k['upstream']}." not in readme:
        errs.append(f"{name}/README.txt: does not name the base commit of {k['upstream']}")
    if f"Licence of the patches: {k['license']} " not in readme:
        errs.append(f"{name}/README.txt: does not say 'Licence of the patches: {k['license']}'")
    lic = (d / "LICENSE").read_text(encoding="utf-8", errors="replace")
    if not all(s in lic for s in k["text"]):
        errs.append(f"{name}/LICENSE: is not the {k['license']} text")
    sums = {}
    for line in (d / "SHA256SUMS").read_text(encoding="utf-8").split("\n"):
        if line:
            m = re.fullmatch(r"([0-9a-f]{64}) [ *](.+)", line)
            if not m:
                errs.append(f"{name}/SHA256SUMS: bad line")
                continue
            sums[m.group(2)] = m.group(1)
    for f in patches + ["series", "BASE", "README.txt"]:
        if f not in sums:
            errs.append(f"{name}/SHA256SUMS: no sum for {f}")
    for f, h in sums.items():
        if f not in files or "/" in f:
            errs.append(f"{name}/SHA256SUMS: names {f}, which is not in the folder")
        elif hashlib.sha256((d / f).read_bytes()).hexdigest() != h:
            errs.append(f"{name}/{f}: SHA-256 does not match SHA256SUMS")
    for p in patches:
        errs += [f"{name}/{e}" for e in check_patch(d / p, block)]
    return errs


def main(argv=None):
    root = Path(__file__).resolve().parent.parent
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--repo", default=str(root))
    ap.add_argument("--blocklist", default="", help="LABEL<TAB>REGEX lines (default: .git/info/scan-blocklist)")
    a = ap.parse_args(argv)
    repo = Path(a.repo)
    bl = a.blocklist
    if not bl:
        r = subprocess.run(["git", "-C", str(repo), "rev-parse", "--path-format=absolute", "--git-common-dir"],
                           capture_output=True, text=True)
        bl = str(Path(r.stdout.strip()) / "info" / "scan-blocklist") if r.returncode == 0 else ""
    if a.blocklist and not Path(a.blocklist).is_file():
        print(f"check-patches: cannot read {a.blocklist}")
        return 2
    block = blocklist(bl)
    top = repo / "patches"
    if not top.is_dir():
        print("check-patches: no patches/ folder")
        return 1
    errs, n = [], 0
    for p in sorted(top.iterdir()):
        if p.name == "README.md":
            continue
        if not p.is_dir() or p.is_symlink():
            errs.append(f"{p.name}: only README.md and series folders belong in patches/")
            continue
        n += 1
        errs += check_series(p, block)
    if not (top / "README.md").is_file():
        errs.append("README.md: missing (the convention)")
    for e in errs[:50]:
        print(f"patches/{e}")
    if errs:
        print(f"check-patches: {len(errs)} problems in {n} series")
        return 1
    print(f"check-patches: {n} series OK" if n else "check-patches: no series yet (patches/README.md only)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
