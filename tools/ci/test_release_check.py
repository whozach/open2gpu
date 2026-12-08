#!/usr/bin/env python3
"""Tests for scripts/release-check.sh (CPU only, about 15 s): a clean clone passes the clone, licence,
tarball and leaks steps; the tarball holds COMMIT (the full hash), LICENSE, NOTICE, THIRD-PARTY.md and
README.md, leaves out the export-ignore paths, and SHA256SUMS matches it; the layer build's
source_commit.cmake reads COMMIT in the unpacked tarball; a missing notice file, a test-result folder
without its export-ignore rule, and a code file without an SPDX tag each fail their step; a clone with
planted private strings fails the leaks step and names each one; a private blocklist entry is found;
GPU_STOP does not stop CPU-only steps; bad options exit 2.

Planted strings are built from parts so that this file itself holds none of them.
Usage: python3 tools/ci/test_release_check.py
SPDX-License-Identifier: MIT
"""
import hashlib
import os
import subprocess
import tarfile
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
SCRIPT = ROOT / "scripts" / "release-check.sh"
LIGHT = "clone,licence,tarball,leaks"
# the files under test, as they are now (they may not be committed yet)
CURRENT = ("scripts/release-check.sh", ".gitattributes", "layer/cmake/source_commit.cmake",
           "scripts/spdx-headers.py", "scripts/check-patches.py")


def sh(*args, cwd=None, env=None):
    return subprocess.run(list(args), cwd=cwd, env=env, capture_output=True, text=True, timeout=300)


class ReleaseCheck(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="o2g-rc-test-")
        self.t = Path(self.tmp.name)
        self.repo = self.t / "repo"
        r = sh("git", "clone", "-q", "--no-hardlinks", str(ROOT), str(self.repo))
        self.assertEqual(r.returncode, 0, r.stderr)
        for rel in CURRENT:
            (self.repo / rel).parent.mkdir(parents=True, exist_ok=True)
            (self.repo / rel).write_bytes((ROOT / rel).read_bytes())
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
        sha = sh("git", "rev-parse", "HEAD", cwd=self.repo).stdout.strip()
        sums = (self.t / "clean" / "SHA256SUMS").read_text()
        self.assertEqual(sums, f"{hashlib.sha256(tars[0].read_bytes()).hexdigest()}  {tars[0].name}\n")
        with tarfile.open(tars[0]) as tf:
            names = tf.getnames()
            top = names[0].split("/")[0]
            self.assertEqual(tf.extractfile(f"{top}/COMMIT").read().decode(), sha + "\n")
            for f in ("LICENSE", "NOTICE", "THIRD-PARTY.md", "README.md", "patches/README.md"):
                self.assertIn(f"{top}/{f}", names)
            for gone in (".gitattributes", ".gitignore", ".github"):
                self.assertFalse([n for n in names if n == f"{top}/{gone}" or n.startswith(f"{top}/{gone}/")], gone)
            tf.extractall(self.t / "unpacked", filter="data")
        # the layer build of an unpacked tarball reads the commit from COMMIT
        src = self.t / "unpacked" / top
        out = self.t / "commit.h"
        r = sh("cmake", f"-DSRC={src}", f"-DOUT={out}", "-P", str(src / "layer/cmake/source_commit.cmake"))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn(f'#define O2G_SOURCE_COMMIT "{sha}"', out.read_text())
        (src / "COMMIT").write_text("not a hash\n")
        sh("cmake", f"-DSRC={src}", f"-DOUT={out}", "-P", str(src / "layer/cmake/source_commit.cmake"))
        self.assertIn('#define O2G_SOURCE_COMMIT "unknown"', out.read_text())

    def test_tarball_needs_the_notices_and_leaves_out_results(self):
        (self.repo / "tools" / "x" / "results").mkdir(parents=True)
        (self.repo / "tools" / "x" / "results" / "run1.csv").write_text("frame,ms\n1,16\n")
        sh("git", "add", "-f", "tools/x/results/run1.csv", cwd=self.repo)   # .gitignore keeps results/ out too
        self.commit("a results folder")
        r = self.check("ignored", steps="clone,tarball")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)          # export-ignore keeps it out
        (self.repo / ".gitattributes").unlink()
        (self.repo / "NOTICE").unlink()
        self.commit("no attributes, no notice")
        r = self.check("bad", steps="clone,tarball")
        self.assertEqual(r.returncode, 1, r.stdout)
        self.assertRegex(r.stdout, r"(?m)^tarball +FAIL")
        self.assertIn("missing from the tarball: NOTICE", r.stdout)
        (self.repo / "NOTICE").write_text("notice\n")
        self.commit("notice back")
        r = self.check("bad2", steps="clone,tarball")
        self.assertRegex(r.stdout, r"(?m)^tarball +FAIL")
        log = (self.t / "bad2" / "logs" / "tarball.log").read_text()  # stdout shows only the log's last lines
        self.assertIn("must not ship", log)
        for path in ("tools/x/results/run1.csv", ".github/workflows/", ".gitignore"):
            self.assertIn(path, log)

    def test_licence_step_finds_a_file_without_spdx(self):
        (self.repo / "tools" / "new_tool.py").write_text("print(1)\n")
        self.commit("untagged")
        r = self.check("spdx", steps="clone,licence")
        self.assertEqual(r.returncode, 1, r.stdout)
        self.assertRegex(r.stdout, r"(?m)^licence +FAIL")
        self.assertIn("tools/new_tool.py", (self.t / "spdx" / "logs" / "licence.log").read_text())

    def test_planted_leaks_fail(self):
        home = "/home/" + "tess-user/games/save.dat"
        mail = "tess" + chr(64) + "example.org"
        legal = "pat" + "ent in" + "fringement claim"
        (self.repo / "docs" / "planted.md").write_text(
            f"Saved at {home}.\nWrite to {mail}.\nA {legal}.\nBuilt by zorb" + "lax.\n")
        (self.repo / "SECURITY.md").write_text("Write to TODO" + "-SECURITY-CONTACT.\n")
        (self.repo / ".github").mkdir(exist_ok=True)
        (self.repo / ".github" / "config.yml").write_text("# TODO" + "(maintainer): a link\n")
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
        self.assertIn("LEAK placeholder in a public file:", log)
        self.assertIn("SECURITY.md:1:", log)
        self.assertIn(".github/config.yml:1:", log)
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
