#!/usr/bin/env python3
"""Tests for scripts/spdx-headers.py (CPU only, a second or two): this repo has no code file without an
SPDX tag; on a synthetic repository the check finds each kind of code file, --fix adds the right comment
in the right place (after "#!" and a coding line, before GLSL's #version, a block comment for a linker
map), keeps CRLF line ends, leaves data files and patches/ alone, and a second --fix changes nothing.
Usage: python3 tools/ci/test_spdx_headers.py
SPDX-License-Identifier: MIT
"""
import importlib.util
import py_compile
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
SCRIPT = ROOT / "scripts" / "spdx-headers.py"
spec = importlib.util.spec_from_file_location("spdx_headers", SCRIPT)
spdx = importlib.util.module_from_spec(spec)
spec.loader.exec_module(spdx)

FILES = {
    "a/tool.py": b'#!/usr/bin/env python3\n# -*- coding: utf-8 -*-\n"""Doc."""\nprint(1)\n',
    "a/mod.py": b'"""Module doc."""\nX = 1\n',
    "a/run.sh": b"#!/bin/sh\necho hi\n",
    "a/launcher": b"#!/usr/bin/env python3\nprint(2)\n",
    "a/notes": b"plain text without a shebang\n",
    "a/x.cpp": b"#include <cstdio>\nint main() { return 0; }\n",
    "a/x.h": b"#pragma once\n",
    "a/Page.qml": b"import QtQuick\nItem {}\n",
    "a/qmldir": b"singleton Theme 1.0 Theme.qml\n",
    "a/s.comp": b"#version 450\nvoid main() {}\n",
    "a/exports.map": b"{\n  global: f;\n  local: *;\n};\n",
    "a/CMakeLists.txt": b"project(x)\n",
    "a/crlf.py": b"X = 1\r\nY = 2\r\n",
    "a/tagged.py": b'"""Doc.\nSPDX-License-Identifier: MIT\n"""\n',
    "a/data.txt": b"1,2,3\n",
    "a/README.md": b"# readme\n",
    "patches/dxvk/0001-x.patch": b"From 0000 Mon Sep 17 00:00:00 2001\n",
    "patches/dxvk/apply.sh": b"#!/bin/sh\ngit am\n",
}


def git(repo, *args):
    return subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True, check=True).stdout


class SpdxHeaders(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="o2g-spdx-test-")
        self.repo = Path(self.tmp.name)
        git(self.repo, "init", "-q")
        for rel, data in FILES.items():
            f = self.repo / rel
            f.parent.mkdir(parents=True, exist_ok=True)
            f.write_bytes(data)
        (self.repo / "untracked.py").write_bytes(b"X = 1\n")
        git(self.repo, "add", *FILES)

    def tearDown(self):
        self.tmp.cleanup()

    def run_script(self, *args):
        return subprocess.run([sys.executable, str(SCRIPT), "--repo", str(self.repo), *args],
                              capture_output=True, text=True, timeout=60)

    def read(self, rel):
        return (self.repo / rel).read_bytes()

    def test_this_repo_is_complete(self):
        r = subprocess.run([sys.executable, str(SCRIPT), "--repo", str(ROOT)], capture_output=True, text=True,
                           timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("all", r.stdout)

    def test_check_lists_each_code_file(self):
        r = self.run_script()
        self.assertEqual(r.returncode, 1)
        listed = {line.split(": ", 1)[1] for line in r.stdout.splitlines() if line.startswith("no SPDX tag: ")}
        want = {"a/tool.py", "a/mod.py", "a/run.sh", "a/launcher", "a/x.cpp", "a/x.h", "a/Page.qml", "a/qmldir",
                "a/s.comp", "a/exports.map", "a/CMakeLists.txt", "a/crlf.py"}
        self.assertEqual(listed, want)          # not: tagged, data, docs, patches/, untracked files

    def test_fix(self):
        r = self.run_script("--fix")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("added the tag to 12 files", r.stdout)
        tag = b"SPDX-License-Identifier: MIT"
        self.assertEqual(self.read("a/tool.py").split(b"\n")[:3],
                         [b"#!/usr/bin/env python3", b"# -*- coding: utf-8 -*-", b"# " + tag])
        self.assertEqual(self.read("a/run.sh"), b"#!/bin/sh\n# " + tag + b"\necho hi\n")
        self.assertEqual(self.read("a/launcher").split(b"\n")[1], b"# " + tag)
        self.assertEqual(self.read("a/mod.py"), b"# " + tag + b'\n"""Module doc."""\nX = 1\n')
        self.assertTrue(self.read("a/x.cpp").startswith(b"// " + tag + b"\n#include"))
        self.assertTrue(self.read("a/Page.qml").startswith(b"// " + tag + b"\nimport QtQuick"))
        self.assertTrue(self.read("a/qmldir").startswith(b"# " + tag + b"\nsingleton"))
        self.assertTrue(self.read("a/s.comp").startswith(b"// " + tag + b"\n#version 450"))
        self.assertTrue(self.read("a/exports.map").startswith(b"/* " + tag + b" */\n{"))
        self.assertEqual(self.read("a/crlf.py"), b"# " + tag + b"\r\nX = 1\r\nY = 2\r\n")
        for rel in ("a/notes", "a/data.txt", "a/README.md", "a/tagged.py", "patches/dxvk/0001-x.patch",
                    "patches/dxvk/apply.sh"):
            self.assertEqual(self.read(rel), FILES[rel], rel)
        self.assertEqual(self.read("untracked.py"), b"X = 1\n")
        for rel in ("a/tool.py", "a/mod.py", "a/crlf.py"):
            py_compile.compile(str(self.repo / rel), cfile=str(self.repo / "x.pyc"), doraise=True)
        # the module docstring is still the docstring
        ns = {}
        exec(compile(self.read("a/mod.py"), "mod.py", "exec"), ns)
        self.assertEqual(ns["__doc__"], "Module doc.")
        # a second run changes nothing
        before = {rel: self.read(rel) for rel in FILES}
        r = self.run_script("--fix")
        self.assertIn("added the tag to 0 files", r.stdout)
        self.assertEqual({rel: self.read(rel) for rel in FILES}, before)
        self.assertEqual(self.run_script().returncode, 0)

    def test_add_tag_without_final_newline(self):
        self.assertEqual(spdx.add_tag(b"#!/bin/sh", spdx.HASH), b"#!/bin/sh\n# SPDX-License-Identifier: MIT\n")
        self.assertEqual(spdx.add_tag(b"", spdx.SLASH), b"// SPDX-License-Identifier: MIT\n")

    def test_tag_far_down_does_not_count(self):
        self.assertFalse(spdx.has_tag(b"\n" * spdx.HEAD_LINES + b"# SPDX-License-Identifier: MIT\n"))
        self.assertTrue(spdx.has_tag(b"\n" * (spdx.HEAD_LINES - 1) + b"# SPDX-License-Identifier: MIT\n"))


if __name__ == "__main__":
    unittest.main()
