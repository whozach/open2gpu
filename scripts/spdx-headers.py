#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Open2GPU: every tracked code file carries an SPDX licence tag (MIT for our own code).

    scripts/spdx-headers.py            # check: list code files without a tag, exit 1 if any
    scripts/spdx-headers.py --fix      # add "SPDX-License-Identifier: MIT" to those files
    scripts/spdx-headers.py --repo DIR # another checkout (default: the one this script is in)

A code file is a tracked source, script or build file (see CODE_SUFFIXES, CODE_NAMES, or a "#!" first
line). It has a tag when "SPDX-License-Identifier:" is in its first HEAD_LINES lines. Files under
NOT_OURS (patch series for upstream projects, vendored code) keep their own licence and are never
touched. --fix inserts one comment line at the top, after a "#!" line and a Python coding line; for
GLSL that is before "#version", which the language allows. Line ends (LF or CRLF) are kept.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

TAG = "SPDX-License-Identifier:"
LICENSE = "MIT"
HEAD_LINES = 40
HASH = "#"
SLASH = "//"
BLOCK = "/*"
CODE_SUFFIXES = {
    ".py": HASH, ".sh": HASH, ".cmake": HASH, ".yml": HASH, ".yaml": HASH, ".toml": HASH,
    ".c": SLASH, ".cc": SLASH, ".cpp": SLASH, ".h": SLASH, ".hpp": SLASH, ".qml": SLASH, ".js": SLASH,
    ".comp": SLASH, ".vert": SLASH, ".frag": SLASH, ".glsl": SLASH,
    ".map": BLOCK,
}
CODE_NAMES = {"CMakeLists.txt": HASH, "PKGBUILD": HASH, "qmldir": HASH}
# Paths (prefixes) whose files are not our MIT code: patch series keep the licence of the files they
# change (patches/README.md); vendored code keeps its own.
NOT_OURS = ("patches/", "third_party/", "vendor/")
CODING = re.compile(r"^[ \t\f]*#.*coding[:=]")


def tracked(repo):
    out = subprocess.run(["git", "-C", str(repo), "ls-files", "-z"], capture_output=True, check=True).stdout
    return [p for p in out.decode("utf-8", "surrogateescape").split("\0") if p]


def style(repo, rel):
    """The comment style of a code file, or None when it is not code."""
    if rel.startswith(NOT_OURS):
        return None
    p = Path(rel)
    if p.name in CODE_NAMES:
        return CODE_NAMES[p.name]
    if p.suffix in CODE_SUFFIXES:
        return CODE_SUFFIXES[p.suffix]
    if p.suffix == "":
        try:
            with open(Path(repo) / rel, "rb") as f:
                if f.read(2) == b"#!":
                    return HASH
        except OSError:
            pass
    return None


def has_tag(data):
    return TAG.encode() in b"\n".join(data.split(b"\n")[:HEAD_LINES])


def add_tag(data, kind):
    """`data` (bytes) with a tag line added at the top."""
    nl = b"\r\n" if b"\r\n" in data.split(b"\n", 1)[0] + b"\n" else b"\n"
    text = {HASH: f"# {TAG} {LICENSE}", SLASH: f"// {TAG} {LICENSE}", BLOCK: f"/* {TAG} {LICENSE} */"}[kind]
    line = text.encode() + nl
    lines = data.splitlines(keepends=True)
    at = 0
    if lines and lines[0].startswith(b"#!"):
        at = 1
        if len(lines) > 1 and CODING.match(lines[1].decode("utf-8", "replace")):
            at = 2
    elif lines and CODING.match(lines[0].decode("utf-8", "replace")):
        at = 1
    if at and not lines[at - 1].endswith((b"\n", b"\r")):
        lines[at - 1] += nl
    return b"".join(lines[:at]) + line + b"".join(lines[at:])


def missing(repo):
    """[(path, style)] of tracked code files without a tag."""
    out = []
    for rel in tracked(repo):
        kind = style(repo, rel)
        if kind is None:
            continue
        f = Path(repo) / rel
        if f.is_symlink() or not f.is_file():
            continue
        if not has_tag(f.read_bytes()):
            out.append((rel, kind))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fix", action="store_true", help="add the tag to every code file without one")
    ap.add_argument("--repo", default=str(Path(__file__).resolve().parent.parent))
    a = ap.parse_args(argv)
    repo = Path(a.repo)
    todo = missing(repo)
    if a.fix:
        for rel, kind in todo:
            f = repo / rel
            f.write_bytes(add_tag(f.read_bytes(), kind))
        print(f"spdx-headers: added the tag to {len(todo)} files")
        todo = missing(repo)
    for rel, _ in todo:
        print(f"no SPDX tag: {rel}")
    n = sum(1 for rel in tracked(repo) if style(repo, rel))
    if todo:
        print(f"spdx-headers: {len(todo)} of {n} code files have no SPDX tag (fix: scripts/spdx-headers.py --fix)")
        return 1
    print(f"spdx-headers: all {n} code files have an SPDX tag")
    return 0


if __name__ == "__main__":
    sys.exit(main())
