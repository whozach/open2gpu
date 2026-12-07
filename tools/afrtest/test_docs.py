#!/usr/bin/env python3
"""Open2GPU: the user docs are real (CPU only).

Checks docs/using-open2gpu.md, docs/troubleshooting.md, docs/glossary.md,
docs/architecture.md, docs/portability.md, docs/rehearsal.md,
docs/acceptance-criteria.md and CONTRIBUTING.md against the code:
  1. every O2G_* name in them is read somewhere: getenv() in core/ or
     tools/afrtest/src, the app's FORK_ENV (what it sends to the DXVK build),
     os.environ in the Python tools or ${...} in the shell tools under tools/,
     or, when O2G_FORK_SRC points at a DXVK build checkout, its getEnvVar();
     and the "read by" claims hold (the DXVK-build names are in FORK_ENV,
     O2G_PACER_DIV is not; the afrtest names are in the C++ getenv set);
  2. every --option is in `afrtest --help` or `o2g_simrun --help`, except a
     short list of other tools' options, each only on a line that names its
     tool, and the options of the rehearsal and report scripts, each found in
     that script's source;
  3. every documented afrtest and o2g_simrun command line parses (run as
     `--print-config <args>`, exit 0; --list lines are skipped);
  4. documented values and defaults, read back with --print-config;
  5. the app's dry run (`tools/app/open2gpu env <profile>`, temporary XDG
     folders) prints what the docs say, and nothing O2G_* when a profile is off;
  6. every relative link and #anchor resolves;
  7. quoted figures appear in the result file they are cited from;
  8. no maintainer-specific text (PCI addresses, home paths, monitor names)
     and no patent or legal wording (the README carries the one sentence);
  9. the pre-registered numbers in docs/acceptance-criteria.md (table
     "Numbers") are exactly the constants in tools/afrtest/p1b_report.py.

afrtest runs only with --print-config first (exits after parsing, touches no
GPU) and with the Vulkan loader pointed at no driver as a second guard.

Usage: tools/afrtest/test_docs.py [AFRTEST]
SPDX-License-Identifier: MIT
"""
import ast
import os
import re
import shlex
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
B = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build", "afrtest", "afrtest")
DOCS = ["docs/using-open2gpu.md", "docs/troubleshooting.md", "docs/glossary.md",
        "docs/architecture.md", "docs/portability.md", "docs/rehearsal.md", "docs/acceptance-criteria.md",
        "docs/title-profiles.md", "CONTRIBUTING.md"]
SIM = os.path.join(os.path.dirname(B), "o2g_simrun")

NO_DRIVER = {"VK_DRIVER_FILES": "/nonexistent/o2g-none.json", "VK_ICD_FILENAMES": "/nonexistent/o2g-none.json",
             "VK_LOADER_LAYERS_DISABLE": "~all~", "VK_INSTANCE_LAYERS": "", "DISABLE_LAYER_NV_OPTIMUS_1": "1"}
BASE_ENV = {k: v for k, v in os.environ.items() if not k.startswith("O2G_")}
BASE_ENV.update(NO_DRIVER)

# Names the docs say the DXVK build reads / does not read / afrtest reads.
DXVK_READS = {"O2G_AFR", "O2G_SPLIT", "O2G_PACER", "O2G_PACER_HZ", "O2G_GPU1", "O2G_CROSS"}
DXVK_NOT_YET = {"O2G_PACER_DIV"}
AFRTEST_READS = {"O2G_PACER", "O2G_PACER_HZ", "O2G_PACER_DIV", "O2G_GPU0", "O2G_GPU1"}

# Options of other tools quoted in the docs: option -> tool named on the same line.
OTHER_TOOL_OPTS = {"--summary": "vulkaninfo", "--query-gpu": "nvidia-smi", "--format": "nvidia-smi",
                   "--build": "cmake", "--test-dir": "ctest", "--minutes": "o2g_soak",
                   "--seeds": "o2g_split_property_tests", "--cases": "test_reader_fuzz", "--seed": "test_reader_fuzz",
                   "--history": "prepush-scan"}
# Options of the repo's Python tools quoted in the docs: option -> the source files that must have it.
SCRIPT_OPTS = {"--allow-simulated": ["tools/afrtest/p1b_report.py", "tools/afrtest/frame_log_analysis.py"],
               "--verdict": ["tools/afrtest/p1b_report.py"], "--runs-root": ["core/profile/o2g_profile.cpp"],
               "--budget-mib": ["core/profile/o2g_profile.cpp"], "--into": ["core/profile/o2g_profile.cpp"],
               "--exe": ["core/profile/o2g_profile.cpp"], "--api": ["core/profile/o2g_profile.cpp"],
               "--run": ["core/profile/o2g_profile.cpp"], "--id": ["core/profile/o2g_profile.cpp"],
               "--name": ["core/profile/o2g_profile.cpp"], "--tested": ["core/profile/o2g_profile.cpp"],
               "--out": ["core/profile/o2g_profile.cpp"],
               "--simrun": ["tools/afrtest/rehearse.py"], "--parts": ["tools/afrtest/rehearse.py"],
               "--repeats": ["tools/afrtest/rehearse.py"], "--realtime": ["tools/afrtest/rehearse.py"],
               "--help": ["tools/afrtest/src/simrun.cpp"]}

# (doc, figure as written, source doc it is cited from)
FIGURES = [
    ("using-open2gpu.md", "1.63-1.66x", "P1-RESULTS.md"),
    ("using-open2gpu.md", "1.87-2.25x", "P1-RESULTS.md"),
    ("using-open2gpu.md", "0.023-0.031", "P1-RESULTS.md"),
    ("using-open2gpu.md", "2.55-2.59", "P1-RESULTS.md"),
    ("using-open2gpu.md", "28.9", "P1b-RESULTS.md"),
    ("using-open2gpu.md", "24.1", "P1b-RESULTS.md"),
    ("using-open2gpu.md", "82.5", "tick-pacing.md"),
    ("troubleshooting.md", "331.0", "P1b-RESULTS.md"), ("troubleshooting.md", "325.2", "P1b-RESULTS.md"),
    ("troubleshooting.md", "454.7", "P1b-RESULTS.md"), ("troubleshooting.md", "202.2", "P1b-RESULTS.md"),
    ("troubleshooting.md", "482.1", "P1b-RESULTS.md"), ("troubleshooting.md", "275.3", "P1b-RESULTS.md"),
    ("troubleshooting.md", "220.5", "P1b-RESULTS.md"), ("troubleshooting.md", "217.4", "P1b-RESULTS.md"),
    ("troubleshooting.md", "347.7", "P1b-RESULTS.md"), ("troubleshooting.md", "177.2", "P1b-RESULTS.md"),
    ("troubleshooting.md", "343.4", "P1b-RESULTS.md"), ("troubleshooting.md", "258.8", "P1b-RESULTS.md"),
    ("troubleshooting.md", "166.8", "P1b-RESULTS.md"), ("troubleshooting.md", "165.0", "P1b-RESULTS.md"),
    ("troubleshooting.md", "271.3", "P1b-RESULTS.md"), ("troubleshooting.md", "225.2", "P1b-RESULTS.md"),
    ("troubleshooting.md", "270.0", "P1b-RESULTS.md"), ("troubleshooting.md", "196.8", "P1b-RESULTS.md"),
    ("troubleshooting.md", "85-90", "P1b-RESULTS.md"),
    ("troubleshooting.md", "121.2", "tick-pacing.md"),
    ("troubleshooting.md", "2.06", "link-gen2-dip.md"), ("troubleshooting.md", "8.1", "link-gen2-dip.md"),
    ("glossary.md", "6 GB/s", "P1-RESULTS.md"),
]

fails = 0
checks = 0


def check(ok, what):
    global fails, checks
    checks += 1
    if not ok:
        fails += 1
        print(f"FAIL {what}")
    return ok


def read(rel):
    with open(os.path.join(ROOT, rel), encoding="utf-8") as f:
        return f.read()


def afrtest(args, extra_env=None, binary=None):
    env = dict(BASE_ENV)
    env.update(extra_env or {})
    p = subprocess.run([binary or B, "--print-config"] + args, env=env, capture_output=True, timeout=10)
    return p.returncode, p.stdout.decode(errors="replace").strip(), p.stderr.decode(errors="replace")


def config(line):
    t = line.split()
    return dict(zip(t[0::2], t[1::2])) if line.startswith("pacer ") else {}


def slug(heading):
    s = heading.strip().lower()
    s = re.sub(r"[^\w\- ]", "", s)
    return s.replace(" ", "-")


def anchors(text):
    return {slug(m.group(1)) for m in re.finditer(r"^#+\s+(.*)$", text, re.M)}


if not os.access(B, os.X_OK):
    print(f"afrtest not found: {B}")
    sys.exit(1)

texts = {d: read(d) for d in DOCS}
alltext = "\n".join(texts.values())

# 1. environment names
cpp_names = set()
for top in ("core", "tools/afrtest/src"):
    for dp, _, fs in os.walk(os.path.join(ROOT, top)):
        for f in fs:
            if f.endswith((".cpp", ".h")):
                src = open(os.path.join(dp, f), encoding="utf-8", errors="replace").read()
                for call in re.findall(r"getenv\(([^;]*?)\)", src):
                    cpp_names.update(re.findall(r'"(O2G_[A-Z0-9_]+)"', call))
prof = ast.parse(read("tools/app/o2gapp/profiles.py"))
fork_env = set()
for node in prof.body:
    if isinstance(node, ast.Assign) and any(getattr(t, "id", "") == "FORK_ENV" for t in node.targets):
        fork_env = set(ast.literal_eval(node.value))
check(fork_env, "app FORK_ENV found")
fork_names = None
fork_src = os.environ.get("O2G_FORK_SRC", "")
if fork_src:
    fork_names = set()
    for dp, _, fs in os.walk(os.path.join(fork_src, "src")):
        for f in fs:
            if f.endswith((".cpp", ".h")):
                src = open(os.path.join(dp, f), encoding="utf-8", errors="replace").read()
                fork_names.update(re.findall(r'getEnvVar\(\s*"(O2G_[A-Z0-9_]+)"', src))
    check(fork_names, f"DXVK build source has O2G getEnvVar calls ({fork_src})")

doc_names = set(re.findall(r"\bO2G_[A-Z0-9_]+\b", alltext))
tool_names = set()  # read by the Python and shell tools
for dp, dn, fs in os.walk(os.path.join(ROOT, "tools")):
    dn[:] = [x for x in dn if x not in ("__pycache__", "test", "tests")]
    for f in fs:
        if f.endswith((".py", ".sh")) and not f.startswith("test_"):
            src = open(os.path.join(dp, f), encoding="utf-8", errors="replace").read()
            tool_names.update(re.findall(r'environ(?:\.get\(|\[)\s*"(O2G_[A-Z0-9_]+)"', src))
            tool_names.update(re.findall(r'getenv\(\s*"(O2G_[A-Z0-9_]+)"', src))
            tool_names.update(re.findall(r'\$\{(O2G_[A-Z0-9_]+)', src))
known = cpp_names | fork_env | tool_names | (fork_names or set())
for n in sorted(doc_names):
    check(n in known, f"{n} is in the docs but read nowhere (C++ getenv, app FORK_ENV, DXVK build)")
for n in sorted(DXVK_READS):
    check(n in doc_names, f"{n} documented")
    check(n in fork_env, f"{n}: docs say the DXVK build reads it, app FORK_ENV does not send it")
    if fork_names is not None:
        check(n in fork_names, f"{n}: docs say the DXVK build reads it, its source does not")
for n in sorted(DXVK_NOT_YET):
    check(n not in fork_env, f"{n}: docs say the DXVK build does not read it yet, but the app sends it")
    if fork_names is not None:
        check(n not in fork_names, f"{n}: docs say the DXVK build does not read it yet, but it does")
for n in sorted(AFRTEST_READS):
    check(n in cpp_names, f"{n}: docs say afrtest reads it, no getenv in core/afrtest")

# 2. options
hp = subprocess.run([B, "--help"], env=BASE_ENV, capture_output=True, timeout=10)
helptext = hp.stdout.decode(errors="replace")
check(hp.returncode == 0 and "--print-config" in helptext, "afrtest --help")
help_opts = set(re.findall(r"(?<![\w-])(--[a-z][a-z0-9-]*)", helptext))
sp = subprocess.run([SIM, "--help"], env=BASE_ENV, capture_output=True, timeout=10)
simhelp = sp.stdout.decode(errors="replace")
check(sp.returncode == 0 and "SIMULATED" in simhelp and "--sim-realtime" in simhelp, "o2g_simrun --help")
help_opts |= set(re.findall(r"(?<![\w-])(--[a-z][a-z0-9-]*)", simhelp))
for opt, srcs in SCRIPT_OPTS.items():
    for src in srcs:
        check(opt in read(src), f"{opt}: the docs say {src} takes it, its source does not")
for d, t in texts.items():
    for line in t.splitlines():
        for opt in re.findall(r"(?<![\w-])(--[a-z][a-z0-9-]*)", line):
            if opt in OTHER_TOOL_OPTS:
                check(OTHER_TOOL_OPTS[opt] in line, f"{d}: {opt} on a line without {OTHER_TOOL_OPTS[opt]}")
            elif opt in SCRIPT_OPTS:
                pass  # checked against the script's source above
            else:
                check(opt in help_opts, f"{d}: {opt} is not an afrtest option")

# 3. documented afrtest command lines
cmds = 0
for d, t in texts.items():
    for block in re.findall(r"```[a-z]*\n(.*?)```", t, re.S):
        for line in block.splitlines():
            line = line.split("#", 1)[0].strip()
            if not line.startswith(("build/afrtest/afrtest", "build/afrtest/o2g_simrun")):
                continue
            argv = shlex.split(line)[1:]
            if "--list" in argv:
                continue  # would open the Vulkan instance
            cmds += 1
            rc, out, err = afrtest(argv, binary=SIM if line.startswith("build/afrtest/o2g_simrun") else None)
            c = config(out)
            check(rc == 0 and c, f"{d}: `{line}` -> rc {rc} {err.strip()[:120]}")
            if "--gpus" in argv and c:
                check(c.get("gpus") == "2" and c.get("pacer") == "tick", f"{d}: `{line}` default config {out}")
check(cmds >= 2, f"found documented afrtest commands ({cmds})")

# 4. documented values and defaults
two = ["--gpus", "gpu0,gpu1", "--steps", "584"]
rc, out, _ = afrtest(two)
c = config(out)
check(rc == 0 and c.get("pacer") == "tick", f"default pacer with 2 GPUs is tick: {out}")
check(c.get("tick_hz") == "165.000", f"default tick rate 165: {out}")
check(c.get("tick_div") == "1", f"default tick divisor 1: {out}")
rc, out, _ = afrtest(["--gpu", "gpu1"])
check(rc == 0 and config(out).get("pacer") == "off", f"default pacer with 1 GPU is off: {out}")
for v in ("tick", "ema", "off"):
    rc, out, _ = afrtest(two, {"O2G_PACER": v})
    check(rc == 0 and config(out).get("pacer") == v, f"O2G_PACER={v}: {out}")
    rc, out, _ = afrtest(two + ["--pacer", v])
    check(rc == 0 and config(out).get("pacer") == v, f"--pacer {v}: {out}")
for v, want in (("1", "1.000"), ("144", "144.000"), ("165", "165.000"), ("1000", "1000.000")):
    rc, out, _ = afrtest(two, {"O2G_PACER_HZ": v})
    check(rc == 0 and config(out).get("tick_hz") == want, f"O2G_PACER_HZ={v}: {out}")
for v in ("0", "1001"):
    rc, _, _ = afrtest(two, {"O2G_PACER_HZ": v})
    check(rc == 2, f"O2G_PACER_HZ={v} rejected (docs: 1..1000)")
for v in range(1, 9):
    rc, out, _ = afrtest(two, {"O2G_PACER_DIV": str(v)})
    check(rc == 0 and config(out).get("tick_div") == str(v), f"O2G_PACER_DIV={v}: {out}")
    rc, out, _ = afrtest(two + ["--tick-div", str(v)])
    check(rc == 0 and config(out).get("tick_div") == str(v), f"--tick-div {v}: {out}")
for v in ("0", "9"):
    rc, _, _ = afrtest(two, {"O2G_PACER_DIV": v})
    check(rc == 2, f"O2G_PACER_DIV={v} rejected (docs: 1..8)")
for v in ("2:3", "1:1", "64:64", "1:64", "auto"):
    rc, _, _ = afrtest(two + ["--split", v])
    check(rc == 0, f"--split {v} accepted")
for v in ("0:1", "65:1", "2"):
    rc, _, _ = afrtest(two + ["--split", v])
    check(rc == 2, f"--split {v} rejected (docs: 1..64 each)")

# 5. the app's dry run
APP = os.path.join(ROOT, "tools", "app", "open2gpu")


def app_env(profile_toml):
    with tempfile.TemporaryDirectory(prefix="o2g-docs-") as tmp:
        pd = os.path.join(tmp, "config", "open2gpu", "profiles")
        os.makedirs(pd)
        with open(os.path.join(pd, "demo.toml"), "w") as f:
            f.write(profile_toml)
        env = {k: v for k, v in BASE_ENV.items() if k not in ("O2G_GPU_GUARD", "O2G_GPU_STOP_FILE")}
        for k, sub in (("XDG_CONFIG_HOME", "config"), ("XDG_STATE_HOME", "state"), ("XDG_DATA_HOME", "data"),
                       ("XDG_CACHE_HOME", "cache"), ("XDG_RUNTIME_DIR", "run")):
            env[k] = os.path.join(tmp, sub)
        p = subprocess.run([sys.executable, APP, "env", "demo"], env=env, capture_output=True, timeout=30)
        out = p.stdout.decode(errors="replace")
        return p.returncode, dict(l.split("=", 1) for l in out.splitlines() if "=" in l), p.stderr.decode()


HEAD = 'name = "Demo Game"\nkind = "wine"\nexe = "/games/Demo/Demo.exe"\n'
rc, e, err = app_env(HEAD)  # profile defaults
check(rc == 0, f"app env (defaults) rc {rc} {err.strip()[:200]}")
for k, v in (("O2G_AFR", "afr"), ("O2G_SPLIT", "2:3"), ("O2G_PACER", "tick"), ("O2G_CROSS", "link"),
             ("DXVK_CONFIG", "dxgi.maxFrameLatency = 2")):
    check(e.get(k) == v, f"app default profile: {k}={e.get(k)!r}, docs say {v!r}")
check("O2G_PACER_HZ" not in e, "app: tick rate 0 and no display rate -> no O2G_PACER_HZ")
check("O2G_PACER_DIV" not in e, "app does not send O2G_PACER_DIV")
rc, e, _ = app_env(HEAD + 'enabled = true\nsplit = "2:3"\npacer = "tick"\npacer_hz = 165\n'
                   'frames_in_flight = 3\ncross = "staging"\n')
check(rc == 0 and e.get("O2G_PACER_HZ") == "165", f"app: pacer_hz 165 -> O2G_PACER_HZ=165 ({e.get('O2G_PACER_HZ')})")
check(e.get("O2G_CROSS") == "staging", "app: cross staging")
check(e.get("DXVK_CONFIG") == "dxgi.maxFrameLatency = 3", "app: frames in flight -> dxgi.maxFrameLatency")
for v in ("tick", "ema", "off"):
    rc, e, _ = app_env(HEAD + f'pacer = "{v}"\n')
    check(rc == 0 and e.get("O2G_PACER") == v, f"app: pacer {v} -> O2G_PACER={e.get('O2G_PACER')}")
rc, e, _ = app_env(HEAD + "enabled = false\n")
check(rc == 0, "app env (profile off)")
check(not [k for k in e if k.startswith("O2G_")], f"app: profile off sets no O2G_* ({sorted(e)})")
check("dxgi=b" in e.get("WINEDLLOVERRIDES", ""), "app: profile off does not load the DXVK build")

# 6. links and anchors
for d, t in texts.items():
    for target in re.findall(r"\]\(([^)\s]+)\)", t):
        if re.match(r"[a-z]+://", target):
            continue
        path, _, frag = target.partition("#")
        full = os.path.normpath(os.path.join(ROOT, os.path.dirname(d), path)) if path else os.path.join(ROOT, d)
        if not check(os.path.exists(full), f"{d}: link {target} -> missing {os.path.relpath(full, ROOT)}"):
            continue
        if frag:
            check(frag in anchors(open(full, encoding="utf-8").read()), f"{d}: anchor {target} not found")

# 7. figures appear in their source
for d, fig, src in FIGURES:
    check(fig in texts["docs/" + d], f"{d}: figure {fig} no longer in the doc (update FIGURES)")
    check(fig in read("docs/" + src), f"{d}: figure {fig} is not in {src}")

# 8. nothing maintainer-specific, no patent or legal wording
for d, t in texts.items():
    for pat, what in ((r"\b[0-9a-fA-F]{2}:[0-9a-fA-F]{2}\.[0-7]\b", "a PCI address"), (r"/home/|~/", "a home path"),
                      (r"\bDP-\d\b|\bHDMI-A-\d\b", "a monitor name"),
                      (r"(?i)patent|infring|licen[cs]e|legal|lawsuit", "patent or legal wording")):
        for m in re.finditer(pat, t):
            check(False, f"{d}: {what}: {m.group(0)!r}")

# 9. the pre-registered numbers: the doc's table "Numbers" = the constants in p1b_report.py
sys.path.insert(0, os.path.join(ROOT, "tools", "afrtest"))
import p1b_report  # noqa: E402
ac = texts["docs/acceptance-criteria.md"]
sec = ac.split("\n## Numbers", 1)[1].split("\n## ", 1)[0] if "\n## Numbers" in ac else ""
table = dict(re.findall(r"^\| `(\w+)` \| ([^|]+?) \|$", sec, re.M))
code = {"PAIRS": p1b_report.PAIRS, "MAX_REPLACE": p1b_report.MAX_REPLACE, "MIN_FRAMES": p1b_report.MIN_FRAMES,
        "COSTS": ", ".join(p1b_report.COSTS)}
code.update(p1b_report.PREREG_NUMBERS)
check(set(table) == set(code), f"acceptance-criteria.md Numbers: names {sorted(set(table) ^ set(code))} differ from the code")
for k, v in code.items():
    if k in table:
        same = table[k] == v if isinstance(v, str) else abs(float(table[k]) - float(v)) < 1e-12
        check(same, f"acceptance-criteria.md: {k} = {table[k]} in the doc, {v} in p1b_report.py")
check(p1b_report.PREREG in ac.split("\n", 1)[0], f"acceptance-criteria.md title names {p1b_report.PREREG}")
# ... and its table "Definitions" = PREREG_RULES
dsec = ac.split("\n## Definitions", 1)[1].split("\n## ", 1)[0] if "\n## Definitions" in ac else ""
dtable = dict(re.findall(r"^\| `(\w+)` \| ([^|]+?) \|$", dsec, re.M))
check(dtable and set(dtable) == set(p1b_report.PREREG_RULES),
      f"acceptance-criteria.md Definitions: names {sorted(set(dtable) ^ set(p1b_report.PREREG_RULES))} differ from the code")
for k, v in p1b_report.PREREG_RULES.items():
    if k in dtable:
        check(dtable[k] == v, f"acceptance-criteria.md: {k} = {dtable[k]} in the doc, {v} in p1b_report.py")

print(f"docs check: {len(DOCS)} docs, {len(doc_names)} O2G names, {cmds} afrtest commands, "
      f"{len(FIGURES)} figures, {len(table)} pre-registered numbers, fork source {'checked' if fork_names is not None else 'not given'}; "
      f"{checks} checks, {fails} failed")
sys.exit(1 if fails else 0)
