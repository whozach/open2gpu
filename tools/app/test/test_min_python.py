# SPDX-License-Identifier: MIT
"""The app and the bench say they need Python 3.11 or newer (PKGBUILD, READMEs, docs). CI runs one newer Python
and a developer's machine may run a newer one still, so code that only works on 3.12 or later would pass every
test and still break on 3.11. This reads the sources (nothing is run) and fails on what 3.11 cannot take:
syntax newer than 3.11 (type statements, generic classes and functions, f-strings that reuse their own quote,
hold a backslash or a comment inside a {...}) and standard-library names added in 3.12 or later."""
import ast
import re
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
REPO = Path(__file__).resolve().parents[3]
MIN = (3, 11)
TREES = ("tools/app", "tools/bench")
# (module, name) added after 3.11, used as module.name or imported from the module
NEW_NAMES = {
    ("itertools", "batched"): "3.12", ("math", "sumprod"): "3.12", ("os", "process_cpu_count"): "3.13",
    ("copy", "replace"): "3.13", ("warnings", "deprecated"): "3.13", ("typing", "override"): "3.12",
    ("typing", "TypeAliasType"): "3.12", ("glob", "translate"): "3.13", ("statistics", "kde"): "3.13",
    ("queue", "ShutDown"): "3.13", ("calendar", "Month"): "3.12", ("calendar", "Day"): "3.12",
    ("random", "binomialvariate"): "3.12", ("pathlib", "UnsupportedOperation"): "3.13",
    ("sys", "monitoring"): "3.12", ("sys", "_is_gil_enabled"): "3.13",
}
NEW_PATH_ATTRS = {                 # names (os.path functions and Path methods) that 3.11 does not have
    "isjunction": "3.12", "splitroot": "3.12", "is_junction": "3.12", "walk_up": "3.12", "full_match": "3.13",
    "from_uri": "3.13", "with_segments": "3.12", "isreserved": "3.13",
}
NEW_KEYWORDS = {"onexc": "3.12 (shutil.rmtree)", "case_sensitive": "3.12 (Path.glob)",
                "recurse_symlinks": "3.13 (Path.glob)"}


def _fstring_problems(src, node):
    """Why the f-string `node` needs Python 3.12 (PEP 701), or []."""
    seg = ast.get_source_segment(src, node) or ""
    at = next((i for i, c in enumerate(seg) if c in "'\""), None)
    if at is None:                      # a nested format spec: no quotes of its own
        return []
    quote = seg[at:at + 3] if seg[at:at + 3] in ('"""', "'''") else seg[at]
    out = []
    for v in node.values:
        if not isinstance(v, ast.FormattedValue):
            continue
        inner = ast.get_source_segment(src, v.value) or ""
        if len(quote) == 1 and quote in inner:
            out.append(f"reuses its quote {quote} inside {{...}}")
        if "\\" in inner:
            out.append("backslash inside {...}")
        if re.search(r"#[^'\"]*$", inner, re.M) and "\n" in inner:
            out.append("comment inside {...}")
    return out


def problems(src, name="<src>"):
    """[(line, what)] that Python 3.11 cannot run, for one source file."""
    out = []
    try:
        tree = ast.parse(src, filename=name, feature_version=MIN)
    except SyntaxError as e:
        return [(e.lineno or 0, f"syntax newer than {MIN[0]}.{MIN[1]}: {e.msg}")]
    imported = {}                       # local name -> module, for "import x as y"
    for n in ast.walk(tree):
        line = getattr(n, "lineno", 0)
        if type(n).__name__ in ("TypeAlias",) or getattr(n, "type_params", None):
            out.append((line, "type statement or generic syntax (3.12)"))
        elif isinstance(n, ast.JoinedStr):
            out += [(line, f"f-string: {w} (3.12)") for w in _fstring_problems(src, n)]
        elif isinstance(n, ast.Import):
            for a in n.names:
                imported[a.asname or a.name] = a.name
        elif isinstance(n, ast.ImportFrom) and n.module:
            for a in n.names:
                v = NEW_NAMES.get((n.module, a.name))
                if v:
                    out.append((line, f"from {n.module} import {a.name} ({v})"))
        elif isinstance(n, ast.Attribute):
            if isinstance(n.value, ast.Name):
                v = NEW_NAMES.get((imported.get(n.value.id, n.value.id), n.attr))
                if v:
                    out.append((line, f"{n.value.id}.{n.attr} ({v})"))
            if n.attr in NEW_PATH_ATTRS:
                out.append((line, f".{n.attr} ({NEW_PATH_ATTRS[n.attr]})"))
        elif isinstance(n, ast.keyword) and n.arg in NEW_KEYWORDS:
            out.append((line, f"{n.arg}= ({NEW_KEYWORDS[n.arg]})"))
    return sorted(set(out))


def sources():
    for t in TREES:
        for f in sorted((REPO / t).rglob("*.py")):
            if "__pycache__" not in f.parts:
                yield f


class TestMinPython(unittest.TestCase):

    def test_sources_run_on_the_oldest_python_we_name(self):
        found = []
        for f in sources():
            rel = f.relative_to(REPO)
            if rel.as_posix() == "tools/app/test/test_min_python.py":
                continue                # its own word lists name the new things on purpose
            found += [f"{rel}:{line}: {what}" for line, what in problems(f.read_text(encoding="utf-8"), str(rel))]
        self.assertEqual(found, [])

    def test_the_check_finds_each_kind(self):
        """Each rule fires on a small example (so an empty result above means something)."""
        cases = {
            "type X = int\n": "(?i)type statement",
            "def f[T](x: T) -> T: return x\n": "syntax newer|generic",
            "x = {'a': 1}\ny = f'{x['a']}'\n": "reuses its quote",
            "y = f\"{'\\n'.join(['a'])}\"\n": "backslash",
            "import itertools\nitertools.batched([1], 1)\n": "itertools.batched",
            "from itertools import batched\n": "import batched",
            "import os as o\no.process_cpu_count()\n": "process_cpu_count",
            "import os\nos.path.isjunction('x')\n": "isjunction",
            "from pathlib import Path\nPath('x').walk_up\n": "walk_up",
            "import shutil\nshutil.rmtree('x', onexc=None)\n": "onexc",
        }
        for src, want in cases.items():
            with self.subTest(src=src):
                got = " | ".join(w for _, w in problems(src))
                self.assertRegex(got, want)
        self.assertEqual(problems("x = 1\ny = f'{x!r:>{x}} {\"a\"}'\nimport os\nos.walk('.')\n"), [])

    def test_the_docs_name_the_same_version(self):
        """PKGBUILD, the app README, the packaging doc and the tester quick start all say 3.11."""
        want = f"{MIN[0]}.{MIN[1]}"
        texts = {
            "tools/app/packaging/PKGBUILD": rf"python>={re.escape(want)}'",
            "tools/app/README.md": rf"Python {re.escape(want)}\+",
            "docs/packaging.md": rf"Python {re.escape(want)}\+",
            "docs/tester-quickstart.md": rf"Python {re.escape(want)} or newer",
        }
        for rel, rx in texts.items():
            with self.subTest(file=rel):
                text = (REPO / rel).read_text(encoding="utf-8")
                self.assertRegex(text, rx)
                other = {m for m in re.findall(r"Python (3\.\d+)", text) if m != want}
                self.assertEqual(other, set(), "another minimum named")


if __name__ == "__main__":
    unittest.main()
