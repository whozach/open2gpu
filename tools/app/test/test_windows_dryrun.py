# SPDX-License-Identifier: MIT
"""tools/app/packaging/windows-dryrun.py: the Windows file list, licences and manifest, with nothing built."""
import hashlib
import importlib.util
import io
import json
import shutil
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent.parent.parent
SCRIPT = REPO / "tools/app/packaging/windows-dryrun.py"


def load():
    spec = importlib.util.spec_from_file_location("windows_dryrun", SCRIPT)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class TestWindowsDryRun(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="o2g-windry-")
        self.d = Path(self.tmp.name)
        self.w = load()

    def tearDown(self):
        self.tmp.cleanup()

    def run_it(self, *args):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = self.w.main(list(args))
        return rc, out.getvalue() + err.getvalue()

    def copy_repo(self):
        """The parts of this repository the dry run reads, copied (so a test can break one)."""
        r = self.d / "repo"
        for src in ("tools/app/o2gapp", "tools/app/qml", "tools/bench/o2gbench"):
            shutil.copytree(REPO / src, r / src, ignore=shutil.ignore_patterns("__pycache__"))
        for f in ("tools/app/packaging/open2gpu.svg", "LICENSE", "NOTICE", "THIRD-PARTY.md"):
            (r / f).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(REPO / f, r / f)
        return r

    def test_lists_checks_and_writes_the_manifest(self):
        out = self.d / "out"
        rc, text = self.run_it("--out", str(out), "--commit", "abc123")
        self.assertEqual(rc, 0, text)
        self.assertIn("nothing built", text)
        self.assertEqual(sorted(p.name for p in out.iterdir()), ["FILES.txt", "LICENSES.md", "MANIFEST.json", "SHA256SUMS"])
        m = json.loads((out / "MANIFEST.json").read_text(encoding="utf-8"))
        self.assertEqual((m["built"], m["published"], m["commit"], m["platform"]), (False, False, "abc123", "windows"))
        paths = {f["path"]: f for f in m["files"]}
        # every app and bench source file is in the list, and the notices too
        want = {f"Open2GPU/app/o2gapp/{p.relative_to(REPO / 'tools/app/o2gapp').as_posix()}"
                for p in (REPO / "tools/app/o2gapp").rglob("*.py") if "__pycache__" not in p.parts}
        want |= {f"Open2GPU/app/qml/{p.name}" for p in (REPO / "tools/app/qml").glob("*.qml")}
        want |= {"Open2GPU/licenses/LICENSE", "Open2GPU/licenses/NOTICE", "Open2GPU/licenses/THIRD-PARTY.md",
                 "Open2GPU/app/qml/qmldir", "Open2GPU/app/packaging/open2gpu.svg", "Open2GPU/bench/o2gbench/__init__.py"}
        self.assertEqual(want - set(paths), set())
        # only text from this repository: no program, library or installer
        self.assertEqual([p for p in paths if p.lower().endswith((".exe", ".dll", ".pyd", ".so", ".zip", ".msi"))], [])
        self.assertEqual([p for p, f in paths.items() if not f["licence"]], [])
        # the hashes are of the repository's files
        for line in (out / "SHA256SUMS").read_text(encoding="utf-8").splitlines():
            h, p = line.split("  ", 1)
            self.assertEqual(h, hashlib.sha256((REPO / paths[p]["from"]).read_bytes()).hexdigest(), p)
        lic = (out / "LICENSES.md").read_text(encoding="utf-8")
        for part in ("Not built, not published", "PySide6", "LGPL-3.0", "PSF-2.0", "Inno Setup", "| no |"):
            self.assertIn(part, lic)
        for part in ("Qt's own third-party notices", "PySide6 and shiboken notices", "Python's bundled notices"):
            row = [x for x in lic.splitlines() if x.startswith(f"| {part}")]
            self.assertEqual(len(row), 1, part)
            self.assertTrue(row[0].endswith("| no |"), row[0])                 # open until checked at build time
        self.assertEqual(len((out / "FILES.txt").read_text(encoding="utf-8").splitlines()), len(paths))

    def test_refuses_a_bad_place_to_write(self):
        rc, text = self.run_it("--out", str(REPO / "build" / "windry"), "--commit", "x")
        self.assertEqual(rc, 2)
        self.assertIn("outside the repository", text)
        self.assertFalse((REPO / "build" / "windry").exists())
        full = self.d / "full"
        full.mkdir()
        (full / "keep.txt").write_text("x")
        rc, text = self.run_it("--out", str(full), "--commit", "x")
        self.assertEqual(rc, 2)
        self.assertEqual([p.name for p in full.iterdir()], ["keep.txt"])

    def test_every_check_fails_closed(self):
        home = "/" + "home/someone/"
        mail = "someone" + "@" + "example.org"
        cases = {
            "no SPDX": (lambda r: (r / "tools/app/o2gapp/extra.py").write_text("x = 1\n"), "no 'SPDX"),
            "binary": (lambda r: (r / "tools/app/qml/Bad.qml").write_bytes(b"// SPDX-License-Identifier: MIT\n\0"),
                       "binary"),
            "home path": (lambda r: (r / "tools/app/o2gapp/extra.py").write_text(
                f"# SPDX-License-Identifier: MIT\nP = '{home}x'\n"), "home path"),
            "e-mail": (lambda r: (r / "tools/app/o2gapp/extra.py").write_text(
                f"# SPDX-License-Identifier: MIT\nM = '{mail}'\n"), "e-mail"),
            "no NOTICE": (lambda r: (r / "NOTICE").unlink(), "NOTICE: missing"),
            "link": (lambda r: (r / "tools/app/qml/Link.qml").symlink_to(r / "LICENSE"), "not a regular file"),
            "too big": (lambda r: (r / "tools/app/o2gapp/big.py").write_text(
                "# SPDX-License-Identifier: MIT\n" + "#" * (2 << 20)), "larger than"),
        }
        for name, (breaks, why) in cases.items():
            r = self.copy_repo()
            breaks(r)
            out = self.d / f"out-{name.replace(' ', '-')}"
            rc, text = self.run_it("--out", str(out), "--commit", "x", "--repo", str(r))
            self.assertEqual(rc, 1, name)
            self.assertIn(why, text, name)
            self.assertFalse(out.exists(), f"{name}: nothing may be written")
            shutil.rmtree(r)
        r = self.copy_repo()                                 # the clean copy passes
        rc, text = self.run_it("--out", str(self.d / "ok"), "--commit", "x", "--repo", str(r))
        self.assertEqual(rc, 0, text)


if __name__ == "__main__":
    sys.dont_write_bytecode = True
    unittest.main()
