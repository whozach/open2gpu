# SPDX-License-Identifier: MIT
"""Translatable window text: every user-visible QML string goes through qsTr(), and the pseudo-locale
(o2gapp/i18n.py) shows every page at the smallest window size, at 1x and 2x, with nothing cut and no QML warning.

The window checks run test/pseudoshot.py in a child process (offscreen, software drawing, fake GPUs, made-up
sysfs, a temporary home): QT_SCALE_FACTOR must be set before Qt starts. No GPU or driver call.
Run from tools/app:  python3 -m unittest test.test_i18n
"""
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
QML = HERE.parent / "qml"
sys.path.insert(0, str(HERE.parent))
sys.dont_write_bytecode = True

# A literal that is never text for people: no letter at all, a colour, a file path or URL, a key name or
# sequence, a canvas context type, or the UI font's family name.
_NEVER = [re.compile(p) for p in (
    r"[^A-Za-z]*",
    r"#[0-9a-fA-F]{3,8}",
    r"(\.{0,2}/)?[\w.-]+(/[\w.-]+)*\.(svg|qml|png|json|md|toml|js|sh)",
    r"((Ctrl|Shift|Alt|Meta)\+)+.+|F\d{1,2}|Escape|Return|Enter|Tab|Space|Backspace",
    r"2d",
    r"Inter",
)]
# A lower-case key or property name ("ok", "opacity", "dxvk_dlls"): not text, unless it is the whole value of a
# text property.
_KEY = re.compile(r"[a-z][A-Za-z0-9_]*")
# A lower-case word is text when it is the whole value of a text property (text: "off").
_TEXT_PROP = re.compile(r"(?:^|[\s{;,(])(text|title|label|hint|placeholder|placeholderText|tip|"
                        r"Accessible\.name|Accessible\.description)\s*:\s*$")
ALLOW_MARK = "i18n: not text"        # a line comment that exempts that line's literals (keep it rare)


def literals(src):
    """(line, literal, code_before) for every string literal in QML/JS source, comments skipped. code_before is
    the code of the same line up to the literal, with earlier literals replaced by "S"."""
    out, i, n, line = [], 0, len(src), 1
    code_line = []
    while i < n:
        c = src[i]
        if c == "\n":
            line += 1
            code_line = []
            i += 1
        elif src.startswith("//", i):
            while i < n and src[i] != "\n":
                i += 1
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            j = n if j < 0 else j + 2
            line += src.count("\n", i, j)
            i = j
        elif c in "\"'`":
            q, j, buf = c, i + 1, []
            while j < n and src[j] != q:
                if src[j] == "\\" and j + 1 < n:
                    buf.append(src[j:j + 2])
                    j += 2
                    continue
                buf.append(src[j])
                j += 1
            out.append((line, "".join(buf), "".join(code_line)))
            code_line.append("S")
            line += src.count("\n", i, j)
            i = j + 1
        else:
            code_line.append(c)
            i += 1
    return out


def raw_strings(path):
    """[(line, literal)] of user-visible literals in one QML file that are not inside qsTr()."""
    src = path.read_text(encoding="utf-8")
    lines = src.split("\n")
    bad = []
    for ln, lit, before in literals(src):
        if ALLOW_MARK in lines[ln - 1]:
            continue
        b = before.rstrip()
        if b.endswith("qsTr("):
            continue
        bare = re.sub(r"\\.", " ", lit)                 # escapes such as \n are not letters
        if any(p.fullmatch(bare) for p in _NEVER):
            continue
        if _KEY.fullmatch(bare) and not _TEXT_PROP.search(b):
            continue
        bad.append((ln, lit))
    return bad


class TestQsTr(unittest.TestCase):
    def test_scanner(self):
        src = ('Txt { text: "Hello"; color: "#fff" }   // "comment"\n'
               'Txt { text: qsTr("Fine %1").arg(x) }\n'
               'Btn { text: on ? "off" : qsTr("on"); kind: "primary" }\n'
               '/* "block" */ Txt { text: "frame" }\n'
               'Item { property string k: "games"; source: Qt.resolvedUrl("../a/b.svg") }\n'
               'Txt { text: "x"; tip: "Ctrl+1" }   // i18n: not text\n'
               'Txt { text: "Has \\"quote\\" inside" }\n'
               'Txt { text: a + "\\n" + b }\n')
        p = Path(tempfile.mkdtemp()) / "X.qml"
        p.write_text(src)
        self.assertEqual(raw_strings(p), [(1, "Hello"), (4, "frame"), (7, 'Has \\"quote\\" inside')])
        p.unlink()
        p.parent.rmdir()

    def test_every_visible_qml_string_is_wrapped(self):
        found = []
        for f in sorted(QML.glob("*.qml")):
            found += [f"{f.name}:{ln}: {lit!r}" for ln, lit in raw_strings(f)]
        self.assertEqual(found, [], f"{len(found)} QML strings not in qsTr():\n" + "\n".join(found))

    def test_qstr_takes_a_literal(self):
        """lupdate can only collect qsTr("literal"): never a variable or a sum of strings."""
        bad = []
        for f in sorted(QML.glob("*.qml")):
            for ln, line in enumerate(f.read_text(encoding="utf-8").split("\n"), 1):
                for m in re.finditer(r"qsTr\(\s*(.)", line):
                    if m.group(1) != '"':
                        bad.append(f"{f.name}:{ln}")
                for m in re.finditer(r'qsTr\("(?:[^"\\]|\\.)*"\s*\+', line):
                    bad.append(f"{f.name}:{ln}")
        self.assertEqual(bad, [])


class TestPseudo(unittest.TestCase):
    def test_wraps_lengthens_and_keeps_placeholders(self):
        from o2gapp import i18n
        p = i18n.pseudo("Import %1? %L2 of %n, 100%")
        self.assertTrue(p.startswith("[[") and p.endswith("]]"))
        self.assertIn("%1", p)
        self.assertIn("%L2", p)
        self.assertIn("%n", p)
        self.assertIn("Ímpórt", p)
        src = "Settings"
        self.assertGreaterEqual(len(i18n.pseudo(src)) - 4, len(src) * 1.3)
        self.assertEqual(i18n.pseudo(i18n.pseudo(src)), i18n.pseudo(src))
        self.assertEqual(i18n.pseudo(""), "")
        self.assertEqual(i18n.pseudo("Run {run} ended", braces=True).count("{run}"), 1)

    def test_strings_follow_the_pseudo_locale(self):
        from o2gapp import strings
        key = next(k for k, v in strings.MESSAGES.items() if "{" in v)
        fields = {f: "X" for f in re.findall(r"{(\w+)", strings.MESSAGES[key])}
        plain = strings.t(key, **fields)
        from o2gapp import i18n
        strings.set_pseudo(lambda s: i18n.pseudo(s, braces=True))
        try:
            p = strings.t(key, **fields)
        finally:
            strings.set_pseudo(None)
        self.assertTrue(p.startswith("[[") and p.endswith("]]"), p)
        self.assertEqual(strings.t(key, **fields), plain)

    def test_off_unless_asked(self):
        from o2gapp import i18n
        env = os.environ.pop("OPEN2GPU_PSEUDO_LOCALE", None)
        try:
            self.assertFalse(i18n.enabled())
            self.assertIsNone(i18n.install(None))
        finally:
            if env is not None:
                os.environ["OPEN2GPU_PSEUDO_LOCALE"] = env


class TestPseudoWindow(unittest.TestCase):
    """Every page in the pseudo-locale at 1040x620 (the smallest window), at scale 1 and 2: no text cut or out of
    its box, no visible text left untranslated (except data: paths, names, numbers), no QML warning."""

    def run_shots(self, scale):
        try:
            import PySide6  # noqa: F401
        except ImportError as e:
            self.skipTest(f"PySide6 cannot load: {e}")
        td = tempfile.TemporaryDirectory()
        self.addCleanup(td.cleanup)
        t = Path(td.name)
        run = t / "run"
        run.mkdir(mode=0o700)
        out = Path(os.environ.get("PSEUDO_SNAP_OUT") or t / "shots") / f"x{scale}"
        env = {k: v for k, v in os.environ.items() if not k.startswith(("XDG_", "O2G_", "OPEN2GPU_", "QT_"))}
        env.update(HOME=str(t / "home"), XDG_CONFIG_HOME=str(t / "c"), XDG_STATE_HOME=str(t / "s"),
                   XDG_DATA_HOME=str(t / "d"), XDG_RUNTIME_DIR=str(run), QT_QPA_PLATFORM="offscreen",
                   QT_QUICK_BACKEND="software", QT_SCALE_FACTOR=str(scale), OPEN2GPU_PSEUDO_LOCALE="1",
                   OPEN2GPU_REDUCED_MOTION="1", PYTHONDONTWRITEBYTECODE="1")
        r = subprocess.run([sys.executable, str(HERE / "pseudoshot.py"), str(out), "1040x620"], env=env,
                           capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stdout[-4000:] + r.stderr[-4000:])
        res = json.loads(r.stdout.strip().splitlines()[-1])
        return res, r.stderr

    def check(self, scale):
        res, err = self.run_shots(scale)
        self.assertGreaterEqual(res["pages"], 8)
        self.assertGreaterEqual(res["texts"], 150)               # it really looked at the window's text
        self.assertEqual(res["warnings"], [], "\n".join(res["warnings"]))
        self.assertEqual(res["cut"], [], "\n".join(res["cut"]))
        self.assertEqual(res["untranslated"], [], "\n".join(res["untranslated"]))
        self.assertEqual(res["size"], [1040 * scale, 620 * scale])

    def test_scale_1(self):
        self.check(1)

    def test_scale_2(self):
        self.check(2)


if __name__ == "__main__":
    unittest.main()
