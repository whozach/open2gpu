#!/usr/bin/env python3
"""Tests for scripts/check-patches.py (CPU only, a few seconds): this repo's patches/ passes; a series made
by scripts/export-fork-patches.sh from a synthetic fork (with the upstream LICENSE) passes; each broken
variant fails with its reason: a changed patch, a missing or extra file, a wrong series or BASE, the wrong
licence, an author that is not a noreply address, a home path, an e-mail address or a blocklist pattern
in an added line (with SHA256SUMS written again, so only the content check can catch it), a fork that is
not known. Upstream's own context lines may hold anything.

Planted strings are built from parts so that this file itself holds none of them.
Usage: python3 tools/ci/test_check_patches.py
SPDX-License-Identifier: MIT
"""
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
CHECK = ROOT / "scripts" / "check-patches.py"
EXPORT = ROOT / "scripts" / "export-fork-patches.sh"
AT = chr(64)
NOREPLY = "0+o2g-tester" + AT + "users.noreply.github.com"
ZLIB = ("This software is provided 'as-is', without any express or implied warranty.\n"
        "3. Altered source versions must be plainly marked as such.\n")
UP = "https://github.com/doitsujin/dxvk"


def run(*args, cwd=None, env=None):
    return subprocess.run([str(a) for a in args], cwd=cwd, env=env, capture_output=True, text=True, timeout=120)


class CheckPatches(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="o2g-patches-test-")
        t = Path(cls.tmp.name)
        cls.env = {k: v for k, v in os.environ.items() if not k.startswith(("GIT_", "O2G_"))}
        cls.env.update(GIT_CONFIG_NOSYSTEM="1", HOME=str(t / "home"))
        (t / "home").mkdir()
        fork = cls.fork = t / "fork"
        fork.mkdir()
        g = lambda *a: run("git", "-C", fork, *a, env=cls.env)       # noqa: E731
        g("init", "-q", "-b", "main")
        g("config", "user.name", "o2g-tester")
        g("config", "user.email", NOREPLY)
        (fork / "LICENSE").write_text(ZLIB)
        # upstream text may hold anything (context lines are not ours)
        (fork / "src.cpp").write_text("// upstream: mail " + "dev" + AT + "upstream.example\nint a = 1;\nint b = 2;\n")
        g("add", "-A")
        g("commit", "-q", "-m", "upstream")
        cls.base = g("rev-parse", "HEAD").stdout.strip()
        (fork / "src.cpp").write_text("// upstream: mail " + "dev" + AT + "upstream.example\nint a = 1;\n"
                                      "int o2g = 3;  // Open2GPU\nint b = 2;\n")
        g("commit", "-q", "-am", "o2g: add a counter")
        (fork / "o2g_new.cpp").write_text("// Same licence as the rest of the project.\nint o2g_new() { return 1; }\n")
        g("add", "-A")
        g("commit", "-q", "-m", "o2g: new file")
        cls.series = t / "series-dxvk"
        r = run("bash", EXPORT, "--repo", fork, "--base", cls.base, "--out", cls.series, "--upstream", UP,
                "--license", "zlib", "--blocklist", "/dev/null", env=cls.env)
        assert r.returncode == 0, r.stdout + r.stderr
        (cls.series / "LICENSE").write_text(ZLIB)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def setUp(self):
        self.t = Path(tempfile.mkdtemp(prefix="repo-", dir=self.tmp.name))
        (self.t / "patches").mkdir()
        (self.t / "patches" / "README.md").write_text("convention\n")
        self.d = self.t / "patches" / "dxvk"
        shutil.copytree(self.series, self.d)
        self.block = self.t / "blocklist"
        self.block.write_text("Made-up name\tzorb" + "lax\n")

    def check(self):
        return run(sys.executable, CHECK, "--repo", self.t, "--blocklist", self.block)

    def assertFails(self, want):
        r = self.check()
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn(want, r.stdout)

    def resum(self):
        names = [n for n in (self.d / "series").read_text().split()] + ["series", "BASE", "README.txt"]
        (self.d / "SHA256SUMS").write_text("".join(
            f"{hashlib.sha256((self.d / n).read_bytes()).hexdigest()}  {n}\n" for n in names))

    def patch(self, i=0):
        return self.d / (self.d / "series").read_text().split()[i]

    def edit_added_line(self, text):
        p = self.patch(0)
        p.write_text(p.read_text().replace("+int o2g = 3;  // Open2GPU", "+int o2g = 3;  // " + text))
        self.resum()

    def test_this_repo(self):
        r = run(sys.executable, CHECK, "--repo", ROOT)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_good_series(self):
        r = self.check()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("1 series OK", r.stdout)

    def test_only_readme(self):
        shutil.rmtree(self.d)
        r = self.check()
        self.assertEqual(r.returncode, 0, r.stdout)
        self.assertIn("no series yet", r.stdout)

    def test_changed_patch(self):
        p = self.patch(1)
        p.write_text(p.read_text().replace("return 1", "return 2"))
        self.assertFails("SHA-256 does not match")

    def test_missing_and_extra_files(self):
        (self.d / "LICENSE").unlink()
        (self.d / "notes.txt").write_text("x\n")
        r = self.check()
        self.assertIn("LICENSE: missing", r.stdout)
        self.assertIn("notes.txt: not part of a series", r.stdout)

    def test_series_and_base(self):
        s = (self.d / "series").read_text().split()
        (self.d / "series").write_text("\n".join(reversed(s)) + "\n")
        b = self.d / "BASE"
        b.write_text(b.read_text().replace("commits 2", "commits 3"))
        self.resum()
        r = self.check()
        self.assertIn("does not list each patch once, in order", r.stdout)
        self.assertIn("'commits 3' but 2 patches", r.stdout)

    def test_licence(self):
        (self.d / "LICENSE").write_text("GNU LESSER GENERAL PUBLIC LICENSE\nVersion 2.1\n")
        self.assertFails("LICENSE: is not the zlib text")
        r = self.d / "README.txt"
        r.write_text(r.read_text().replace("Licence of the patches: zlib", "Licence of the patches: MIT"))
        self.resum()
        self.assertFails("does not say 'Licence of the patches: zlib'")

    def test_unknown_fork(self):
        self.d.rename(self.t / "patches" / "otherfork")
        self.assertFails("otherfork/: not a known fork")

    def test_author_not_noreply(self):
        p = self.patch(0)
        p.write_text(p.read_text().replace(NOREPLY, "someone" + AT + "example.org"))
        self.resum()
        self.assertFails("the author is not a GitHub noreply address")

    def test_private_data_in_added_lines(self):
        for text, want in (("/home/" + "tess/x", "home path"), ("tess" + AT + "example.org", "e-mail address"),
                           ("zorb" + "lax", "blocklist Made-up name")):
            with self.subTest(want=want):
                shutil.rmtree(self.d)
                shutil.copytree(self.series, self.d)
                self.edit_added_line(text)
                self.assertFails(want)

    def test_upstream_context_is_not_ours(self):
        p = self.patch(0)
        self.assertIn(" // upstream: mail dev" + AT, p.read_text())     # context line with an address
        self.assertEqual(self.check().returncode, 0)

    def test_not_a_format_patch(self):
        p = self.patch(0)
        p.write_text(p.read_text().replace("From 0000000000000000000000000000000000000000", "From 1234567", 1))
        self.resum()
        self.assertFails("first line is not")


if __name__ == "__main__":
    unittest.main()
