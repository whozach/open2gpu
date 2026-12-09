#!/usr/bin/env python3
"""Open2GPU: the GPU sampling policy of the runner scripts (docs/nvml-policy.md), CPU only.

Runs the real runners (run_f5.sh and run_p1b_common.sh's run(), tools/bench/run-afr-compare.sh) with:
  - the real bench code (tools/bench/o2gbench), loaded in a wrapper that points it at the fake NVML
    library (core/link/tests/fake_nvml.cpp, counts every call per device) and a fake sysfs with two GPUs;
  - a fake nvidia-smi first on PATH (every call is logged; one without `-i 0` asks both GPUs);
  - a fake GPU guard that, like a typical guard script, makes one nvidia-smi query per check unless GUARD_NVML=0;
  - a fake afrtest that writes a frame file and touches nothing.
Every NVML call and nvidia-smi query lands in one log. Checks: the default run makes 0 calls of any kind
(0 to GPU1); the GPU_SAMPLING_CLEARED gate refuses rates it has not cleared with exit 2 and 0 calls;
nothing but none while the stop file exists; GUARD_NVML is 0 under none; the guard's query is kept
GPU_SAMPLING s away from the sampler; GPU1_IN_VM / GPU1_VM_ONLY next to the stop file refuses with exit 2
before anything starts (no run folder), and one that appears mid-series stops it (exit 3). No GPU, no driver: the real libnvidia-ml is never loaded.
The two-GPU gates (pair_tests): with the markers gone a series starts only with a pair idle flag of this boot (kind=pair-idle,
<= 3600 s old), idle-flag.sh check-pair and pair-refuse.sh PAIR_STAGE=full all passing (fakes that log their calls; each asked
once, before the guard), for run_p1b_common.sh and the claim runners run_f5.sh, run_split_claim.sh, run_pacer_compare.sh.
O2G_TEST_PAIR_TOOLS=<testing folder>/tools also runs them against copies of the real tools (fixed boot id, clock, empty /proc).

Usage: tools/afrtest/test_runners.py [--keep DIR] | --mutants-only (break the pair gate in a copy, MUTANTS; every one must fail)
SPDX-License-Identifier: MIT
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RROOT = os.environ.get("O2G_TEST_RUNNER_ROOT") or ROOT      # the runner scripts under test (a mutated copy in --mutants-only)
PAIR_ONLY = os.environ.get("O2G_TEST_PAIR_ONLY") == "1"
sys.path.insert(0, os.path.join(ROOT, "tools", "bench", "tests"))
sys.path.insert(0, os.path.join(ROOT, "tools", "bench"))
import fake_nvml_lib  # noqa: E402
from test_bench import fake_sysfs  # noqa: E402

FAIL = 0
CHECKS = 0


def check(cond, what):
    global FAIL, CHECKS
    CHECKS += 1
    if not cond:
        FAIL += 1
    print(("ok   " if cond else "FAIL ") + what)


# The bench under test: the real o2gbench CLI with the fake NVML library; logs the calls per GPU on exit.
BENCH = r'''#!/usr/bin/env python3
import os, sys, time
sys.path.insert(0, os.path.join(os.environ["O2G_TEST_ROOT"], "tools", "bench"))
sys.path.insert(0, os.path.join(os.environ["O2G_TEST_ROOT"], "tools", "bench", "tests"))
os.environ["O2G_NVML_LIBRARY"] = os.environ["O2G_TEST_FAKE_NVML"]      # never the real library
assert os.environ.get("O2G_SYS_PCI"), "fake sysfs missing"
import fake_nvml_lib
from test_bench import GPU0_PCI, GPU1_PCI
from o2gbench import cli
fake = fake_nvml_lib.FakeNvmlLib(os.environ["O2G_TEST_FAKE_NVML"])
fake.reset(); fake.add(GPU0_PCI, 5, 16); fake.add(GPU1_PCI, 4, 4)
argv = sys.argv[1:]
for i, x in enumerate(argv[:-1]):                     # keep the test short; the runners' idle phase is seconds
    if x == "--idle-seconds" and "--" not in argv[:i]:
        argv[i + 1] = "0.2"
log = open(os.environ["O2G_TEST_LOG"], "a")
help_only = "--help" in argv[:argv.index("--")] if "--" in argv else "--help" in argv
sub = argv[0] if argv else "?"
if not help_only:
    log.write(f"{time.time():.3f} bench-start {sub} {' '.join(argv[1:argv.index('--')] if '--' in argv else argv[1:])}\n"); log.flush()
try:
    cli.main(argv)
finally:
    if not help_only:
        log.write(f"{time.time():.3f} bench-end {sub} init={fake.init_calls()} gpu0={fake.calls(GPU0_PCI)} "
                  f"gpu1={fake.calls(GPU1_PCI)}\n")
    log.close()
'''

SMI = '''#!/usr/bin/env bash
# fake nvidia-smi: logs the call; one without -i/--id asks every GPU
echo "$(date +%s.%N | cut -c1-14) nvidia-smi $*" >> "$O2G_TEST_LOG"
echo "0, 00000000:01:00.0, GPU"; echo "1, 00000000:07:00.0, GPU"
'''

GUARD = '''#!/usr/bin/env bash
# fake GPU guard: like a typical guard script, one nvidia-smi query over both GPUs per check unless GUARD_NVML=0
echo "$(date +%s.%N | cut -c1-14) guard $1 GUARD_NVML=${GUARD_NVML:-unset} GUARD_NVML_GAP=${GUARD_NVML_GAP:-unset}" >> "$O2G_TEST_LOG"
mkdir -p "$2"
if [ "${GUARD_NVML:-1}" != 0 ]; then nvidia-smi --query-gpu=index,pci.bus_id,name --format=csv,noheader > /dev/null; fi
# the guard's noise class (O2G_FAKE_NOISE=1): flip-timeout lines -> guard.noise, rc unchanged
if [ "$1" = post ] && [ "${O2G_FAKE_NOISE:-0}" = 1 ]; then echo "nvidia-modeset: ERROR: GPU:0: Flip event timeout on head 0" > "$2/guard.noise"; fi
exit 0
'''

AFRTEST = r'''#!/usr/bin/env python3
import os, sys, time
a = sys.argv[1:]
with open(os.environ["O2G_TEST_LOG"], "a") as f:
    f.write(f"{time.time():.3f} afrtest {' '.join(a)}\n")
if "--help" in a:
    print("usage: afrtest [--gpu gpuN | --gpus gpu0,gpu1 (afr: both GPUs)] ..."); sys.exit(0)
if "--target-ms" in a:
    print("calibrate: using steps 77"); sys.exit(0)
out = a[a.index("--out") + 1] if "--out" in a else None
two = "--gpus" in a
t0 = time.monotonic_ns()
time.sleep(0.25)
if out:
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "frames.csv"), "w") as f:
        f.write("frame,present_ns,gpu\n")
        for i in range(40):
            f.write(f"{i},{t0 + i * 6_000_000},{(i % 2) if two else 0}\n")
print("result: fake afrtest, 40 frames")
'''


# Fakes of the testing folder's two-GPU gates (the real ones: testing/tools/idle-flag.sh check-pair and pair-refuse.sh;
# O2G_TEST_PAIR_TOOLS=DIR runs the pair-gate section against copies of the real ones too). Each logs its call and exits
# with the number in <its name>.rc next to it (default 0).
GATE = '''#!/usr/bin/env bash
n=$(basename "$0" .sh)
echo "$(date +%s.%N | cut -c1-14) gate-$n PAIR_STAGE=${PAIR_STAGE:-unset} RUN_KIND=${RUN_KIND:-unset} $*" >> "$O2G_TEST_LOG"
rc=$(cat "$0.rc" 2>/dev/null || echo 0)
[ "$rc" = 0 ] && echo "fake $n: allowed" || echo "REFUSED (fake $n): rc $rc"
exit "$rc"
'''
BOOT = "11111111-2222-3333-4444-555555555555"
NOW = 2000000000


def pair_flag(kind="pair-idle", boot=BOOT, age=60, max_age=3600, extra=""):
    lines = [f"kind={kind}" if kind is not None else "", f"boot_id={boot}" if boot is not None else "",
             f"created_epoch={NOW - age}" if age is not None else "", f"max_age_s={max_age}" if max_age is not None else ""]
    return "\n".join(x for x in lines if x) + "\n" + extra


def write(path, text, mode=0o755):
    with open(path, "w") as f:
        f.write(text)
    os.chmod(path, mode)


class Env:
    def __init__(self, base, fake_nvml):
        self.base = base
        self.bin = os.path.join(base, "bin")
        self.testing = os.path.join(base, "testing")
        os.makedirs(self.bin)
        os.makedirs(os.path.join(self.testing, "tools"))
        write(os.path.join(self.bin, "nvidia-smi"), SMI)
        write(os.path.join(self.bin, "bench"), BENCH)
        write(os.path.join(self.bin, "afrtest"), AFRTEST)
        self.guard = os.path.join(self.testing, "tools", "guard")
        write(self.guard, GUARD)
        self.stop = os.path.join(self.testing, "GPU_STOP")
        self.cleared = os.path.join(self.testing, "GPU_SAMPLING_CLEARED")
        self.in_vm = os.path.join(self.testing, "GPU1_IN_VM")
        self.vm_only = os.path.join(self.testing, "GPU1_VM_ONLY")
        self.flag = os.path.join(self.testing, "IDLE_PAIR_READY")
        self.idle_tool = os.path.join(self.testing, "tools", "idle-flag.sh")
        self.pair_tool = os.path.join(self.testing, "tools", "pair-refuse.sh")
        self.boot_file = os.path.join(base, "boot_id")
        write(self.boot_file, BOOT + "\n", 0o644)
        self.sys_pci = fake_sysfs(os.path.join(base, "sysfs"))
        self.fake_nvml = fake_nvml
        self.n = 0

    def gates(self, idle_rc=0, pair_rc=0):
        """The fake two-GPU gates, each exiting with the given code (None: the tool is missing)."""
        for tool, rc in ((self.idle_tool, idle_rc), (self.pair_tool, pair_rc)):
            for p in (tool, tool + ".rc"):
                if os.path.exists(p):
                    os.remove(p)
            if rc is not None:
                write(tool, GATE)
                write(tool + ".rc", f"{rc}\n", 0o644)

    def reset(self, stop=False, cleared=None, vm=None, flag=None):
        """flag: the IDLE_PAIR_READY text (default: a valid pair flag of this boot, 60 s old; "" = no flag)."""
        for p in (self.stop, self.cleared, self.in_vm, self.vm_only, self.flag):
            if os.path.exists(p):
                os.remove(p)
        self.gates()
        flag = pair_flag() if flag is None else flag
        if flag:
            write(self.flag, flag, 0o644)
        if stop:
            write(self.stop, "test\n", 0o644)
        if vm:
            write(vm, "test\n", 0o644)
        if cleared is not None:
            write(self.cleared, cleared, 0o644)

    def run(self, cmd, extra_env=None, timeout=300):
        self.n += 1
        log = os.path.join(self.base, f"calls-{self.n}.log")
        open(log, "w").close()
        env = {k: v for k, v in os.environ.items()
               if not k.startswith(("GPU_SAMPLING", "GUARD_NVML", "O2G_", "VK_", "PACER", "SPLITS", "RUN_KIND", "PAIR_STAGE",
                                    "BOOTIDF", "NOWF", "RESDIR", "IDLE_", "BOOT_ID_FILE", "PROCDIR", "REPEATS", "FIRST", "PARTS"))}
        env.update({
            "PATH": self.bin + os.pathsep + env.get("PATH", ""),
            "O2G_TEST_LOG": log, "O2G_TEST_ROOT": ROOT, "O2G_TEST_FAKE_NVML": self.fake_nvml,
            "O2G_NVML_LIBRARY": self.fake_nvml, "O2G_SYS_PCI": self.sys_pci,
            "O2G_BENCH": os.path.join(self.bin, "bench"), "O2G_AFRTEST": os.path.join(self.bin, "afrtest"),
            "O2G_GUARD": self.guard, "O2G_STOP_FILE": self.stop, "O2G_GPU_STOP_FILE": self.stop,
            "IDLE_GAP": "0", "RAMP_S": "0",
            "O2G_BOOT_ID_FILE": self.boot_file, "O2G_NOW_EPOCH": str(NOW),
            "O2G_PRERUN": ":",   # what run-queue.sh --pair --quiet sets (its quiet gate); a timing series needs one
            # a path that reached a Vulkan driver would fail, not touch a GPU
            "VK_DRIVER_FILES": "/nonexistent/o2g-none.json", "VK_ICD_FILENAMES": "/nonexistent/o2g-none.json",
            "VK_LOADER_LAYERS_DISABLE": "~all~",
        })
        env.update(extra_env or {})
        env = {k: v for k, v in env.items() if v is not None}     # None: unset it
        real = os.path.join(ROOT, "build", "afrtest", "afrtest")
        assert real not in cmd and env["O2G_AFRTEST"] != real, "the test never starts the real afrtest"
        t = time.time()
        p = subprocess.run(cmd, env=env, cwd=self.base, capture_output=True, text=True, timeout=timeout)
        return Result(p.returncode, p.stdout + p.stderr, open(log).read(), time.time() - t)


class Result:
    def __init__(self, rc, out, log, secs):
        self.rc, self.out, self.log, self.secs = rc, out, log, secs
        lines = log.splitlines()
        self.bench_runs = [l for l in lines if " bench-start run " in l]
        ends = [dict(kv.split("=") for kv in l.split()[3:]) for l in lines if " bench-end " in l]
        self.init = sum(int(e["init"]) for e in ends)
        self.gpu0 = sum(int(e["gpu0"]) for e in ends)
        self.gpu1_bench = sum(int(e["gpu1"]) for e in ends)
        self.smi = [l for l in lines if " nvidia-smi " in l]
        self.smi_all = [l for l in self.smi if not any(x in l.split() for x in ("-i", "--id"))]
        self.gpu1 = self.gpu1_bench + len(self.smi_all)     # every NVML call that reached GPU1
        self.guard = [l for l in lines if " guard " in l]

    def nvml_total(self):
        return self.init + self.gpu0 + self.gpu1_bench + len(self.smi)

    def describe(self):
        return (f"rc {self.rc}, bench runs {len(self.bench_runs)}, NVML init {self.init} gpu0 {self.gpu0} "
                f"gpu1 {self.gpu1}, nvidia-smi {len(self.smi)}, guard calls {len(self.guard)}, {self.secs:.1f} s")


def refused(e, r, what):
    """Refused before anything: exit 2, no guard, no bench run, no NVML call, no nvidia-smi."""
    check(r.rc == 2 and r.nvml_total() == 0 and not r.guard and not r.bench_runs and "refused" in r.out,
          f"{what}: refused, {r.describe()}")


def gate_calls(r, name):
    return [l for l in r.log.splitlines() if f" gate-{name} " in l]


def pair_tests(e, tmp, P1, F5):
    """The two-GPU gates of run_p1b_common.sh: asked once per series, before the guard; any of them refusing or missing
    refuses the series with exit 2 before anything starts."""
    def out(name):
        return os.path.join(tmp, "out", "pair", name)
    SPLIT = ["bash", os.path.join(RROOT, "tools", "afrtest", "run_split_claim.sh")]
    PACER = ["bash", os.path.join(RROOT, "tools", "afrtest", "run_pacer_compare.sh")]

    def nothing(r, what, why, gates_asked=None):
        refused(e, r, what)
        ok = why in r.out
        if gates_asked is not None:
            ok = ok and [len(gate_calls(r, "idle-flag")), len(gate_calls(r, "pair-refuse"))] == gates_asked
        check(ok, f"{what}: says '{why}'" + (f", gates asked {gates_asked}" if gates_asked is not None else "")
              + ("" if ok else f" | {r.out.strip()[-400:]}"))

    # allowed: each gate asked once, before the first guard call, with the script's own words and --gpus=gpu0,gpu1
    e.reset()
    r = e.run(P1 + [out("ok")])
    idle, pair = gate_calls(r, "idle-flag"), gate_calls(r, "pair-refuse")
    lines = r.log.splitlines()
    first_gate = next((i for i, l in enumerate(lines) if " gate-" in l), None)
    first_guard = next((i for i, l in enumerate(lines) if " guard " in l), None)
    check(r.rc == 0 and len(r.bench_runs) == 1 and len(idle) == 1 and idle[0].endswith(" check-pair") and len(pair) == 1
          and " PAIR_STAGE=full RUN_KIND=perf " in pair[0] and pair[0].endswith(f" one_run.sh {out('ok')} --gpus=gpu0,gpu1")
          and first_gate is not None and first_guard is not None and first_gate < first_guard
          and "two-GPU gates: " in r.out,
          f"pair gate met: runs; idle-flag.sh check-pair, then pair-refuse.sh PAIR_STAGE=full RUN_KIND=perf with the "
          f"script's words + --gpus=gpu0,gpu1, both before the guard; {r.describe()} {pair}")
    r = e.run(P1 + [out("ok-corr")], {"RUN_KIND": "correctness"})
    pair = gate_calls(r, "pair-refuse")
    check(r.rc == 0 and len(pair) == 1 and " RUN_KIND=correctness " in pair[0], "RUN_KIND=correctness is passed to pair-refuse.sh")
    r = e.run(F5 + [out("f5-ok")], {"SPLITS": "1:1"})
    pair = gate_calls(r, "pair-refuse")
    check(r.rc == 0 and len(r.bench_runs) == 9 and len(gate_calls(r, "idle-flag")) == 1 and len(pair) == 1
          and pair[0].endswith(f" run_f5.sh {out('f5-ok')} --gpus=gpu0,gpu1"),
          f"run_f5.sh: the gates are asked once for the series of 9 runs, with its name; {r.describe()}")

    # the pair idle flag (the runner's own check, before the tools): IDLE_PAIR_READY of this boot, kind=pair-idle, <= 3600 s
    bad = [("no flag", "", "no "),
           ("the single-GPU flag's copy", pair_flag(kind="single-gpu-idle"), "needs pair-idle"),
           ("a flag without kind", pair_flag(kind=None), "needs pair-idle"),
           ("another kind", pair_flag(kind="pair-idle-old"), "needs pair-idle"),
           ("another boot", pair_flag(boot="99999999-2222-3333-4444-555555555555"), "not from this boot"),
           ("no boot_id", pair_flag(boot=None), "not from this boot"),
           ("3601 s old", pair_flag(age=3601), "3601 s old (limit 3600 s)"),
           ("3601 s old with max_age_s 99999", pair_flag(age=3601, max_age=99999), "3601 s old (limit 3600 s)"),
           ("601 s old with max_age_s 600", pair_flag(age=601, max_age=600), "601 s old (limit 600 s)"),
           ("dated 1 s in the future", pair_flag(age=-1), "dated in the future"),
           ("no created_epoch", pair_flag(age=None), "no numeric created_epoch"),
           ("created_epoch not a number", pair_flag(age=None, extra=f"created_epoch={NOW - 10}x\n"), "no numeric created_epoch")]
    for what, text, why in bad:
        e.reset(flag=text)
        r = e.run(P1 + [out("flag")])
        nothing(r, f"pair flag: {what}", why, gates_asked=[0, 0])
        check(not os.path.exists(out("flag")), f"pair flag: {what}: no run folder")
    for what, text in (("3600 s old", pair_flag(age=3600)), ("600 s old with max_age_s 600", pair_flag(age=600, max_age=600)),
                       ("3600 s old without max_age_s", pair_flag(age=3600, max_age=None)),
                       ("max_age_s not a number", pair_flag(age=3600, max_age="x")), ("0 s old", pair_flag(age=0))):
        e.reset(flag=text)
        r = e.run(P1 + [out("flag-ok")])
        check(r.rc == 0 and len(r.bench_runs) == 1, f"pair flag {what}: allowed, {r.describe()}")
    e.reset()
    r = e.run(P1 + [out("noboot")], {"O2G_BOOT_ID_FILE": os.path.join(tmp, "no-such-boot-id")})
    nothing(r, "boot id unreadable", "boot id is unreadable", gates_asked=[0, 0])
    e.reset(flag=pair_flag(boot=None))
    r = e.run(P1 + [out("noboot2")], {"O2G_BOOT_ID_FILE": os.path.join(tmp, "no-such-boot-id")})
    nothing(r, "boot id unreadable and a flag without boot_id", "boot id is unreadable", gates_asked=[0, 0])

    # the testing folder's tools: refusing (any non-zero) or missing refuses
    for what, idle_rc, pair_rc, why, asked in (
            ("idle-flag.sh check-pair refuses", 2, 0, "idle-flag.sh check-pair: REFUSED (fake idle-flag)", [1, 0]),
            ("idle-flag.sh check-pair fails (1)", 1, 0, "idle-flag.sh check-pair: ", [1, 0]),
            ("idle-flag.sh missing", None, 0, "idle-flag.sh is missing (fail closed)", [0, 0]),
            ("pair-refuse.sh refuses", 0, 2, "pair-refuse.sh (PAIR_STAGE=full): REFUSED (fake pair-refuse)", [1, 1]),
            ("pair-refuse.sh fails (1)", 0, 1, "pair-refuse.sh (PAIR_STAGE=full): ", [1, 1]),
            ("pair-refuse.sh missing", 0, None, "pair-refuse.sh is missing (fail closed)", [1, 0])):
        e.reset()
        e.gates(idle_rc, pair_rc)
        r = e.run(P1 + [out("tool")])
        nothing(r, what, why, gates_asked=asked)
    e.reset()
    os.chmod(e.pair_tool, 0o644)
    r = e.run(P1 + [out("noexec")])
    nothing(r, "pair-refuse.sh not executable", "pair-refuse.sh is missing (fail closed)", gates_asked=[1, 0])
    e.reset()
    r = e.run(P1 + [out("nostop")], {"O2G_STOP_FILE": ""})
    nothing(r, "O2G_STOP_FILE unset", "O2G_STOP_FILE is not set", gates_asked=[0, 0])

    # markers: refused by the marker check before any gate is asked; the unlock in one folder, nothing remembered
    for name, path in (("GPU1_IN_VM", e.in_vm), ("GPU1_VM_ONLY", e.vm_only)):
        e.reset(vm=path)
        r = e.run(P1 + [out("vm")])
        nothing(r, f"{name} with a valid pair flag", f"{name} exists", gates_asked=[0, 0])
        os.remove(path)
        os.remove(e.flag)
        r = e.run(P1 + [out("vm-noflag")])
        nothing(r, f"{name} removed, no pair flag yet", "IDLE_PAIR_READY", gates_asked=[0, 0])
        write(e.flag, pair_flag(), 0o644)
        r = e.run(P1 + [out("vm-flag")])
        check(r.rc == 0 and len(r.bench_runs) == 1, f"{name} removed, pair flag written: runs, {r.describe()}")

    # the P1 claim runners: refused without the flag (no run folder) and when pair-refuse.sh refuses; they name themselves
    for what, cmd in (("run_split_claim.sh", SPLIT), ("run_pacer_compare.sh", PACER), ("run_f5.sh", F5)):
        e.reset(flag="")
        r = e.run(cmd + [out(what)], {"RAMP_S": "1.5", "SPLITS": "1:1"})
        nothing(r, f"{what} without a pair flag", "IDLE_PAIR_READY", gates_asked=[0, 0])
        check(not os.path.exists(out(what)), f"{what} without a pair flag: no run folder")
        e.reset()
        e.gates(0, 2)
        r = e.run(cmd + [out(what)], {"RAMP_S": "1.5", "SPLITS": "1:1"})
        pair = gate_calls(r, "pair-refuse")
        nothing(r, f"{what} when pair-refuse.sh refuses", "pair-refuse.sh (PAIR_STAGE=full)", gates_asked=[1, 1])
        check(len(pair) == 1 and pair[0].endswith(f" {what} {out(what)} --gpus=gpu0,gpu1") and not os.path.exists(out(what)),
              f"{what}: pair-refuse.sh gets its name, its OUTDIR and --gpus=gpu0,gpu1; no run folder")
    e.reset()
    r = e.run(SPLIT + [out("split-ok")], {"RAMP_S": "1.5", "REPEATS": "1"})
    check(len(r.bench_runs) == 6 and len(gate_calls(r, "idle-flag")) == 1 and len(gate_calls(r, "pair-refuse")) == 1,
          f"run_split_claim.sh REPEATS=1 with the gates met: 6 runs, gates asked once; {r.describe()}")
    r = e.run(PACER + [out("pacer-ok")], {"RAMP_S": "1.5", "PARTS": "check"})
    check(len(r.bench_runs) == 2 and len(gate_calls(r, "idle-flag")) == 1 and len(gate_calls(r, "pair-refuse")) == 1,
          f"run_pacer_compare.sh PARTS=check with the gates met: 2 runs, gates asked once; {r.describe()}")

    # a timing series (RUN_KIND perf, the default) needs O2G_PRERUN (the queue's quiet gate before every run); correctness does not
    for what, env, ok in (("O2G_PRERUN unset", {"O2G_PRERUN": None}, False), ("O2G_PRERUN empty", {"O2G_PRERUN": ""}, False),
                          ("RUN_KIND=perf, O2G_PRERUN unset", {"RUN_KIND": "perf", "O2G_PRERUN": None}, False),
                          ("RUN_KIND=correctness, O2G_PRERUN unset", {"RUN_KIND": "correctness", "O2G_PRERUN": None}, True),
                          ("O2G_PRERUN set", {"O2G_PRERUN": ":"}, True)):
        e.reset()
        r = e.run(P1 + [out("prerun")], env)
        if ok:
            check(r.rc == 0 and len(r.bench_runs) == 1, f"{what}: runs, {r.describe()}")
        else:
            nothing(r, what, "needs O2G_PRERUN, the quiet gate before every run", gates_asked=[1, 1])
            check(not os.path.exists(out("prerun")), f"{what}: no run folder")
    for what, cmd in (("run_split_claim.sh", SPLIT), ("run_pacer_compare.sh", PACER), ("run_f5.sh", F5)):
        e.reset()
        r = e.run(cmd + [out(what + "-noprerun")], {"RAMP_S": "1.5", "SPLITS": "1:1", "O2G_PRERUN": None})
        nothing(r, f"{what} without O2G_PRERUN", "needs O2G_PRERUN", gates_asked=[1, 1])

    real = os.environ.get("O2G_TEST_PAIR_TOOLS")
    if real:
        real_tool_tests(e, tmp, P1, real)
    else:
        print("skip real testing tools (set O2G_TEST_PAIR_TOOLS to the testing folder's tools/ to run them too)")


def real_tool_tests(e, tmp, P1, src):
    """The same runner against copies of the testing folder's real idle-flag.sh / pair-refuse.sh / single-gpu-refuse.sh /
    lib-game.sh (their own test hooks: fixed boot id and clock, an empty fake /proc)."""
    import hashlib
    def out(name):
        return os.path.join(tmp, "out", "real", name)
    tools = ("idle-flag.sh", "pair-refuse.sh", "single-gpu-refuse.sh", "lib-game.sh")
    g2 = os.path.join(tmp, "pair-g2")
    os.makedirs(g2, exist_ok=True)
    write(os.path.join(g2, "RESULT.txt"), "PASS: test pair G2\n", 0o644)
    write(os.path.join(g2, "quiet-baseline.txt"), "test\n", 0o644)
    sha = hashlib.sha256(open(os.path.join(g2, "RESULT.txt"), "rb").read()).hexdigest()
    flag = pair_flag(extra=f"g2_dir={g2}\ng2_result_sha256={sha}\n")
    proc = os.path.join(tmp, "proc-empty")
    os.makedirs(proc, exist_ok=True)
    nowf = os.path.join(tmp, "now")
    write(nowf, f"{NOW}\n", 0o644)
    res = os.path.join(e.testing, "results", "post")
    env = {"BOOTIDF": e.boot_file, "NOWF": nowf, "BOOT_ID_FILE": e.boot_file, "IDLE_NOW": str(NOW), "PROCDIR": proc}

    # the last line post-unlock-read.sh writes when it passes (testing/after-reboot/post-unlock-read.sh)
    read_ok = "OK (1 note(s)); cannot see: GPU1 temperature, clocks, utilisation, VRAM, recovery action, whether the GSP answers a first call"

    def setup(touch=True, read=read_ok, **kw):
        e.reset(flag=flag, **kw)
        for t in tools:
            for p in (os.path.join(e.testing, "tools", t), os.path.join(e.testing, "tools", t) + ".rc"):
                if os.path.exists(p):
                    os.remove(p)
            shutil.copy(os.path.join(src, t), os.path.join(e.testing, "tools", t))
        os.makedirs(res, exist_ok=True)
        write(os.path.join(res, "POST-UNLOCK-READ.txt"), f"POST-UNLOCK read-only checks, 2026-12-08 10:00:00; boot_id {BOOT}; uptime 100 s\nRESULT: {read}\n", 0o644)
        p = os.path.join(e.testing, "GPU1_TOUCH_OK")
        if os.path.exists(p):
            os.remove(p)
        if touch:
            write(p, f"boot_id={BOOT}\n", 0o644)

    setup()
    r = e.run(P1 + [out("ok")], env)
    check(r.rc == 0 and len(r.bench_runs) == 1, f"real tools, every gate met: runs; {r.describe()}"
          + ("" if r.rc == 0 else f" | {r.out.strip()[-600:]}"))
    for what, kw, why in (("no GPU1_TOUCH_OK", {"touch": False}, "G4"), ("post-reboot read STOP", {"read": "STOP: test reason"}, "G2"),
                          ("post-reboot read 'OKAY'", {"read": "OKAY"}, "G2"),
                          ("GPU_STOP", {"stop": True}, "GPU_STOP"), ("GPU1_VM_ONLY", {"vm": e.vm_only}, "GPU1_VM_ONLY exists")):
        setup(**kw)
        r = e.run(P1 + [out("x")], env)
        check(r.rc == 2 and not r.guard and not r.bench_runs and why in r.out,
              f"real tools, {what}: refused (exit 2) naming {why}; {r.describe()}" + ("" if why in r.out else f" | {r.out.strip()[-400:]}"))
    setup()
    write(os.path.join(g2, "RESULT.txt"), "PASS: changed\n", 0o644)
    r = e.run(P1 + [out("g2changed")], env)
    check(r.rc == 2 and not r.bench_runs and "check-pair" in r.out, f"real tools, the pair G2 result changed: refused; {r.describe()}")
    write(os.path.join(g2, "RESULT.txt"), "PASS: test pair G2\n", 0o644)
    setup()
    game = os.path.join(tmp, "proc-game", "4242")
    os.makedirs(game, exist_ok=True)
    write(os.path.join(game, "stat"), "4242 (reaper) S 1 1 1 0\n", 0o644)
    r = e.run(P1 + [out("game")], dict(env, PROCDIR=os.path.dirname(game)))
    check(r.rc == 2 and not r.bench_runs and "a game is running (reaper)" in r.out, f"real tools, a game running: refused; {r.describe()}")


MUTANTS = [  # run_p1b_common.sh: name, original (exactly once), replacement
    ("pair gate result ignored", '[ -z "$PAIR_WHY" ] || { echo "refused: these runs use both GPUs', 'true || { echo "refused: these runs use both GPUs'),
    ("single-GPU flag copy accepted", '[ "$(pair_flag_kv kind "$f")" = pair-idle ] ||', 'true ||'),
    ("flag of another boot accepted", '[ "$(pair_flag_kv boot_id "$f")" = "$cur" ] ||', 'true ||'),
    ("unreadable boot id accepted", '[ -n "$cur" ] || { echo "the boot id is unreadable"; return; }', ':'),
    ("no age limit", '[ $((now - ce)) -le "$lim" ] ||', 'true ||'),
    ("limit not 3600", 'now lim=3600', 'now lim=36000'),
    ("flag's smaller max_age_s ignored", '[ "$ma" -ge "$lim" ] || lim=$ma', ':'),
    ("flag's larger max_age_s used", '[ "$ma" -ge "$lim" ] || lim=$ma', 'lim=$ma'),
    ("future flag accepted", '[ $((now - ce)) -ge 0 ] || { echo "$f is dated in the future"; return; }', ':'),
    ("non-numeric created_epoch accepted", "case $ce in ''|*[!0-9]*) echo", "case $ce in '') echo"),
    ("an INVALID-noise run stops the series", 'if [ -e "$1/guard.noise" ]; then echo "note: INVALID-noise',
     'if [ -e "$1/guard.noise" ]; then echo STOP; exit 3; echo "note: INVALID-noise'),
    ("INVALID-noise not noted", 'if [ -e "$1/guard.noise" ]; then echo "note: INVALID-noise', 'if false; then echo "note: INVALID-noise'),
    ("idle-flag.sh refusal ignored", 'check-pair 2>&1) || { echo "idle-flag.sh check-pair: $out"; return; }', 'check-pair 2>&1) || true'),
    ("single-GPU flag check asked", '"$t/tools/idle-flag.sh" check-pair', '"$t/tools/idle-flag.sh" check'),
    ("pair-refuse.sh refusal ignored", '    || { echo "pair-refuse.sh (PAIR_STAGE=full): $out"; return; }', '    || true'),
    ("PAIR_STAGE=touch", 'out=$(PAIR_STAGE=full RUN_KIND', 'out=$(PAIR_STAGE=touch RUN_KIND'),
    ("no --gpus=gpu0,gpu1", '"${P1_SERIES_WORDS[@]}" --gpus=gpu0,gpu1 2>&1)', '"${P1_SERIES_WORDS[@]}" 2>&1)'),
    ("script words not passed", 'P1_SERIES_WORDS=("$(basename "$0")" "$@")', 'P1_SERIES_WORDS=()'),
    ("RUN_KIND always correctness", 'RUN_KIND=${RUN_KIND:-perf} "$t/tools/pair-refuse.sh"', 'RUN_KIND=correctness "$t/tools/pair-refuse.sh"'),
    ("timing series without O2G_PRERUN", '[ "${RUN_KIND:-perf}" != perf ] || [ -n "${O2G_PRERUN:-}" ] || {', 'true || {'),
    ("correctness needs O2G_PRERUN too", '[ "${RUN_KIND:-perf}" != perf ] || [ -n "${O2G_PRERUN:-}" ] || {', '[ -n "${O2G_PRERUN:-}" ] || {'),
    ("unset RUN_KIND counts as correctness", '[ "${RUN_KIND:-perf}" != perf ] || [ -n', '[ "${RUN_KIND:-correctness}" != perf ] || [ -n'),
    ("gate before the marker check", 'GPU1_VM_WHY=$(gpu1_vm)\n[ -z "$GPU1_VM_WHY" ] || { echo "refused: these runs use the second GPU: $GPU1_VM_WHY - not starting" >&2; exit 2; }\n',
     'GPU1_VM_WHY=$(gpu1_vm)\npair_gate >/dev/null\n[ -z "$GPU1_VM_WHY" ] || { echo "refused: these runs use the second GPU: $GPU1_VM_WHY - not starting" >&2; exit 2; }\n'),
]


def mutants():
    """Break run_p1b_common.sh's pair gate in a copy of tools/afrtest (MUTANTS) and require the pair-gate tests to fail on each."""
    src = open(os.path.join(ROOT, "tools", "afrtest", "run_p1b_common.sh")).read()
    survivors = []
    with tempfile.TemporaryDirectory(prefix="o2g-runner-mut-") as tmp:
        shutil.copytree(os.path.join(ROOT, "tools", "afrtest"), os.path.join(tmp, "tools", "afrtest"),
                        ignore=shutil.ignore_patterns("__pycache__", "build*"))
        target = os.path.join(tmp, "tools", "afrtest", "run_p1b_common.sh")
        env = {k: v for k, v in os.environ.items() if k != "O2G_TEST_PAIR_TOOLS"}
        env.update(O2G_TEST_RUNNER_ROOT=tmp, O2G_TEST_PAIR_ONLY="1")

        def run(text):
            with open(target, "w") as f:
                f.write(text)
            return subprocess.run([sys.executable, os.path.abspath(__file__)], capture_output=True, text=True,
                                  timeout=1200, env=env)

        p = run(src)
        if p.returncode != 0:
            print("the unmutated runner does not pass in the copy:")
            print("\n".join(x for x in (p.stdout + p.stderr).splitlines() if not x.startswith("ok"))[-3000:])
            return 1
        for name, old, new in MUTANTS:
            if src.count(old) != 1:
                print(f"STALE mutant '{name}': its text occurs {src.count(old)} times")
                survivors.append(name)
            elif run(src.replace(old, new, 1)).returncode == 0:
                print(f"SURVIVED '{name}'")
                survivors.append(name)
            else:
                print(f"caught    {name}")
    print(f"runner pair-gate mutants: {len(MUTANTS) - len(survivors)}/{len(MUTANTS)} caught")
    return 1 if survivors else 0


def main():
    if "--mutants-only" in sys.argv:
        return mutants()
    keep =sys.argv[sys.argv.index("--keep") + 1] if "--keep" in sys.argv else None
    tmp = tempfile.mkdtemp(prefix="o2g-runners-")
    try:
        fake, why = fake_nvml_lib.build(tmp)
        if not fake:
            print(f"FAIL fake NVML library not built: {why}")
            return 1
        e = Env(tmp, fake)
        one = os.path.join(tmp, "one_run.sh")      # one run() of run_p1b_common.sh, as every run_p1b_*.sh does
        write(one, f'''#!/usr/bin/env bash
set -euo pipefail
source "{RROOT}/tools/afrtest/run_p1b_common.sh"
OUT=$1
run probe single --gpu gpu1 --steps 10 --frames 20 --warmup 2
''')
        P1 = ["bash", one]
        F5 = ["bash", os.path.join(RROOT, "tools", "afrtest", "run_f5.sh")]
        pair_tests(e, tmp, P1, F5)
        # PREREG-1 amendment 3: guard.noise after every run: noted, kept, the series goes on (also in --mutants-only)
        noise_out = os.path.join(tmp, "out", "f5-noise")
        e.reset()
        r = e.run(F5 + [noise_out], {"SPLITS": "1:1", "O2G_FAKE_NOISE": "1"})
        kept = sorted(os.path.relpath(dp, noise_out) for dp, dn, fn in os.walk(noise_out) if "guard.noise" in fn)
        check(r.rc == 0 and len(r.bench_runs) == 9 and len(kept) == 9 and r.out.count("note: INVALID-noise during ") == 9
              and "STOP" not in r.out, f"run_f5.sh with guard.noise after every run: 9 runs, 9 notes, files kept; {r.describe()}")
        if PAIR_ONLY:
            print(f"runners (pair gate only): {CHECKS} checks, {FAIL} failed")
            return 1 if FAIL else 0
        AC =["bash", os.path.join(ROOT, "tools", "bench", "run-afr-compare.sh"), "--afrtest", os.path.join(e.bin, "afrtest"),
              "--guard", e.guard, "--force",
              "--gap-seconds", "0", "--frames", "20", "--warmup", "2"]

        def out(name):
            return os.path.join(tmp, "out", name)

        # --- run_p1b_common.sh / run_f5.sh
        e.reset()
        r = e.run(F5 + [out("f5")], {"SPLITS": "1:1"})
        check(r.rc == 0 and len(r.bench_runs) == 9 and all("--no-nvml" in l for l in r.bench_runs)
              and r.nvml_total() == 0 and r.gpu1 == 0
              and len(r.guard) == 18 and all("GUARD_NVML=0" in l for l in r.guard),
              f"run_f5.sh default (9 runs): 0 NVML calls, 0 to GPU1, guard GUARD_NVML=0; {r.describe()}")
        if r.rc:
            print(r.out[-1500:])
        r = e.run(P1 + [out("p1-none")], {"GUARD_NVML": "1"})
        check(r.rc == 0 and r.nvml_total() == 0 and all("GUARD_NVML=0" in l for l in r.guard) and len(r.guard) == 2,
              f"run_p1b_common none + GUARD_NVML=1: forced to 0, {r.describe()}")
        r = e.run(P1 + [out("p1-5")], {"GPU_SAMPLING": "5", "GUARD_NVML": "0"})
        check(r.rc == 0 and len(r.bench_runs) == 1 and "--gpu1-interval-ms 5000 --nvml-min-ms 5000" in r.bench_runs[0]
              and r.gpu1_bench > 0 and r.gpu0 > 0 and not r.smi,
              f"run_p1b_common 5 (always cleared): sampled, {r.describe()}")
        for want, cleared, mode in ((2, None, "2"), (2, None, "1"), (2, "5\n", "2"), (2, "2\n", "1"),
                                    (2, "", "2"), (2, "garbage", "2"), (2, "12", "1"), (2, "1 2", "1")):
            e.reset(cleared=cleared)
            r = e.run(P1 + [out("p1-x")], {"GPU_SAMPLING": mode})
            refused(e, r, f"run_p1b_common {mode} with cleared file {cleared!r}")
        for cleared, mode in ((" 2 \n", "2"), ("1", "2"), ("1\r\n", "1")):
            e.reset(cleared=cleared)
            r = e.run(P1 + [out("p1-ok")], {"GPU_SAMPLING": mode, "GUARD_NVML": "0"})
            check(r.rc == 0 and f"--nvml-min-ms {int(mode) * 1000}" in r.bench_runs[0] and r.gpu1_bench > 0,
                  f"run_p1b_common {mode} with cleared file {cleared!r}: allowed, {r.describe()}")
        e.reset()
        alt = os.path.join(tmp, "cleared-elsewhere")
        write(alt, "1\n", 0o644)
        r = e.run(P1 + [out("p1-alt")], {"GPU_SAMPLING": "1", "GUARD_NVML": "0", "O2G_SAMPLING_CLEARED": alt})
        check(r.rc == 0 and r.gpu1_bench > 0, f"run_p1b_common 1 with O2G_SAMPLING_CLEARED: allowed, {r.describe()}")
        e.reset(cleared="1\n")
        r = e.run(P1 + [out("p1-guard")], {"GPU_SAMPLING": "1"})
        t_smi = [float(l.split()[0]) for l in r.smi]
        t_b = [float(l.split()[0]) for l in r.log.splitlines() if " bench-start run " in l or " bench-end run " in l]
        spaced = len(t_smi) == 2 and len(t_b) == 2 and t_b[0] - t_smi[0] >= 0.95 and t_smi[1] - t_b[1] >= 0.95
        check(r.rc == 0 and len(r.smi_all) == 2 and spaced and "GUARD_NVML=1 GUARD_NVML_GAP=5" in r.guard[0],
              f"run_p1b_common 1 cleared, guard NVML on: 2 guard queries, each >= 1 s from the bench; {r.describe()}")
        for mode in ("5", "2", "1"):
            e.reset(stop=True, cleared="1\n")
            r = e.run(P1 + [out("p1-stop")], {"GPU_SAMPLING": mode})
            refused(e, r, f"run_p1b_common {mode} while the stop file exists")
        e.reset(stop=True)
        r = e.run(P1 + [out("p1-stop-none")])
        check(r.rc == 3 and r.nvml_total() == 0 and not r.guard and not r.bench_runs,
              f"run_p1b_common none while the stop file exists: no run (exit 3), {r.describe()}")
        e.reset()
        r = e.run(P1 + [out("p1-bad")], {"GPU_SAMPLING": "gpu0"})
        check(r.rc == 2 and r.nvml_total() == 0 and not r.bench_runs, f"run_p1b_common gpu0: not a mode here, {r.describe()}")

        # --- second GPU in (or kept for) a virtual machine: refused before anything starts
        vm_why = "GPU1_IN_VM exists (the second GPU is in a virtual machine)"
        e.reset(vm=e.in_vm)
        r = e.run(F5 + [out("f5-vm")], {"SPLITS": "1:1"})
        refused(e, r, "run_f5.sh while GPU1_IN_VM exists")
        check(vm_why in r.out and not os.path.exists(out("f5-vm")),
              "run_f5.sh while GPU1_IN_VM exists: says why (same wording as run-stage.sh), no run folder")
        r = e.run(P1 + [out("p1-vm")])
        refused(e, r, "run_p1b_common while GPU1_IN_VM exists")
        check(vm_why in r.out and not os.path.exists(out("p1-vm")), "run_p1b_common while GPU1_IN_VM exists: says why, no run folder")
        e.reset(vm=e.in_vm, cleared="1\n")
        r = e.run(P1 + [out("p1-vm-1")], {"GPU_SAMPLING": "1"})
        refused(e, r, "run_p1b_common 1 (cleared) while GPU1_IN_VM exists")
        e.reset(vm=e.vm_only)
        r = e.run(F5 + [out("f5-vmonly")], {"SPLITS": "1:1"})
        refused(e, r, "run_f5.sh while GPU1_VM_ONLY exists")
        check("GPU1_VM_ONLY exists (the second GPU is kept for a virtual machine)" in r.out
              and not os.path.exists(out("f5-vmonly")), "run_f5.sh while GPU1_VM_ONLY exists: says why, no run folder")
        e.reset()
        seen = os.path.join(tmp, "prerun-seen")     # the file appears before the second run of the series
        r = e.run(F5 + [out("f5-vm-mid")], {"SPLITS": "1:1",
                  "O2G_PRERUN": f'if [ -e "{seen}" ]; then : > "{e.in_vm}"; fi; : > "{seen}"'})
        check(r.rc == 3 and len(r.bench_runs) == 1 and len(r.guard) == 2 and "STOP: " in r.out and vm_why in r.out
              and not os.path.exists(os.path.join(out("f5-vm-mid"), "6ms-gpu1")),
              f"run_f5.sh, GPU1_IN_VM appears mid-series: the next run does not start (exit 3), {r.describe()}")
        e.reset()
        r = e.run(P1 + [out("p1-after-vm")])
        check(r.rc == 0 and len(r.bench_runs) == 1, f"run_p1b_common after the file is gone: runs, {r.describe()}")
        # the unlock: each marker refuses both runners; removing it (same folder, nothing remembered) runs them again
        for name, path in (("GPU1_IN_VM", e.in_vm), ("GPU1_VM_ONLY", e.vm_only)):
            e.reset(vm=path)
            r = e.run(P1 + [out(f"p1-flip-{name}")])
            refused(e, r, f"run_p1b_common while {name} exists (flip)")
            r = e.run(F5 + [out(f"f5-flip-{name}")], {"SPLITS": "1:1"})
            refused(e, r, f"run_f5.sh while {name} exists (flip)")
            check(f"{name} exists" in r.out and not os.path.exists(out(f"f5-flip-{name}")),
                  f"run_f5.sh while {name} exists (flip): names it, no run folder")
            os.remove(path)
            r = e.run(P1 + [out(f"p1-flip-{name}-off")])
            check(r.rc == 0 and len(r.bench_runs) == 1 and r.nvml_total() == 0,
                  f"run_p1b_common after {name} is removed: runs, still no NVML (GPU_SAMPLING none), {r.describe()}")
            r = e.run(F5 + [out(f"f5-flip-{name}-off")], {"SPLITS": "1:1"})
            check(r.rc == 0 and len(r.bench_runs) >= 1 and len(r.guard) >= 2 and r.nvml_total() == 0,
                  f"run_f5.sh after {name} is removed: runs with the guard, no NVML, {r.describe()}")

        # --- run-afr-compare.sh
        e.reset()
        r = e.run(AC + ["--steps", "50", "--out", out("ac")])
        check(r.rc == 0 and len(r.bench_runs) == 3 and all("--no-nvml" in l for l in r.bench_runs)
              and r.nvml_total() == 0 and r.gpu1 == 0 and len(r.guard) == 6 and all("GUARD_NVML=0" in l for l in r.guard)
              and os.path.exists(os.path.join(out("ac"), "results.md")),
              f"run-afr-compare default (gpu1, gpu0, afr): 0 NVML calls, 0 to GPU1; {r.describe()}")
        if r.rc:
            print(r.out[-1500:])
        r = e.run(AC + ["--runs", "gpu1", "--out", out("ac-cal")], {"GUARD_NVML": "1"})
        check(r.rc == 0 and "--target-ms" in r.log and r.nvml_total() == 0 and len(r.guard) == 4
              and all("GUARD_NVML=0" in l for l in r.guard),
              f"run-afr-compare default with calibration, GUARD_NVML=1 set: still 0 calls; {r.describe()}")
        r = e.run(AC + ["--steps", "50", "--runs", "gpu1 afr", "--out", out("ac-gpu0")], {"GPU_SAMPLING": "gpu0", "GUARD_NVML": "1"})
        check(r.rc == 0 and r.gpu0 > 0 and r.gpu1 == 0 and not r.smi and all("GUARD_NVML=0" in l for l in r.guard),
              f"run-afr-compare gpu0: GPU0 only, 0 to GPU1, guard GUARD_NVML=0; {r.describe()}")
        for cleared, mode in ((None, "2"), ("2", "1"), ("junk", "1")):
            e.reset(cleared=cleared)
            r = e.run(AC + ["--steps", "50", "--out", out("ac-x")], {"GPU_SAMPLING": mode})
            refused(e, r, f"run-afr-compare {mode} with cleared file {cleared!r}")
        e.reset()
        r = e.run(AC[:4] + ["--no-guard", "--force", "--steps", "50", "--out", out("ac-ng")], {"GPU_SAMPLING": "2"})
        refused(e, r, "run-afr-compare 2 with --no-guard (no testing folder known: cleared = 5)")
        for mode in ("gpu0", "5", "1"):
            e.reset(stop=True, cleared="1")
            r = e.run(AC + ["--steps", "50", "--out", out("ac-stop")], {"GPU_SAMPLING": mode})
            refused(e, r, f"run-afr-compare {mode} while the stop file exists")
        e.reset(stop=True)
        r = e.run(AC + ["--steps", "50", "--out", out("ac-stop-none")])
        check(r.rc == 6 and r.nvml_total() == 0 and not r.guard and not r.bench_runs,
              f"run-afr-compare none while the stop file exists: no run (exit 6), {r.describe()}")
        e.reset(cleared="1\n")
        r = e.run(AC + ["--steps", "50", "--runs", "gpu1", "--out", out("ac-1")], {"GPU_SAMPLING": "1"})
        t_smi = [float(l.split()[0]) for l in r.smi]
        t_b = [float(l.split()[0]) for l in r.log.splitlines() if " bench-start run " in l or " bench-end run " in l]
        spaced = len(t_smi) == 2 and len(t_b) == 2 and t_b[0] - t_smi[0] >= 0.95 and t_smi[1] - t_b[1] >= 0.95
        check(r.rc == 0 and "--gpu1-interval-ms 1000 --nvml-min-ms 1000" in r.bench_runs[0] and r.gpu1_bench > 0
              and len(r.smi_all) == 2 and spaced,
              f"run-afr-compare 1 cleared: sampled, guard queries >= 1 s from the bench; {r.describe()}")
        r = e.run(AC + ["--steps", "50", "--runs", "gpu1", "--out", out("ac-5")], {"GPU_SAMPLING": "5", "GUARD_NVML": "0"})
        check(r.rc == 0 and "--gpu1-interval-ms 5000" in r.bench_runs[0] and r.gpu1_bench > 0 and not r.smi,
              f"run-afr-compare 5: sampled, {r.describe()}")
        print(f"runners: {CHECKS} checks, {FAIL} failed")
        return 1 if FAIL else 0
    finally:
        if keep:
            shutil.copytree(tmp, keep, dirs_exist_ok=True)
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
