#!/usr/bin/env python3
"""Tests for scripts/export-fork-patches.sh (CPU only, a few seconds), on synthetic repositories:
an "upstream" history by another identity and a "fork" branch on top of it by a GitHub noreply
identity. The series must hold only the fork's commits and rebuild the fork's tree exactly
(checked by the script and again here, independently); every refusal leaves nothing behind.

Identities, addresses and paths are built from parts so that this file itself holds none of them.
Usage: python3 tools/ci/test_export_fork_patches.py
SPDX-License-Identifier: MIT
"""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
SCRIPT = ROOT / "scripts" / "export-fork-patches.sh"
AT = chr(64)
UP_NAME, UP_MAIL = "Upstream Dev", "dev" + AT + "upstream.example"
FORK_NAME, FORK_MAIL = "o2g-tester", "0+o2g-tester" + AT + "users.noreply.github.com"
HOME_PATH = "/" + "home" + "/someone/"


class ExportForkPatches(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="o2g-patch-test-")
        self.t = Path(self.tmp.name)
        self.env = dict(os.environ, HOME=str(self.t), GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1",
                        TMPDIR=str(self.t), LC_ALL="C")
        for k in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE"):
            self.env.pop(k, None)
        self.repo = self.t / "fork"
        self.repo.mkdir()
        self.git("init", "-q", "-b", "main")
        # upstream history: three commits; one file holds an upstream address (context later)
        self.write("lib/core.c", "".join(f"int line{i};\n" for i in range(40)) + f"/* {UP_MAIL} */\n")
        self.write("README", "upstream\n")
        self.write("old.txt", "to be renamed\n" * 5)
        self.write("gone.txt", "to be deleted\n")
        self.commit("upstream 1", UP_NAME, UP_MAIL)
        self.write("lib/util.c", "int util;\n")
        self.commit("upstream 2", UP_NAME, UP_MAIL)
        self.write("lib/core.c", self.read("lib/core.c") + "int upstream_tail;\n")
        self.commit("upstream 3", UP_NAME, UP_MAIL)
        self.base = self.rev("HEAD")
        self.empty_blocklist = self.t / "blocklist-empty"
        self.empty_blocklist.write_text("")

    def tearDown(self):
        self.tmp.cleanup()

    # ---- helpers
    def git(self, *args, cwd=None, check=True):
        r = subprocess.run(["git", *args], cwd=cwd or self.repo, env=self.env, capture_output=True, text=True)
        if check and r.returncode:
            raise AssertionError(f"git {' '.join(args)}: {r.stderr}")
        return r.stdout.strip()

    def rev(self, ref, cwd=None):
        return self.git("rev-parse", ref, cwd=cwd)

    def write(self, rel, text, mode="w"):
        p = self.repo / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(text, bytes):
            p.write_bytes(text)
        else:
            with open(p, mode, newline="") as f:
                f.write(text)

    def read(self, rel):
        return (self.repo / rel).read_text()

    def commit(self, msg, name=FORK_NAME, mail=FORK_MAIL, committer=None):
        cname, cmail = committer or (name, mail)
        self.git("add", "-A")
        self.git("-c", f"user.name={cname}", "-c", f"user.email={cmail}", "commit", "-q",
                 f"--author={name} <{mail}>", "-m", msg)

    def fork_commits(self):
        # 1: change near the upstream address (context), new file, CRLF file, binary file
        self.write("lib/core.c", self.read("lib/core.c").replace("int line38;\n", "int line38; /* o2g */\n"))
        self.write("o2g/new.h", "#pragma once\nint o2g;\n")
        self.write("o2g/crlf.txt", "a\r\nb\r\n")
        self.write("o2g/blob.bin", bytes(range(256)) * 4)
        self.commit("o2g: first")
        # 2: rename, delete, mode change
        self.git("mv", "old.txt", "o2g/renamed.txt")
        self.git("rm", "-q", "gone.txt")
        self.write("o2g/run.sh", "#!/bin/sh\necho o2g\n")
        os.chmod(self.repo / "o2g/run.sh", 0o755)
        self.commit("o2g: second")
        # 3: plain edit
        self.write("README", "upstream\nOpen2GPU fork\n")
        self.commit("o2g: third")

    def export(self, out, *extra, blocklist=None, env=None):
        args = ["bash", str(SCRIPT), "--repo", str(self.repo), "--base", self.base, "--out", str(out),
                "--blocklist", str(blocklist or self.empty_blocklist), *extra]
        return subprocess.run(args, env=env or self.env, capture_output=True, text=True, timeout=120)

    def assert_refused(self, r, out, why):
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("REFUSED", r.stdout)
        self.assertIn(why, r.stdout)
        self.assertFalse(out.exists() and any(out.iterdir()), "refusal left files behind")

    # ---- tests
    def test_export_rebuilds_the_fork_exactly(self):
        self.fork_commits()
        head = self.rev("HEAD")
        out = self.t / "out"
        r = self.export(out, "--upstream", "https://example.invalid/upstream.git", "--license", "TEST-1.0")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("3 patches written", r.stdout)
        self.assertIn("apply check passed (tree " + self.rev("HEAD^{tree}"), r.stdout)

        series = (out / "series").read_text().split()
        self.assertEqual(len(series), 3)
        self.assertTrue(all(s.endswith(".patch") for s in series))
        self.assertEqual(sorted(p.name for p in out.iterdir()),
                         sorted(series + ["series", "BASE", "README.txt", "SHA256SUMS"]))
        self.assertEqual((out / "BASE").read_text(), f"base {self.base}\nhead {head}\ncommits 3\n")
        readme = (out / "README.txt").read_text()
        self.assertIn(self.base, readme)
        self.assertIn("https://example.invalid/upstream.git", readme)
        self.assertIn("TEST-1.0", readme)
        s = subprocess.run(["sha256sum", "-c", "--quiet", "SHA256SUMS"], cwd=out, capture_output=True, text=True)
        self.assertEqual(s.returncode, 0, s.stdout + s.stderr)

        # only our commits: no upstream subject or author header; upstream text only as context
        text = "".join((out / p).read_text(errors="replace") for p in series)
        self.assertNotIn("upstream 1", text)
        self.assertNotIn("From: " + UP_NAME, text)
        self.assertEqual(text.count("From: " + FORK_NAME), 3)
        self.assertNotIn("\n-- \n", text)          # no signature line (git version)
        self.assertIn(" " + f"/* {UP_MAIL} */", text)   # upstream address in context: allowed

        # independent check: a fresh clone at base plus git am gives head's tree
        c = self.t / "check"
        self.git("clone", "-q", str(self.repo), str(c), cwd=self.t)
        self.git("checkout", "-q", "--detach", self.base, cwd=c)
        self.git("-c", "user.name=x", "-c", "user.email=x" + AT + "x.invalid", "am", "-q", "--keep-cr",
                 *[str(out / p) for p in series], cwd=c)
        self.assertEqual(self.rev("HEAD^{tree}", cwd=c), self.rev(head + "^{tree}"))
        self.assertEqual(os.stat(c / "o2g/run.sh").st_mode & 0o111, 0o111)
        self.assertEqual((c / "o2g/crlf.txt").read_bytes(), b"a\r\nb\r\n")

    def test_head_option_and_existing_empty_folder(self):
        self.fork_commits()
        out = self.t / "empty"
        out.mkdir()
        r = self.export(out, "--head", "HEAD~1")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(len((out / "series").read_text().split()), 2)
        self.assertIn(f"head {self.rev('HEAD~1')}", (out / "BASE").read_text())

    def test_non_empty_or_file_output_is_usage_error(self):
        self.fork_commits()
        out = self.t / "full"
        out.mkdir()
        (out / "keep.txt").write_text("mine\n")
        r = self.export(out)
        self.assertEqual(r.returncode, 2, r.stdout)
        self.assertEqual([p.name for p in out.iterdir()], ["keep.txt"])
        f = self.t / "afile"
        f.write_text("x")
        self.assertEqual(self.export(f).returncode, 2)

    def test_foreign_author_refused(self):
        self.fork_commits()
        self.write("README", "upstream\nsomeone else\n")
        self.commit("not ours", UP_NAME, UP_MAIL)
        out = self.t / "out"
        self.assert_refused(self.export(out), out, "not by a GitHub noreply identity")

    def test_foreign_committer_refused(self):
        self.fork_commits()
        self.write("README", "upstream\nrebased by someone\n")
        self.commit("ours, committed elsewhere", committer=(UP_NAME, UP_MAIL))
        out = self.t / "out"
        self.assert_refused(self.export(out), out, "not by a GitHub noreply identity")

    def test_upstream_history_refused(self):
        # a base too far back puts upstream commits into the range
        self.fork_commits()
        out = self.t / "out"
        r = subprocess.run(["bash", str(SCRIPT), "--repo", str(self.repo), "--base", self.base + "~2", "--out",
                            str(out), "--blocklist", str(self.empty_blocklist)],
                           env=self.env, capture_output=True, text=True)
        self.assert_refused(r, out, "not by a GitHub noreply identity")

    def test_merge_refused(self):
        self.fork_commits()
        self.git("checkout", "-q", "-b", "side", self.base)
        self.write("side.txt", "side\n")
        self.commit("side")
        self.git("checkout", "-q", "main")
        self.git("-c", f"user.name={FORK_NAME}", "-c", f"user.email={FORK_MAIL}", "merge", "-q", "--no-ff",
                 "-m", "merge", "side")
        out = self.t / "out"
        self.assert_refused(self.export(out), out, "merge commits")

    def test_base_not_ancestor_and_empty_range(self):
        self.fork_commits()
        self.git("checkout", "-q", "-b", "other", self.base)
        self.write("x.txt", "x\n")
        self.commit("other")
        other = self.rev("HEAD")
        self.git("checkout", "-q", "main")
        out = self.t / "out"
        r = subprocess.run(["bash", str(SCRIPT), "--repo", str(self.repo), "--base", other, "--out", str(out),
                            "--blocklist", str(self.empty_blocklist)], env=self.env, capture_output=True, text=True)
        self.assert_refused(r, out, "not an ancestor")
        r = self.export(out, "--head", self.base)
        self.assert_refused(r, out, "no commits")

    def test_home_path_in_added_line_refused(self):
        self.fork_commits()
        self.write("o2g/new.h", self.read("o2g/new.h") + f"/* see {HOME_PATH}notes */\n")
        self.commit("o2g: oops")
        out = self.t / "out"
        self.assert_refused(self.export(out), out, "private data")

    def test_address_in_added_line_refused(self):
        self.fork_commits()
        self.write("o2g/new.h", self.read("o2g/new.h") + f"/* ask {UP_MAIL} */\n")
        self.commit("o2g: oops")
        out = self.t / "out"
        self.assert_refused(self.export(out), out, "private data")

    def test_address_in_commit_message_refused(self):
        self.fork_commits()
        self.write("README", "upstream\nmore\n")
        self.git("add", "-A")
        self.git("-c", f"user.name={FORK_NAME}", "-c", f"user.email={FORK_MAIL}", "commit", "-q",
                 "-m", "o2g: thanks", "-m", f"Reported-by: Someone <{UP_MAIL}>")
        out = self.t / "out"
        self.assert_refused(self.export(out), out, "private data")

    def test_blocklist(self):
        self.fork_commits()
        word = "Sec" + "retProject"
        self.write("o2g/new.h", self.read("o2g/new.h") + f"/* {word} */\n")
        self.commit("o2g: name")
        bl = self.t / "blocklist"
        bl.write_text("# comment line\n\nproject name\t" + word + "\n")
        out = self.t / "out"
        r = self.export(out, blocklist=bl)
        self.assert_refused(r, out, "blocklist project name")
        # case-sensitive, as in prepush-scan.sh; the noreply author header never matches
        bl.write_text("project name\t" + word.lower() + "\nauthor\t" + FORK_NAME + "\n")
        r = self.export(out, blocklist=bl)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_apply_check_catches_a_different_tree(self):
        self.fork_commits()
        self.write("o2g/ws.txt", "trailing space here   \n")
        self.commit("o2g: whitespace")
        out = self.t / "out"
        # make git am rewrite whitespace: the rebuilt tree then differs from head
        env = dict(self.env, GIT_CONFIG_COUNT="1", GIT_CONFIG_KEY_0="apply.whitespace", GIT_CONFIG_VALUE_0="fix")
        self.assert_refused(self.export(out, env=env), out, "head has")
        r = self.export(out, "--no-verify", env=env)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertNotIn("apply check", r.stdout)

    def test_usage_errors(self):
        for args in ([], ["--repo", str(self.repo)], ["--bogus"]):
            r = subprocess.run(["bash", str(SCRIPT), *args], env=self.env, capture_output=True, text=True)
            self.assertEqual(r.returncode, 2, args)
        out = self.t / "out"
        r = subprocess.run(["bash", str(SCRIPT), "--repo", str(self.repo), "--base", "nosuchref", "--out",
                            str(out)], env=self.env, capture_output=True, text=True)
        self.assertEqual(r.returncode, 2)
        self.assertFalse(out.exists())


if __name__ == "__main__":
    unittest.main(verbosity=1)
