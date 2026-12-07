#!/usr/bin/env python3
"""Tests for scripts/release-check.sh (CPU only, about 10 s): a clean clone passes the clone, tarball
and leaks steps; a clone with planted private strings fails the leaks step and names each one; a
private blocklist entry is found; GPU_STOP does not stop CPU-only steps; bad options exit 2.

Planted strings are built from parts so that this file itself holds none of them.
Usage: python3 tools/ci/test_release_check.py
SPDX-License-Identifier: MIT
"""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
SCRIPT = ROOT / "scripts" / "release-check.sh"
LIGHT = "clone,tarball,leaks"


def sh(*args, cwd=None, env=None):
    return subprocess.run(list(args), cwd=cwd, env=env, capture_output=True, text=True, timeout=300)


class ReleaseCheck(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="o2g-rc-test-")
        self.t = Path(self.tmp.name)
        self.repo = self.t / "repo"
        r = sh("git", "clone", "-q", "--no-hardlinks", str(ROOT), str(self.repo))
        self.assertEqual(r.returncode, 0, r.stderr)
        # the script under test, as it is now (it may not be committed yet)
        (self.repo / "scripts").mkdir(exist_ok=True)
        (self.repo / "scripts" / "release-check.sh").write_text(SCRIPT.read_text())
        name = "o2g-rc-" + "tester"        # the leak check looks for the git user name: not in this file
        noreply = "0+" + name + chr(64) + "users.noreply.github.com"
        for k, v in (("user.name", name), ("user.email", noreply)):
            sh("git", "config", k, v, cwd=self.repo)
        self.commit("release-check under test")
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("O2G_")}

    def tearDown(self):
        self.tmp.cleanup()

    def commit(self, msg):
        sh("git", "add", "-A", cwd=self.repo)
        r = sh("git", "commit", "-q", "--allow-empty", "-m", msg, cwd=self.repo)
        self.assertEqual(r.returncode, 0, r.stderr)

    def check(self, out, steps=LIGHT, env=None):
        return sh("bash", str(self.repo / "scripts" / "release-check.sh"), "--repo", str(self.repo),
                  "--steps", steps, "--out", str(self.t / out), env=env or self.env)

    def test_clean_clone_passes(self):
        r = self.check("clean")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        for step in LIGHT.split(","):
            self.assertRegex(r.stdout, rf"(?m)^{step} +PASS")
        tars = list((self.t / "clean").glob("open2gpu-*.tar.gz"))
        self.assertEqual(len(tars), 1)
        self.assertIn("release-check: PASS", r.stdout)

    def test_planted_leaks_fail(self):
        home = "/home/" + "tess-user/games/save.dat"
        mail = "tess" + chr(64) + "example.org"
        legal = "pat" + "ent in" + "fringement claim"
        (self.repo / "docs" / "planted.md").write_text(
            f"Saved at {home}.\nWrite to {mail}.\nA {legal}.\nBuilt by zorb" + "lax.\n")
        self.commit("planted")
        info = Path(sh("git", "rev-parse", "--path-format=absolute", "--git-common-dir",
                       cwd=self.repo).stdout.strip()) / "info"
        info.mkdir(exist_ok=True)
        (info / "scan-blocklist").write_text("Made-up name\tzorb" + "lax\n")
        r = self.check("leaky")
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r"(?m)^leaks +FAIL")
        self.assertRegex(r.stdout, r"(?m)^tarball +PASS")
        log = (self.t / "leaky" / "logs" / "leaks.log").read_text()
        for label in ("home path", "e-mail address", "patent or legal wording", "blocklist: Made-up name"):
            self.assertIn(f"LEAK {label}:", log)
        self.assertEqual(log.count("docs/planted.md"), 4, log)
        self.assertIn("release-check: FAIL", r.stdout)

    def test_gpu_stop_does_not_stop_cpu_steps(self):
        stop = self.t / "GPU_STOP"
        stop.write_text("test\n")
        r = self.check("stop", steps="clone", env=dict(self.env, O2G_GPU_STOP_FILE=str(stop)))
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("every selected step is CPU only", r.stdout)

    def test_bad_options(self):
        self.assertEqual(self.check("x", steps="clone,nope").returncode, 2)
        r = sh("bash", str(SCRIPT), "--repo", str(self.repo), "--ref", "no-such-ref", "--out", str(self.t / "y"))
        self.assertEqual(r.returncode, 2)


if __name__ == "__main__":
    unittest.main()
