#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for layer/windows/layer_registry.py (the Windows implicit-layer registration script).

Runs on Linux with a fake winreg and a fake file system: nothing touches a real registry or
writes a file. Checks: the dry run (the default) makes no write call at all; --apply writes
exactly the documented values (HKCU or HKLM, plain and WOW6432Node key, value name = absolute
manifest path, REG_DWORD 0, the 64-bit registry view); uninstall removes only its own values and
never a key; a missing DLL or a bad path refuses before any write; the manifests match the Linux
manifest except for the three Windows fields; and, read from the script's syntax tree, every
registry or file write sits in apply_plan (or the RealFiles helper it uses), which main() reaches
only after the "not --apply" branch has returned.

  test_layer_registry.py            the checks (exit 0 = all pass)
  test_layer_registry.py --mutate   break the script in known ways, one at a time; each must fail a check
"""
import ast
import contextlib
import io
import json
import os
import subprocess
import sys
import types

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.normpath(os.path.join(HERE, "..", "windows", "layer_registry.py"))
LINUX_MANIFEST = os.path.normpath(os.path.join(HERE, "..", "VkLayer_open2gpu_afr.json"))
DIR = r"C:\Program Files\Open2GPU\layer"
M64 = DIR + r"\64\VkLayer_open2gpu_afr.json"
M32 = DIR + r"\32\VkLayer_open2gpu_afr.json"
K64 = r"SOFTWARE\Khronos\Vulkan\ImplicitLayers"
K32 = r"SOFTWARE\WOW6432Node\Khronos\Vulkan\ImplicitLayers"
WRITE_CALLS = {"CreateKey", "CreateKeyEx", "SetValue", "SetValueEx", "DeleteValue", "DeleteKey", "DeleteKeyEx",
               "makedirs", "remove", "unlink", "rmdir", "write", "SaveKey", "LoadKey", "FlushKey"}


class FakeReg:
    """Just enough of winreg: hives are strings, keys live in a dict, every call is logged."""
    HKEY_CURRENT_USER = "HKCU"
    HKEY_LOCAL_MACHINE = "HKLM"
    KEY_READ = 0x20019
    KEY_SET_VALUE = 0x0002
    KEY_WOW64_64KEY = 0x0100
    KEY_WOW64_32KEY = 0x0200
    REG_SZ = 1
    REG_DWORD = 4

    def __init__(self, keys=None):
        self.keys = {k: dict(v) for k, v in (keys or {}).items()}
        self.calls = []

    def writes(self):
        return [c for c in self.calls if c[0] in WRITE_CALLS]

    def CreateKeyEx(self, hive, key, reserved, access):
        self.calls.append(("CreateKeyEx", hive, key, access))
        self.keys.setdefault((hive, key), {})
        return (hive, key, access)

    def OpenKeyEx(self, hive, key, reserved, access):
        self.calls.append(("OpenKeyEx", hive, key, access))
        if (hive, key) not in self.keys:
            raise FileNotFoundError(key)
        return (hive, key, access)

    def SetValueEx(self, h, name, reserved, typ, data):
        self.calls.append(("SetValueEx", h[0], h[1], name, typ, data, h[2]))
        self.keys[(h[0], h[1])][name] = (typ, data)

    def DeleteValue(self, h, name):
        self.calls.append(("DeleteValue", h[0], h[1], name, h[2]))
        vals = self.keys[(h[0], h[1])]
        if name not in vals:
            raise FileNotFoundError(name)
        del vals[name]

    def DeleteKey(self, hive, key):
        self.calls.append(("DeleteKey", hive, key))
        self.keys.pop((hive, key), None)

    def EnumValue(self, h, i):
        self.calls.append(("EnumValue", h[0], h[1], i))
        items = list(self.keys[(h[0], h[1])].items())
        if i >= len(items):
            raise OSError("no more data")
        name, (typ, data) = items[i]
        return name, data, typ

    def CloseKey(self, h):
        self.calls.append(("CloseKey",))


class FakeFiles:
    def __init__(self, present=()):
        self.files = {p: "" for p in present}
        self.calls = []

    def exists(self, p):
        return p in self.files

    def write(self, p, text):
        self.calls.append(("write", p))
        self.files[p] = text

    def remove(self, p):
        self.calls.append(("remove", p))
        self.files.pop(p, None)


def load(src):
    mod = types.ModuleType("layer_registry_under_test")
    mod.__file__ = SCRIPT
    exec(compile(src, SCRIPT, "exec"), mod.__dict__)
    return mod


def run(mod, argv, reg=None, files=None):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        rc = mod.main(argv, reg=reg, files=files)
    return rc, out.getvalue()


DLLS = (DIR + r"\64\VkLayer_open2gpu_afr.dll", DIR + r"\32\VkLayer_open2gpu_afr.dll")


def checks(src, subprocess_checks=True):
    """Every check as (name, ok). A check that raises counts as failed."""
    results = []

    def check(name, fn):
        try:
            ok = bool(fn())
        except Exception as e:  # noqa: BLE001  (a mutant may break anything)
            ok = False
            name += f" [raised {type(e).__name__}: {e}]"
        results.append((name, ok))

    mod = load(src)
    tree = ast.parse(src)
    linux = json.load(open(LINUX_MANIFEST, encoding="utf-8"))["layer"]

    # --- dry run: the default writes nothing -------------------------------------------------
    def dry(scope, extra=()):
        reg, files = FakeReg(), FakeFiles(DLLS)
        rc, out = run(mod, ["install", "--dir", DIR, "--scope", scope, *extra], reg, files)
        return rc, out, reg, files

    check("dry run install (user) exits 0", lambda: dry("user")[0] == 0)
    check("dry run makes no registry call at all", lambda: dry("user")[2].calls == [])
    check("dry run writes no file", lambda: dry("user")[3].calls == [])
    check("dry run says nothing is written", lambda: "nothing is written" in dry("user")[1])
    check("dry run (user) lists both HKCU keys with the manifest paths",
          lambda: all(s in dry("user")[1] for s in ("HKEY_CURRENT_USER\\" + K64, "HKEY_CURRENT_USER\\" + K32,
                                                     f'"{M64}"', f'"{M32}"')))
    check("dry run (user) lists the value as REG_DWORD 0", lambda: dry("user")[1].count("REG_DWORD 0x00000000") == 2)
    check("dry run (user) warns that elevated apps skip HKCU", lambda: "administrator" in dry("user")[1])
    check("dry run (machine) lists HKLM, not HKCU",
          lambda: "HKEY_LOCAL_MACHINE\\" + K32 in dry("machine")[1] and "HKEY_CURRENT_USER" not in dry("machine")[1])
    check("dry run shows the manifest text it would write",
          lambda: '| {' in dry("user")[1] and '"library_arch": "32"' in dry("user")[1])
    check("dry run uninstall exits 0 and calls nothing",
          lambda: (lambda reg: run(mod, ["uninstall", "--dir", DIR], reg)[0] == 0 and reg.calls == [])(FakeReg()))

    # --- apply: exact values ----------------------------------------------------------------
    def applied(scope="user", arch="both"):
        reg, files = FakeReg(), FakeFiles(DLLS)
        rc, out = run(mod, ["install", "--dir", DIR, "--scope", scope, "--arch", arch, "--apply"], reg, files)
        return rc, out, reg, files

    hive = {"user": "HKCU", "machine": "HKLM"}
    for scope in ("user", "machine"):
        h = hive[scope]
        check(f"apply install ({scope}) exits 0", lambda: applied(scope)[0] == 0)
        check(f"apply install ({scope}) sets exactly the two values, DWORD 0",
              lambda h=h, scope=scope: applied(scope)[2].keys == {(h, K64): {M64: (4, 0)}, (h, K32): {M32: (4, 0)}})
    check("apply opens keys in the 64-bit view (KEY_WOW64_64KEY), never the 32-bit one",
          lambda: all(c[3] & FakeReg.KEY_WOW64_64KEY and not c[3] & FakeReg.KEY_WOW64_32KEY
                      for c in applied()[2].calls if c[0] == "CreateKeyEx"))
    check("apply writes only SetValueEx / CreateKeyEx (no delete)",
          lambda: {c[0] for c in applied()[2].writes()} == {"CreateKeyEx", "SetValueEx"})
    check("apply writes the two manifests next to the DLLs",
          lambda: [c[1] for c in applied()[3].calls] == [M64, M32])
    check("--arch 64 touches only the 64-bit key and manifest",
          lambda: applied(arch="64")[2].keys == {("HKCU", K64): {M64: (4, 0)}} and
          [c[1] for c in applied(arch="64")[3].calls] == [M64])
    check("--arch 32 touches only the WOW6432Node key",
          lambda: applied(arch="32")[2].keys == {("HKCU", K32): {M32: (4, 0)}})
    check("apply keeps another program's value in the same key",
          lambda: (lambda reg: run(mod, ["install", "--dir", DIR, "--apply"], reg, FakeFiles(DLLS))[0] == 0 and
                   reg.keys[("HKCU", K64)] == {r"C:\Other\other.json": (4, 0), M64: (4, 0)})(
              FakeReg({("HKCU", K64): {r"C:\Other\other.json": (4, 0)}})))

    # --- manifests --------------------------------------------------------------------------
    def manifest(arch):
        return json.loads(applied()[3].files[M64 if arch == "64" else M32])

    for arch in ("64", "32"):
        check(f"manifest {arch}: file_format_version 1.2.1", lambda a=arch: manifest(a)["file_format_version"] == "1.2.1")
        check(f"manifest {arch}: library_arch {arch}", lambda a=arch: manifest(a)["layer"]["library_arch"] == a)
        check(f"manifest {arch}: library_path is relative .\\VkLayer_open2gpu_afr.dll",
              lambda a=arch: manifest(a)["layer"]["library_path"] == ".\\VkLayer_open2gpu_afr.dll")
        check(f"manifest {arch}: every other field equals the Linux manifest",
              lambda a=arch: {k: v for k, v in manifest(a)["layer"].items() if k not in ("library_path", "library_arch")}
              == {k: v for k, v in linux.items() if k != "library_path"})
    check("manifest refuses a source without disable_environment", lambda: _raises(
        lambda: mod.windows_manifest("64", "x.dll", source=_tmp_manifest({k: v for k, v in linux.items()
                                                                        if k != "disable_environment"})), ValueError))

    # --- refusals: nothing written ------------------------------------------------------------
    def refused(argv, present=DLLS, why="REFUSED"):
        reg, files = FakeReg(), FakeFiles(present)
        rc, out = run(mod, argv, reg, files)
        return rc == 2 and reg.writes() == [] and files.calls == [] and "REFUSED" in out and why in out

    check("missing 32-bit DLL: exit 2, nothing written (not even the 64-bit half)",
          lambda: refused(["install", "--dir", DIR, "--apply"], present=DLLS[:1]))
    for mode in ((), ("--apply",)):
        tag = " (with --apply)" if mode else " (dry run)"
        check("relative --dir refused" + tag, lambda m=mode: refused(["install", "--dir", r"layer\here", *m], why="--dir"))
        check("drive-relative --dir (C:layer) refused" + tag,
              lambda m=mode: refused(["install", "--dir", r"C:layer", *m], why="--dir"))
        check("root-relative --dir (\\layer) refused" + tag,
              lambda m=mode: refused(["install", "--dir", r"\layer", *m], why="--dir"))
        check("server-only UNC --dir (\\\\host) refused" + tag,
              lambda m=mode: refused(["install", "--dir", "\\\\host", *m], why="--dir"))
        check("missing --dir refused" + tag, lambda m=mode: refused(["install", *m], why="--dir"))
        check("--dll with a folder refused" + tag,
              lambda m=mode: refused(["install", "--dir", DIR, "--dll", r"..\x.dll", *m], why="--dll"))
        check("--dll not ending in .dll refused (the Linux .so name)" + tag,
              lambda m=mode: refused(["install", "--dir", DIR, "--dll", "libVkLayer_open2gpu_afr.so", *m], why="--dll"))
    check("forward-slash drive --dir accepted",
          lambda: run(mod, ["install", "--dir", "D:/o2g/layer"], FakeReg(), FakeFiles())[0] == 0)
    check("UNC --dir accepted",
          lambda: run(mod, ["install", "--dir", r"\\host\share\layer"], FakeReg(), FakeFiles())[0] == 0)
    check("--apply on this (non-Windows) system without a registry: exit 3, nothing written",
          lambda: sys.platform != "win32" and (lambda r: r[0] == 3 and "REFUSED" in r[1])(
              run(mod, ["install", "--dir", DIR, "--apply"], None, FakeFiles(DLLS))))

    # --- uninstall --------------------------------------------------------------------------
    def uninstalled(start):
        reg, files = FakeReg(start), FakeFiles(DLLS + (M64, M32))
        rc, out = run(mod, ["uninstall", "--dir", DIR, "--apply"], reg, files)
        return rc, reg, files

    full = {("HKCU", K64): {M64: (4, 0), r"C:\Other\other.json": (4, 0)}, ("HKCU", K32): {M32: (4, 0)}}
    check("uninstall exits 0", lambda: uninstalled(full)[0] == 0)
    check("uninstall removes only its own values; keys and foreign values stay",
          lambda: uninstalled(full)[1].keys == {("HKCU", K64): {r"C:\Other\other.json": (4, 0)}, ("HKCU", K32): {}})
    check("uninstall never deletes a key", lambda: not any(c[0].startswith("DeleteKey") for c in uninstalled(full)[1].calls))
    check("uninstall removes the manifests, keeps the DLLs",
          lambda: sorted(uninstalled(full)[2].files) == sorted(DLLS))
    check("uninstall with no keys present: exit 0, no error, nothing created",
          lambda: (lambda r: r[0] == 0 and r[1].keys == {})(uninstalled({})))
    check("uninstall machine scope leaves HKCU alone",
          lambda: (lambda reg: run(mod, ["uninstall", "--dir", DIR, "--scope", "machine", "--apply"], reg,
                                   FakeFiles())[0] == 0 and reg.keys == full)(FakeReg(full)))

    # --- show is read-only ------------------------------------------------------------------
    shown_keys = {("HKLM", K32): {M32: (4, 0), r"C:\Other\other.json": (4, 0)}, ("HKCU", K64): {M64: (4, 1)}}

    def shown():
        reg = FakeReg(shown_keys)
        rc, out = run(mod, ["show"], reg)
        return rc, out, reg

    check("show exits 0 and writes nothing", lambda: shown()[0] == 0 and shown()[2].writes() == [])
    check("show opens keys with KEY_READ only",
          lambda: all(c[3] == FakeReg.KEY_READ | FakeReg.KEY_WOW64_64KEY for c in shown()[2].calls if c[0] == "OpenKeyEx"))
    check("show lists Open2GPU entries only, with on/off",
          lambda: "2 Open2GPU layer entries" in shown()[1] and "other.json" not in shown()[1] and
          "(off)" in shown()[1] and "(loaded)" in shown()[1])
    check("show reads all four keys",
          lambda: {(c[1], c[2]) for c in shown()[2].calls if c[0] == "OpenKeyEx"} ==
          {(h, k) for h in ("HKCU", "HKLM") for k in (K64, K32)})

    # --- the syntax tree: where writes can happen -------------------------------------------
    funcs = {n.name: n for n in tree.body if isinstance(n, ast.FunctionDef)}      # top level only
    classes = {n.name: n for n in tree.body if isinstance(n, ast.ClassDef)}

    def write_sites():
        sites = set()
        for owner in list(funcs.values()) + list(classes.values()):
            for n in ast.walk(owner):
                if isinstance(n, ast.Call):
                    f = n.func
                    name = f.attr if isinstance(f, ast.Attribute) else getattr(f, "id", "")
                    if name in WRITE_CALLS:
                        sites.add(owner.name)
                    if name == "open" and any(isinstance(a, ast.Constant) and a.value in ("w", "a", "x", "wb")
                                              for a in n.args[1:]):
                        sites.add(owner.name)
        return sites

    check("AST: write calls only in apply_plan and RealFiles", lambda: write_sites() == {"apply_plan", "RealFiles"})
    check("AST: no code at module level besides definitions and the main() call",
          lambda: all(isinstance(n, (ast.Import, ast.ImportFrom, ast.FunctionDef, ast.ClassDef, ast.Assign))
                      or (isinstance(n, ast.Expr) and isinstance(n.value, ast.Constant))
                      or (isinstance(n, ast.If) and ast.unparse(n.test) == "__name__ == '__main__'")
                      for n in tree.body))
    check("AST: no DeleteKey / DeleteKeyEx anywhere",
          lambda: not any(isinstance(n, ast.Attribute) and n.attr in ("DeleteKey", "DeleteKeyEx") for n in ast.walk(tree)))
    check("AST: RealFiles is used only inside main's apply branch (as apply_plan's file backend)",
          lambda: [f.name for f in funcs.values() for n in ast.walk(f)
                   if isinstance(n, ast.Name) and n.id == "RealFiles"] == ["main"])

    def apply_after_guard():
        body = funcs["main"].body
        guard = None
        for i, st in enumerate(body):
            if (isinstance(st, ast.If) and isinstance(st.test, ast.UnaryOp) and isinstance(st.test.op, ast.Not)
                    and ast.unparse(st.test.operand) == "args.apply" and isinstance(st.body[-1], ast.Return)
                    and not st.orelse):
                guard = i
                break
        if guard is None:
            return False
        calls = [i for i, st in enumerate(body) for n in ast.walk(st)
                 if isinstance(n, ast.Call) and getattr(n.func, "id", "") == "apply_plan"]
        callers = {f.name for f in funcs.values() for n in ast.walk(f)
                   if isinstance(n, ast.Call) and getattr(n.func, "id", "") == "apply_plan"}
        return calls and all(i > guard for i in calls) and callers == {"main"}

    check("AST: main calls apply_plan only after 'if not args.apply: ... return'", apply_after_guard)
    check("AST: --apply is a store_true flag (off unless given)",
          lambda: any(isinstance(n, ast.Call) and getattr(n.func, "attr", "") == "add_argument"
                      and any(isinstance(a, ast.Constant) and a.value == "--apply" for a in n.args)
                      and any(k.arg == "action" and k.value.value == "store_true" for k in n.keywords)
                      and not any(k.arg == "default" for k in n.keywords) for n in ast.walk(tree)))

    # --- the real script as a program (this machine is not Windows) --------------------------
    if subprocess_checks:
        def prog(*argv):
            p = subprocess.run([sys.executable, "-I", SCRIPT, *argv], capture_output=True, text=True, timeout=60)
            return p.returncode, p.stdout + p.stderr

        check("program: dry run exits 0 and prints the plan",
              lambda: (lambda r: r[0] == 0 and "DRY RUN" in r[1] and K32 in r[1])(prog("install", "--dir", DIR)))
        check("program: --apply on Linux exits 3 with REFUSED",
              lambda: (lambda r: r[0] == 3 and "REFUSED" in r[1])(prog("install", "--dir", DIR, "--apply")))
        check("program: show on Linux exits 3", lambda: prog("show")[0] == 3)
        check("program: unknown command exits 2", lambda: prog("purge", "--dir", DIR)[0] == 2)
    return results


def _raises(fn, exc):
    try:
        fn()
    except exc:
        return True
    return False


_TMP = []


def _tmp_manifest(layer):
    import tempfile
    fd, path = tempfile.mkstemp(prefix="o2g-layerreg-", suffix=".json")
    with os.fdopen(fd, "w") as f:
        json.dump({"file_format_version": "1.0.0", "layer": layer}, f)
    _TMP.append(path)
    return path


# Each mutant: (label, old text, new text). The old text must occur exactly once.
MUTANTS = [
    ("dry run applies", "    if not args.apply:\n", "    if False:\n"),
    ("apply without the guard", "        return 0\n    try:\n        return apply_plan(",
     "        pass\n    try:\n        return apply_plan("),
    ("32-bit key without WOW6432Node", r'KEY_32 = r"SOFTWARE\WOW6432Node\Khronos', r'KEY_32 = r"SOFTWARE\Khronos'),
    ("both arches into the 64-bit key", 'key = KEY_64 if arch == "64" else KEY_32', "key = KEY_64"),
    ("value data 1 (disabled)", '"data": 0}', '"data": 1}'),
    ("value type REG_SZ", "reg.REG_DWORD", "reg.REG_SZ"),
    ("32-bit registry view", "reg.KEY_SET_VALUE | reg.KEY_WOW64_64KEY", "reg.KEY_SET_VALUE | reg.KEY_WOW64_32KEY"),
    ("hives swapped", '{"user": "HKEY_CURRENT_USER", "machine": "HKEY_LOCAL_MACHINE"}',
     '{"user": "HKEY_LOCAL_MACHINE", "machine": "HKEY_CURRENT_USER"}'),
    ("file format 1.0.0", '"file_format_version": "1.2.1"', '"file_format_version": "1.0.0"'),
    ("bare library_path", 'layer["library_path"] = ".\\\\" + dll', 'layer["library_path"] = dll'),
    ("library_arch fixed 64", 'layer["library_arch"] = arch', 'layer["library_arch"] = "64"'),
    ("missing DLL ignored", "            return 2\n    for s in steps:", "            pass\n    for s in steps:"),
    ("DLL check per step (half written)", '        if s["op"] == "need" and not files.exists(s["path"]):\n'
     '            print(f"REFUSED: {s[\'path\']} is missing; nothing written.")\n            return 2\n    for s in steps:\n',
     '        pass\n    for s in steps:\n        if s["op"] == "need" and not files.exists(s["path"]):\n'
     '            return 2\n'),
    ("uninstall deletes the key", 'reg.DeleteValue(k, s["name"])', 'reg.DeleteKey(hive, s["key"])'),
    ("uninstall crashes on a missing key", "                except FileNotFoundError:\n                    continue\n",
     "                except FileNotFoundError:\n                    raise\n"),
    ("drive-relative allowed", '[A-Za-z]:[\\\\/]|', '[A-Za-z]:|'),
    ("server-only UNC allowed", '[^\\\\/]+[\\\\/][^\\\\/]+)")', '[^\\\\/]+)")'),
    ("relative dir allowed", "if not ABS_WIN_DIR.match(folder):", "if False:"),
    ("dll name unchecked", 'if ntpath.basename(args.dll) != args.dll or not args.dll.lower().endswith(".dll"):', "if False:"),
    ("disable_environment not required", ' or "disable_environment" not in layer', ""),
    ("show lists every value", "if MANIFEST.lower() in name.lower():", "if True:"),
    ("show opens for writing", "reg.KEY_READ | reg.KEY_WOW64_64KEY", "reg.KEY_SET_VALUE | reg.KEY_WOW64_64KEY"),
    ("non-Windows apply not refused", 'if sys.platform != "win32":', 'if sys.platform == "nope":'),
    ("HKCU warning dropped", 'print("note: the loader ignores HKEY_CURRENT_USER', 'pass  # ("note'),
    ("manifest field dropped", '"description", "functions",', '"functions",'),
]


def mutate():
    src = open(SCRIPT, encoding="utf-8").read()
    caught = 0
    for label, old, new in MUTANTS:
        if src.count(old) != 1:
            print(f"BAD MUTANT {label}: text found {src.count(old)} times")
            return 1
        failed = [n for n, ok in checks(src.replace(old, new), subprocess_checks=False) if not ok]
        if failed:
            caught += 1
            print(f"caught   {label}: {failed[0]}")
        else:
            print(f"SURVIVED {label}")
    print(f"{caught}/{len(MUTANTS)} mutants caught")
    return 0 if caught == len(MUTANTS) else 1


def main():
    try:
        if "--mutate" in sys.argv[1:]:
            return mutate()
        results = checks(open(SCRIPT, encoding="utf-8").read())
        for name, ok in results:
            print(("PASS " if ok else "FAIL ") + name)
        bad = sum(1 for _, ok in results if not ok)
        print(f"{len(results) - bad} passed, {bad} failed")
        return 1 if bad else 0
    finally:
        for p in _TMP:
            os.remove(p)


if __name__ == "__main__":
    sys.exit(main())
