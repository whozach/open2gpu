#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Windows app packaging, dry run: what a one-folder Windows build of the app would hold, without building it.

    tools/app/packaging/windows-dryrun.py --out <new folder outside the repository> [--commit <id>]

Nothing is built, downloaded or published: no Python, PySide6, PyInstaller, Nuitka or Inno Setup is run or fetched,
and no .exe, .dll or installer is made. It lists this repository's files that the build would copy, checks them, and
writes into --out:
  MANIFEST.json  every file (its place in the build, size, SHA-256, licence), the parts that would come from outside
                 (Python, Qt for Python, the freezer, the installer; their licences as their projects state them,
                 marked unverified until checked on the exact versions), "built": false, "published": false
  FILES.txt      the file list, one per line (place in the build <- place in the repository)
  SHA256SUMS     the hashes of those files, in sha256sum's format
  LICENSES.md    which licence texts and notices a real build would have to carry
Checks (any failing: exit 1, nothing written): LICENSE, NOTICE and THIRD-PARTY.md are there; every code file says
SPDX-License-Identifier: MIT; no file is binary, a link or larger than 1 MiB; no file holds a home path or an e-mail
address. Exit 2: wrong use (no --out, --out inside the repository or not empty).
The plan this follows is docs/app-windows.md section 3 (one-folder build, then an installer); D3 (whether any binary
is released, and where) is still open, so this stays a dry run.
"""
import argparse
import datetime
import hashlib
import json
import os
import re
import stat
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent.parent
TOP = "Open2GPU"                                   # the build's folder
MAX_BYTES = 1 << 20
CODE = (".py", ".qml")
# (repository folder or file, place in the build, file suffixes taken; None = the single file)
SOURCES = (
    ("tools/app/o2gapp", "app/o2gapp", (".py",)),
    ("tools/app/qml", "app/qml", (".qml",)),
    ("tools/app/qml/qmldir", "app/qml/qmldir", None),
    ("tools/app/packaging/open2gpu.svg", "app/packaging/open2gpu.svg", None),
    ("tools/bench/o2gbench", "bench/o2gbench", (".py",)),
    ("LICENSE", "licenses/LICENSE", None),
    ("NOTICE", "licenses/NOTICE", None),
    ("THIRD-PARTY.md", "licenses/THIRD-PARTY.md", None),
)
REQUIRED = ("LICENSE", "NOTICE", "THIRD-PARTY.md")
LICENCE_OF = {"LICENSE": "MIT (the licence text)", "NOTICE": "notice", "THIRD-PARTY.md": "notice",
              "tools/app/packaging/open2gpu.svg": "MIT (made for this project, THIRD-PARTY.md 'Project artwork')"}
# what a real build would add from outside this repository (not fetched here; licences as the projects state them)
OUTSIDE = (
    {"part": "Python runtime (python.org embeddable package, or the one the freezer bundles)", "licence": "PSF-2.0",
     "carry": "Python's LICENSE text", "verified": False},
    {"part": "Microsoft C runtime that Python's Windows build ships (vcruntime140*.dll)",
     "licence": "Microsoft redistributable terms", "carry": "as those terms ask", "verified": False},
    {"part": "PySide6 and the Qt libraries it loads (QtCore, QtGui, QtQml, QtQuick, Quick Controls Basic, "
             "QtQuick.Dialogs, QtNetwork)", "licence": "LGPL-3.0-only (or GPL, or a commercial licence)",
     "carry": "the LGPL-3.0 text, a written offer for the exact Qt and PySide6 source, Qt as separate replaceable "
              "DLLs, a note that the app uses Qt; each module checked to be under the LGPL",
     "verified": False},
    {"part": "Qt's own third-party notices (the libraries Qt itself bundles)", "licence": "as Qt lists them",
     "carry": "those notices; to check on the exact Qt version at build time", "verified": False},
    {"part": "PySide6 and shiboken notices", "licence": "as PySide6 and shiboken list them",
     "carry": "those notices; to check on the exact PySide6 version at build time", "verified": False},
    {"part": "Python's bundled notices (the libraries the Python runtime bundles)", "licence": "as Python lists them",
     "carry": "those notices; to check on the exact Python version at build time", "verified": False},
    {"part": "the freezer's start program (PyInstaller bootloader, or Nuitka's runtime)",
     "licence": "PyInstaller: GPL-2.0-or-later with its bootloader exception; Nuitka: Apache-2.0",
     "carry": "that licence text", "verified": False},
    {"part": "the installer (Inno Setup)", "licence": "Inno Setup's own licence",
     "carry": "as its licence asks", "verified": False},
    {"part": "the app icon as .ico (made from open2gpu.svg at build time; not made here)",
     "licence": "MIT (project artwork)", "carry": "nothing extra", "verified": True},
)
HOME_RX = re.compile(r"/home/[a-z_][a-z0-9_-]*/|[A-Za-z]:\\Users\\[^\\\s]+\\")
MAIL_RX = re.compile(r"[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}")
SPDX = "SPDX-License-Identifier: MIT"


def collect(repo):
    """[(repository path, build path)] in a fixed order; __pycache__ and anything not tracked by name is left out."""
    out = []
    for src, dest, suffixes in SOURCES:
        p = repo / src
        if suffixes is None:
            out.append((src, f"{TOP}/{dest}"))
            continue
        for f in sorted(p.rglob("*")):
            if "__pycache__" in f.parts or f.suffix not in suffixes:
                continue
            rel = f.relative_to(p).as_posix()
            out.append((f"{src}/{rel}", f"{TOP}/{dest}/{rel}"))
    return out


def check(repo, files):
    """Problems as strings ([] = fine) and the file records."""
    problems, recs = [], []
    for name in REQUIRED:
        if not (repo / name).is_file():
            problems.append(f"{name}: missing (a build must carry it)")
    for src, dest in files:
        p = repo / src
        try:
            st = os.lstat(p)
        except OSError:
            problems.append(f"{src}: missing")
            continue
        if not stat.S_ISREG(st.st_mode):
            problems.append(f"{src}: not a regular file (a link or a folder)")
            continue
        if st.st_size > MAX_BYTES:
            problems.append(f"{src}: larger than {MAX_BYTES} bytes")
            continue
        data = p.read_bytes()
        if b"\0" in data:
            problems.append(f"{src}: binary (a build of this dry run holds text only)")
            continue
        text = data.decode("utf-8", "replace")
        if p.suffix in CODE and SPDX not in "\n".join(text.splitlines()[:40]):   # as scripts/spdx-headers.py
            problems.append(f"{src}: no '{SPDX}' in its first lines")
        if HOME_RX.search(text):
            problems.append(f"{src}: holds a home path")
        if MAIL_RX.search(text):
            problems.append(f"{src}: holds an e-mail address")
        lic = LICENCE_OF.get(src, "MIT" if p.suffix in CODE or src.endswith("qmldir") else "")
        if not lic:
            problems.append(f"{src}: no known licence")
        recs.append({"path": dest, "from": src, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(),
                     "licence": lic})
    return problems, recs


def commit_of(repo, given):
    if given:
        return given
    f = repo / "COMMIT"                       # a source tarball carries it (scripts/release-check.sh)
    if f.is_file():
        return f.read_text(encoding="utf-8").strip()[:64] or "unknown"
    try:
        return subprocess.run(["git", "-C", str(repo), "rev-parse", "HEAD"], capture_output=True, text=True,
                              timeout=20).stdout.strip() or "unknown"
    except (OSError, subprocess.SubprocessError):
        return "unknown"


def version_of(repo):
    m = re.search(r'^VERSION = "([^"]+)"', (repo / "tools/app/o2gapp/brand.py").read_text(encoding="utf-8"), re.M)
    return m.group(1) if m else "unknown"


def licences_md(recs, version, commit):
    own = sorted({r["licence"] for r in recs})
    lines = [f"# Open2GPU {version} for Windows: licences a build would carry (dry run, nothing built)", "",
             f"Source commit: {commit}. Not built, not published. D3 (whether a binary is released) is open.", "",
             "## This repository's files", "", "| Licence | Files |", "|---|---|"]
    lines += [f"| {lic} | {sum(1 for r in recs if r['licence'] == lic)} |" for lic in own]
    lines += ["", "In the build: `licenses/LICENSE`, `licenses/NOTICE`, `licenses/THIRD-PARTY.md`.", "",
              "## From outside this repository (not fetched; check on the exact versions before a build)", "",
              "| Part | Licence (as its project states it) | What the build must carry | Checked |", "|---|---|---|---|"]
    lines += [f"| {o['part']} | {o['licence']} | {o['carry']} | {'yes' if o['verified'] else 'no'} |" for o in OUTSIDE]
    lines += ["", "The full list for any binary release is docs/release-binaries.md."]
    return "\n".join(lines) + "\n"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--out", required=True, help="a new or empty folder outside the repository")
    ap.add_argument("--commit", default="", help="the source commit to record (default: COMMIT file or git HEAD)")
    ap.add_argument("--repo", default=str(REPO), help=argparse.SUPPRESS)       # tests point it at a copy
    a = ap.parse_args(argv)
    repo = Path(a.repo).resolve()
    out = Path(a.out).resolve()
    if out == repo or repo in out.parents:
        print(f"windows-dryrun: --out must be outside the repository ({repo})", file=sys.stderr)
        return 2
    if out.exists() and (not out.is_dir() or any(out.iterdir())):
        print(f"windows-dryrun: --out exists and is not an empty folder: {out}", file=sys.stderr)
        return 2
    files = collect(repo)
    problems, recs = check(repo, files)
    if problems:
        print("windows-dryrun: FAIL, nothing written", file=sys.stderr)
        for p in problems:
            print(f"  {p}", file=sys.stderr)
        return 1
    version, commit = version_of(repo), commit_of(repo, a.commit)
    out.mkdir(parents=True, exist_ok=True)
    manifest = {"name": "Open2GPU", "version": version, "commit": commit, "platform": "windows",
                "layout": "one-folder build, then an installer (docs/app-windows.md section 3)",
                "built": False, "published": False,
                "generated": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
                "files": recs, "outside": list(OUTSIDE)}
    (out / "MANIFEST.json").write_text(json.dumps(manifest, indent=1) + "\n", encoding="utf-8")
    (out / "FILES.txt").write_text("".join(f"{r['path']} <- {r['from']}\n" for r in recs), encoding="utf-8")
    (out / "SHA256SUMS").write_text("".join(f"{r['sha256']}  {r['path']}\n" for r in recs), encoding="utf-8")
    (out / "LICENSES.md").write_text(licences_md(recs, version, commit), encoding="utf-8")
    print(f"windows-dryrun: OK, {len(recs)} files, {sum(r['bytes'] for r in recs)} bytes; nothing built; "
          f"written to {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
