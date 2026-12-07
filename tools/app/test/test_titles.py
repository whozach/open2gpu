# SPDX-License-Identifier: MIT
"""Title profiles (o2gapp/titles.py): format v1 of the render core (docs/title-profiles.md), the strict check
against hostile files, import, export, and what the app does with an entry (shows it; passes only the file's
path to a two-GPU launch; a refused title still starts, on one GPU). CPU only: files in a temporary home,
nothing is started. The core's shared cases (core/profile/cases, or O2G_TITLE_CASES) run when present.
Run from tools/app:  python3 -m unittest test.test_titles
"""
import copy
import json
import os
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True
from test_app import ON_WINDOWS, Base          # noqa: E402  (temporary XDG folders)

ROOT = Path(__file__).resolve().parents[3]
SHA = "0123456789abcdef" * 4


def evidence(**kw):
    e = {"run": "runs/example-a/r4-detect", "detector": "step-f-v1", "log_sha256": SHA, "frames": 1200,
         "frames_with_cross": 1180, "resources": 1, "max_reads": 1, "mib_per_frame": 3.6875, "max_copy_mib": 3.75,
         "classes_seen": ["texture"], "uncleared_first_reads": None, "mirrored_write_mib_per_frame": None,
         "simulated": False}
    e.update(kw)
    return e


def entry(**kw):
    """An allowed title (example data)."""
    e = {"id": "example-a", "name": "Example A", "match": {"exe": "ExampleA.exe"}, "api": "d3d11", "afr": "allowed",
         "reason": "", "copy_budget_mib": 16, "rules": {"texture": "copy"}, "evidence": evidence(),
         "tested": "2026-12-01", "notes": ""}
    e.update(kw)
    return e


def refused(**kw):
    e = entry(id="example-b", name="Example B", match={"exe": "ExampleB.exe"}, api="d3d12", afr="refused",
              reason="video decode objects cannot be mirrored", copy_budget_mib=None, rules={}, evidence=None, tested="")
    e.update(kw)
    return e


def untested(**kw):
    e = entry(id="example-c", name="Example C", match={"exe": "ExampleC.exe"}, api="vulkan", afr="untested",
              copy_budget_mib=None, rules={}, evidence=None, tested="")
    e.update(kw)
    return e


def doc(*entries, **top):
    d = {"format": "open2gpu-title-profiles", "version": 1, "titles": list(entries)}
    d.update(top)
    return d


class TestTitles(Base):
    def setUp(self):
        super().setUp()
        from o2gapp import titles
        self.T = titles

    def write(self, obj, name="t.json"):
        p = self.root / name
        if isinstance(obj, bytes):
            p.write_bytes(obj)
        else:
            p.write_text(obj if isinstance(obj, str) else json.dumps(obj), encoding="utf-8")
        return p

    def errors(self, obj):
        """The import errors of `obj` (a document, text or bytes), checked to be refused."""
        data = obj if isinstance(obj, (str, bytes)) else json.dumps(obj)
        with self.assertRaises(self.T.ImportError_) as cm:
            self.T.parse(data)
        self.assertTrue(cm.exception.errors)
        return "\n".join(cm.exception.errors)

    # ---------- good files ----------
    def test_good_file(self):
        got = self.T.parse(json.dumps(doc(entry(), refused(), untested())))
        self.assertEqual([e["id"] for e in got], ["example-a", "example-b", "example-c"])
        self.assertIsNone(got[1]["copy_budget_mib"])
        self.assertEqual(got[0]["evidence"]["frames"], 1200)
        self.assertEqual(self.T.summary(got), {"allowed": 1, "refused": 1, "untested": 1})
        self.assertEqual(self.T.parse(json.dumps(doc())), [])
        # an allowed title whose run saw no cross-frame reads needs no budget
        none = evidence(resources=0, frames_with_cross=0, max_reads=0, mib_per_frame=0, max_copy_mib=0, classes_seen=[])
        self.assertEqual(len(self.T.parse(json.dumps(doc(entry(evidence=none, rules={}, copy_budget_mib=None))))), 1)
        # numbers: a fraction budget; mirrored writes; CRLF line ends
        ok = entry(copy_budget_mib=12.5, evidence=evidence(mirrored_write_mib_per_frame={
            "constant": 0.5, "vertex-index": 0, "texture": 1, "persistent": 0}, uncleared_first_reads=3))
        self.assertEqual(self.T.parse(json.dumps(doc(ok), indent=1).replace("\n", "\r\n"))[0]["copy_budget_mib"], 12.5)

    def test_import_preview_export_roundtrip(self):
        src = self.write(doc(entry(), refused(match={"exe": "X.EXE"})))
        pv = self.T.preview(src)
        self.assertEqual((pv["ok"], pv["count"], pv["allowed"], pv["refused"], pv["current"]), (True, 2, 1, 1, 0))
        self.assertFalse(self.T.file_path().exists())              # preview writes nothing
        self.assertEqual(self.T.import_file(src), (2, []))
        self.assertEqual(self.T.file_path().name, "title-profiles.json")
        saved = json.loads(self.T.file_path().read_text(encoding="utf-8"))
        self.assertEqual(saved["format"], "open2gpu-title-profiles")
        self.assertEqual(self.T.preview(src)["current"], 2)
        out = self.T.export_file(self.root / "out")
        self.assertTrue(out.name.endswith(".title-profiles.json"))
        self.assertEqual(self.T.parse(out.read_bytes()), self.T.load()["titles"])
        self.assertEqual([e["id"] for e in self.T.match("/games/x/x.exe")], ["example-b"])   # file name, ASCII case
        self.assertEqual(self.T.match("C:\\Games\\EXAMPLEA.exe")[0]["id"], "example-a")
        self.assertEqual(self.T.match("/games/x/y.exe"), [])

    def test_one_exe_can_have_an_entry_per_api(self):
        tl = self.T.parse(json.dumps(doc(entry(), refused(match={"exe": "examplea.EXE"}))))
        self.assertEqual([e["api"] for e in self.T.match("ExampleA.exe", tl)], ["d3d11", "d3d12"])
        self.assertIn("matched twice", self.errors(doc(entry(), refused(match={"exe": "EXAMPLEA.exe"}, api="d3d11"))))
        # only ASCII letters fold, as in the core: these are two different names
        self.assertEqual(len(self.T.parse(json.dumps(doc(entry(match={"exe": "Ä.exe"}),
                                                           refused(match={"exe": "ä.exe"}, api="d3d11"))))), 2)

    def test_import_writes_the_checked_entries_not_the_file(self):
        src = self.write('{"format":"open2gpu-title-profiles","version":1,"titles":[' + json.dumps(entry()) + "]}   \n")
        self.assertEqual(self.T.import_file(src), (1, []))
        self.assertEqual(self.T.file_path().read_text(encoding="utf-8"),
                         self.T.text(self.T.parse(src.read_text(encoding="utf-8"))))

    def test_a_bad_import_keeps_the_current_list(self):
        self.assertEqual(self.T.import_file(self.write(doc(entry())))[0], 1)
        before = self.T.file_path().read_bytes()
        n, errs = self.T.import_file(self.write(doc(entry(api="dx99")), "bad.json"))
        self.assertEqual(n, 0)
        self.assertTrue(errs)
        self.assertEqual(self.T.file_path().read_bytes(), before)

    def test_broken_saved_copy_is_reported_not_fatal(self):
        self.T.file_path().parent.mkdir(parents=True, exist_ok=True)
        self.T.file_path().write_text("{not json")
        r = self.T.load()
        self.assertEqual(r["titles"], [])
        self.assertIn("cannot be read", r["error"])
        self.assertEqual(self.T.current(), [])

    def test_current_rereads_when_the_file_changes(self):
        self.assertEqual(self.T.current(), [])
        self.T.import_file(self.write(doc(entry())))
        self.assertEqual(len(self.T.current()), 1)
        self.T.import_file(self.write(doc(entry(), refused()), "2.json"))
        self.assertEqual(len(self.T.current()), 2)

    # ---------- hostile files ----------
    def test_not_a_title_file(self):
        self.assertIn("Not valid JSON", self.errors("{"))
        self.assertIn("Not valid JSON", self.errors(""))
        self.assertIn("Not UTF-8", self.errors(b"\xff\xfe{}"))
        self.assertIn("Not UTF-8", self.errors(b'{"a":"\xc0\xaf"}'))                  # overlong '/'
        self.assertIn("byte order mark", self.errors(b"\xef\xbb\xbf" + json.dumps(doc()).encode()))
        self.assertIn("must be an object, not an array", self.errors([]))
        self.assertIn("$.profile: unknown key", self.errors({"format": "open2gpu-profile", "version": 1, "profile": {}}))
        self.assertIn('"format" must be', self.errors(doc(format="open2gpu-titles")))
        self.assertIn("$.titles: must be an array", self.errors(doc(titles={"a": 1})))
        self.assertIn("$.extra: unknown key", self.errors(doc(extra=1)))
        self.assertIn("$.version: format version 2", self.errors(doc(version=2)))
        self.assertIn("$.version: must be an integer, not a string", self.errors(doc(version="1")))
        self.assertIn("$.version: must be an integer, not a boolean", self.errors(doc(version=True)))
        self.assertIn("$.version: must be an integer, not a number", self.errors(doc(version=1.0)))
        self.assertIn("Extra data", self.errors(json.dumps(doc()) + "\n{}"))           # text after the document

    def test_json_tricks(self):
        self.assertIn("given twice", self.errors('{"format":"open2gpu-title-profiles","format":"x","version":1,"titles":[]}'))
        dup_in_entry = json.dumps(doc(entry()))[:-3] + ', "afr": "refused"}]}'
        self.assertIn("given twice", self.errors(dup_in_entry))
        self.assertIn("not a number", self.errors('{"format":"open2gpu-title-profiles","version":NaN,"titles":[]}'))
        budget = json.dumps(doc(entry())).replace('"copy_budget_mib": 16', '"copy_budget_mib": Infinity')
        self.assertIn("not a number", self.errors(budget))
        self.assertIn("out of range", self.errors(json.dumps(doc(entry())).replace('"copy_budget_mib": 16',
                                                                                    '"copy_budget_mib": 1e999')))
        self.assertIn("out of range", self.errors(json.dumps(doc()).replace('"version": 1', '"version": 9223372036854775808')))
        self.assertIn("too long", self.errors(json.dumps(doc()).replace('"version": 1', '"version": 1' + "0" * 40)))
        self.assertIn("Not valid JSON", self.errors(json.dumps(doc(entry())).replace('"copy_budget_mib": 16',
                                                                                      '"copy_budget_mib": 016')))
        self.assertIn("Nested too deeply", self.errors("[" * 100000 + "]" * 100000))
        nine = json.dumps(doc(entry(notes=None))).replace('"notes": null', '"notes": ' + "[" * 6 + "]" * 6)
        self.assertIn("Nested too deeply", self.errors(nine))                            # depth 9
        eight = json.dumps(doc(entry(notes=None))).replace('"notes": null', '"notes": ' + "[" * 5 + "]" * 5)
        self.assertNotIn("Nested", self.errors(eight))                                   # depth 8: a type error
        self.assertEqual(len(self.T.parse(json.dumps(doc(entry(notes="[[[[[[[[[[{{{{{{"))))), 1)   # brackets in text
        self.assertIn("lone surrogate", self.errors(json.dumps(doc(entry(name="A\ud800")))))
        self.assertIn("lone surrogate", self.errors(json.dumps(doc(entry(name="A\udc00")))))
        self.assertIn("lone surrogate", self.errors(json.dumps(doc(entry(rules={"\ud800": "copy"})))))
        self.assertIn("Not valid JSON", self.errors(b'{"format":"open2gpu-title-profiles","version":1,"titles":[],'
                                                    b'"x":"a\x01b"}'))                     # raw control character
        many_keys = "{" + ",".join(f'"k{i}":0' for i in range(65)) + "}"
        self.assertIn("too many keys", self.errors(json.dumps(doc()).replace('"titles": []', '"titles": [' + many_keys + "]")))

    def test_size_limits(self):
        big = self.write(" " * (self.T.MAX_BYTES + 1) + json.dumps(doc()))
        self.assertIn("at most 1024 KiB", "\n".join(self.T.preview(big)["errors"]))
        self.assertIn("File is too large", self.errors(b" " * (self.T.MAX_BYTES + 1)))
        many = [untested(id=f"t{i}", match={"exe": f"g{i}.exe"}) for i in range(self.T.MAX_ITEMS + 1)]
        self.assertIn("A list is too long (2049 items", self.errors(doc(*many)))
        self.assertEqual(len(self.T.parse(json.dumps(doc(*many[:-1]), separators=(",", ":")))), 2048)

    def test_not_a_regular_file(self):
        self.assertIn("Not a regular file", "\n".join(self.T.preview(self.root)["errors"]))
        self.assertIn("Cannot read", "\n".join(self.T.preview(self.root / "missing.json")["errors"]))
        if os.name == "nt":
            self.skipTest("no FIFO or /dev/zero on Windows")
        fifo = self.root / "fifo.json"
        os.mkfifo(fifo)
        self.assertIn("Not a regular file", "\n".join(self.T.preview(fifo)["errors"]))   # never opened: no hang
        link = self.root / "zero.json"
        link.symlink_to("/dev/zero")
        self.assertIn("Not a regular file", "\n".join(self.T.preview(link)["errors"]))

    def test_bad_entries(self):
        t0 = "$.titles[0]"
        cases = [
            (entry(id="Example"), f"{t0}.id: may only hold"),
            (entry(id="../etc"), f"{t0}.id: may only hold"),
            (entry(id="a" * 65), f"{t0}.id: may only hold"),
            (entry(id="-a"), f"{t0}.id: must not start or end"),
            (entry(id=7), f"{t0}.id: must be a string, not an integer"),
            (entry(name=""), f"{t0}.name: must not be empty"),
            (entry(name="x" * 81), f"{t0}.name: is too long"),
            (entry(name=" x"), f"{t0}.name: starts or ends with a space"),
            (entry(name="Example\u202egnp.exe"), f"{t0}.name: contains invisible"),     # right-to-left override
            (entry(name="Exa\u2066mple"), f"{t0}.name: contains invisible"),            # isolate
            (entry(name="Exa\u0085mple"), f"{t0}.name: contains control"),              # C1 control
            (entry(name="line\nbreak"), f"{t0}.name: contains control"),
            (entry(notes="x" * 401), f"{t0}.notes: is too long"),
            (entry(api="dx99"), f"{t0}.api: must be one of"),
            (entry(afr="works"), f"{t0}.afr: must be one of"),
            (refused(reason=""), "$.titles[0].reason: a refused title needs a reason"),
            (entry(tested="2026-02-29"), f"{t0}.tested: is not a real date"),
            (entry(tested="2028-02-29"), None),                                        # leap year
            (entry(tested="2100-01-01"), f"{t0}.tested: is not a real date"),
            (entry(tested="yesterday"), f"{t0}.tested: must be a date"),
            (entry(copy_budget_mib=True), f"{t0}.copy_budget_mib: must be a number, not a boolean"),
            (entry(copy_budget_mib="16"), f"{t0}.copy_budget_mib: must be a number, not a string"),
            (entry(copy_budget_mib=-1), f"{t0}.copy_budget_mib: must be 0 to 4096"),
            (entry(copy_budget_mib=4096.5), f"{t0}.copy_budget_mib: must be 0 to 4096"),
            (entry(match="ExampleA.exe"), f"{t0}.match: must be an object"),
            (entry(match={}), f"{t0}.match.exe: missing"),
            (entry(match={"exe": "../../bin/sh"}), f"{t0}.match.exe: must be a file name"),
            (entry(match={"exe": "C:\\Games\\x.exe"}), f"{t0}.match.exe: must be a file name"),
            (entry(match={"exe": "*.exe"}), f"{t0}.match.exe: must be a file name"),
            (entry(match={"exe": ".."}), f"{t0}.match.exe: must be a file name"),
            (entry(match={"exe": "é" * 128}), f"{t0}.match.exe: is too long (at most 255 bytes"),
            (entry(match={"exe": "x.exe", "path": "/"}), f"{t0}.match.path: unknown key"),
            (entry(run="rm -rf ~"), f"{t0}.run: unknown key"),
            (entry(rules={"shader": "copy"}), f"{t0}.rules.shader: is not a resource class"),
            (entry(rules={"texture": "skip"}), f"{t0}.rules.texture: must be one of"),
            ("not an object", f"{t0}: must be an object, not a string"),
            # the run an entry comes from
            (entry(evidence=evidence(simulated=True)), f"{t0}.evidence.simulated: comes from a simulated run"),
            (entry(evidence=evidence(simulated=0)), f"{t0}.evidence.simulated: must be a boolean"),
            (entry(evidence=evidence(run="/abs/path")), f"{t0}.evidence.run: must be a relative path"),
            (entry(evidence=evidence(run="runs/../x")), f"{t0}.evidence.run: must be a relative path"),
            (entry(evidence=evidence(run="runs/a b")), f"{t0}.evidence.run: may only hold"),
            (entry(evidence=evidence(detector="step-g")), f"{t0}.evidence.detector: must be \"step-f-v1\""),
            (entry(evidence=evidence(log_sha256=SHA.upper())), f"{t0}.evidence.log_sha256: must be 64"),
            (entry(evidence=evidence(frames=1200.0)), f"{t0}.evidence.frames: must be an integer, not a number"),
            (entry(evidence=evidence(frames_with_cross=1201)), f"{t0}.evidence.frames_with_cross: is more than frames"),
            (entry(evidence=evidence(classes_seen=["texture", "render-target"], resources=2)),
             f"{t0}.evidence.classes_seen: must be in class order"),
            (entry(evidence=evidence(classes_seen=["texture", "texture"], resources=2)),
             f"{t0}.evidence.classes_seen: must be in class order"),
            (entry(evidence=evidence(classes_seen=["render-target", "texture"])), f"{t0}.evidence.classes_seen: lists more"),
            (entry(evidence=evidence(resources=0)), f"{t0}.evidence.resources: does not match"),
            (entry(evidence=evidence(mirrored_write_mib_per_frame={"constant": 1})),
             f"{t0}.evidence.mirrored_write_mib_per_frame.vertex-index: missing"),
            (entry(evidence={**evidence(), "extra": 1}), f"{t0}.evidence.extra: unknown key"),
            # what each decision needs
            (entry(evidence=None), f"{t0}.evidence: an allowed title needs the run"),
            (entry(reason="fine"), f"{t0}.reason: must be empty for an allowed title"),
            (entry(rules={"other": "refuse"}), f"{t0}.rules: an allowed title cannot have a refuse rule"),
            (entry(evidence=evidence(frames=99, frames_with_cross=90)), f"{t0}.evidence.frames: an allowed title needs a run of at least 100"),
            (entry(rules={"texture": "recompute"}), f"{t0}.rules.texture: every class the run saw must be copied"),
            (entry(copy_budget_mib=None), f"{t0}.copy_budget_mib: an allowed title that copies needs a copy budget"),
            (entry(copy_budget_mib=3), f"{t0}.copy_budget_mib: is below the run's largest copy"),
            (untested(evidence=evidence()), f"{t0}.evidence: an untested title has no run"),
            (untested(rules={"texture": "copy"}), f"{t0}.rules: an untested title has no rules"),
        ]
        for e, want in cases:
            with self.subTest(want=want, e=str(e)[:60]):
                if want is None:
                    self.assertEqual(len(self.T.parse(json.dumps(doc(e)))), 1)
                else:
                    self.assertIn(want, self.errors(doc(e)))
        for k in self.T.TITLE_KEYS:
            e = entry()
            del e[k]
            with self.subTest(missing=k):
                self.assertIn(f"{t0}.{k}: missing", self.errors(doc(e)))

    def test_duplicates(self):
        self.assertIn('$.titles[1].id: the id "a" is used twice',
                      self.errors(doc(entry(id="a"), refused(id="a"))))
        self.assertIn("$.titles[1].match.exe: this .exe and graphics API are matched twice",
                      self.errors(doc(entry(), refused(match={"exe": "EXAMPLEA.EXE"}, api="d3d11"))))

    def test_every_problem_is_listed_up_to_a_limit(self):
        bad = [untested(id=f"t{i}", match={"exe": f"g{i}.exe"}, api="x") for i in range(40)]
        with self.assertRaises(self.T.ImportError_) as cm:
            self.T.parse(json.dumps(doc(*bad)))
        errs = cm.exception.errors
        self.assertEqual(len(errs), self.T.MAX_ERRORS + 1)
        self.assertTrue(errs[0].startswith("$.titles[0].api:"))
        self.assertIn("and 20 more problems", errs[-1])

    # ---------- the render core's shared cases ----------
    def test_core_conformance_cases(self):
        """Every ok-*.json the core loader accepts is accepted here and every bad-*.json is rejected, at the same
        JSON path when the fault is in a field (expected.tsv). The cases live with the core loader."""
        d = Path(os.environ.get("O2G_TITLE_CASES") or ROOT / "core/profile/cases")
        if not (d / "expected.tsv").is_file():
            self.skipTest("no shared title profile cases (core/profile/cases; or set O2G_TITLE_CASES)")
        seen = {"ok": 0, "reject": 0}
        for line in (d / "expected.tsv").read_text(encoding="utf-8").splitlines():
            if not line.strip() or line.startswith("#"):
                continue
            name, want, path = (line.split("\t") + ["", ""])[:3]
            with self.subTest(case=name):
                try:
                    self.T.parse((d / name).read_bytes())
                    got, err = "ok", ""
                except self.T.ImportError_ as e:
                    got, err = "reject", e.errors[0]
                self.assertEqual(got, want, err)
                if err.startswith("$") and path.startswith("$"):
                    self.assertEqual(err.split(": ")[0], path.rstrip("*"))
                seen[want] += 1
        files = {p.name for p in d.glob("*.json")}
        self.assertEqual(seen["ok"], len({f for f in files if f.startswith("ok-")}))
        self.assertEqual(seen["reject"], len({f for f in files if f.startswith("bad-")}))

    def test_same_decision_as_the_core_tool(self):
        """titles.decide() gives what the render build's own decide() gives (core/profile/o2g_profile decide), for
        every title of every ok-*.json case: its exe as written, in other ASCII case, with a non-ASCII letter
        changed in case, an exe no entry has, every API. The tool is $O2G_PROFILE_TOOL, else compiled here from
        core/profile (CPU only; skipped without a C++ compiler)."""
        import shutil
        import subprocess
        import tempfile
        d = Path(os.environ.get("O2G_TITLE_CASES") or ROOT / "core/profile/cases")
        tool = os.environ.get("O2G_PROFILE_TOOL", "")
        tmp = tempfile.mkdtemp(prefix="o2g-decide-")
        self.addCleanup(shutil.rmtree, tmp, True)
        if not tool:
            cxx = shutil.which(os.environ.get("CXX", "c++")) or shutil.which("g++") or shutil.which("clang++")
            src = ROOT / "core/profile"
            if not cxx or not (src / "o2g_profile.cpp").is_file() or not d.is_dir():
                self.skipTest("no C++ compiler or no core/profile sources")
            tool = os.path.join(tmp, "o2g_profile")
            r = subprocess.run([cxx, "-std=c++17", "-O1", "-I", str(ROOT / "core"), str(src / "o2g_profile.cpp"),
                                str(src / "title_profile.cpp"), "-o", tool], capture_output=True, text=True, timeout=600)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        n = 0
        cases = sorted(d.glob("ok-*.json"))
        self.assertTrue(cases)
        # one more: a file name with a non-ASCII letter (only ASCII case is ignored, by both)
        doc = json.loads((d / "ok-base.json").read_text(encoding="utf-8"))
        doc["titles"][0]["match"]["exe"] = "\u00c9bauche.exe"
        extra = Path(tmp) / "ok-nonascii.json"
        extra.write_text(json.dumps(doc, ensure_ascii=False), encoding="utf-8")
        cases.append(extra)
        for case in cases:
            titles = self.T.parse(case.read_bytes())
            exes = {e["match"]["exe"] for e in titles} or {"Nothing.exe"}
            names = set()
            for x in exes:
                names |= {x, x.upper(), x.lower(), x.swapcase(), "Other-" + x}
                names |= {x.replace(c, c.upper()) for c in x if not c.isascii() and c.upper() != c}
            for exe in sorted(names):
                for api in self.T.APIS:
                    out = subprocess.run([tool, "decide", str(case), "--exe", exe, "--api", api],
                                         capture_output=True, text=True, timeout=30).stdout
                    on, why = self.T.decide(exe, api, titles)
                    want = {"allowed": "afr on: allowed", "refused": "afr off: refused", "untested": "afr off: untested",
                            "none": "afr off: no title profile entry"}[why]
                    self.assertTrue(out.startswith(want) and (on == out.startswith("afr on")),
                                    f"{case.name} {exe!r} {api}: app {why}, tool {out.strip()!r}")
                    n += 1
        self.assertGreater(n, 100)

    # ---------- what the app does with it ----------
    def test_a_refused_title_still_starts_on_one_gpu(self):
        from o2gapp import launcher, profiles, safety
        s = self.fake_build()
        exe = self.root / "games/ExampleB/ExampleB.exe"
        exe.parent.mkdir(parents=True)
        exe.write_bytes(b"")
        p = profiles.Profile(name="Example B", kind="wine", exe=str(exe), enabled=True)
        wine = launcher.wine_for(p, s)
        self.T.import_file(self.write(doc(refused())))
        self.assertEqual(safety.check(p, s, wine), [])             # not a launch refusal
        self.assertEqual(safety.refusals(p), [])
        self.assertEqual([e["afr"] for e in self.T.for_profile(p)], ["refused"])
        plan = launcher.dry_run(p, s)
        if not ON_WINDOWS:                                         # (Windows refuses every start for now)
            self.assertTrue(plan["ok"], plan)
        self.assertFalse([e for e in plan["errors"] if "video decode" in e])
        # the launch gets only the file's path; the render build reads it and keeps this game on one GPU
        env = {r["k"]: r["v"] for r in plan["env"]}
        self.assertEqual(env.get("O2G_TITLE_PROFILES"), str(self.T.file_path()))
        self.assertFalse([k for k, v in env.items() if "video decode" in str(v)])
        # Open2GPU off: no title file either
        p.enabled = False
        self.assertNotIn("O2G_TITLE_PROFILES", [r["k"] for r in launcher.dry_run(p, s)["env"]])

    def test_no_valid_copy_no_variable(self):
        from o2gapp import profiles
        p = profiles.Profile(name="G", kind="wine", exe="/g/G.exe", enabled=True)
        self.assertEqual(self.T.env_for(p), {})
        self.T.file_path().parent.mkdir(parents=True, exist_ok=True)
        self.T.file_path().write_text("{broken")
        self.assertEqual(self.T.env_for(p), {})
        self.T.import_file(self.write(doc(untested())))
        self.assertEqual(self.T.env_for(p), {"O2G_TITLE_PROFILES": str(self.T.file_path())})

    def test_native_command_matches_by_program(self):
        from o2gapp import profiles
        tl = self.T.parse(json.dumps(doc(entry(match={"exe": "mygame"}))))
        p = profiles.Profile(name="N", kind="native", command="'/opt/My Game/bin/mygame' --flag")
        self.assertEqual(self.T.for_profile(p, tl), [])               # quoted path with a space: first word only
        p.command = "/opt/game/bin/mygame --flag"
        self.assertEqual(self.T.for_profile(p, tl)[0]["id"], "example-a")
        self.assertEqual(self.T.for_profile(profiles.Profile(kind="test"), tl), [])

    def test_parse_does_not_change_its_input(self):
        d = doc(entry(), refused())
        before = copy.deepcopy(d)
        self.T.check(d)
        self.assertEqual(d, before)

    def test_anticheat_refusal_carries_the_readme_warning(self):
        from o2gapp import profiles, safety
        exe = self.root / "games/Shooter/bin/Shooter.exe"
        exe.parent.mkdir(parents=True)
        exe.write_bytes(b"")
        (self.root / "games/Shooter/EasyAntiCheat").mkdir()
        r = safety.refusals(profiles.Profile(name="S", kind="wine", exe=str(exe)))
        self.assertEqual([x["kind"] for x in r], ["anticheat"])
        self.assertIn("easyanticheat", r[0]["text"])
        self.assertIn("your account may be banned", r[0]["warning"])
        self.assertIn("does not hide from, spoof or bypass anti-cheat", r[0]["warning"])
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        for sentence in r[0]["warning"].split(". "):               # the warning is the README's, word for word
            self.assertIn(sentence.rstrip("."), readme)
        steam = safety.refusals(profiles.Profile(name="S", kind="wine",
                                                 exe=str(self.root / "SteamLibrary/steamapps/common/G/g.exe")))
        self.assertEqual([x["kind"] for x in steam], ["steam"])


if __name__ == "__main__":
    unittest.main()
