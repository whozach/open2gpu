#!/usr/bin/env python3
"""Open2GPU: the GPU sampling policy of the runner scripts (docs/nvml-policy.md), CPU only.

Runs the real runners (run_f5.sh and run_p1b_common.sh's run(), tools/bench/run-afr-compare.sh) with:
  - the real bench code (tools/bench/o2gbench), loaded in a wrapper that points it at the fake NVML
    library (core/link/tests/fake_nvml.cpp, counts every call per device) and a fake sysfs with two GPUs;
  - a fake nvidia-smi first on PATH (every call is logged; one without `-i 0` asks both GPUs);
  - a fake GPU guard that, like the team's guard, makes one nvidia-smi query per check unless GUARD_NVML=0;
  - a fake afrtest that writes a frame file and touches nothing.
Every NVML call and nvidia-smi query lands in one log. Checks: the default run makes 0 calls of any kind
(0 to GPU1); the GPU_SAMPLING_CLEARED gate refuses rates it has not cleared with exit 2 and 0 calls;
nothing but none while the stop file exists; GUARD_NVML is 0 under none; the guard's query is kept
GPU_SAMPLING s away from the sampler; GPU1_IN_VM / GPU1_VM_ONLY next to the stop file refuses with exit 2
before anything starts (no run folder), and one that appears mid-series stops it (exit 3). No GPU, no driver: the real libnvidia-ml is never loaded.

Usage: tools/afrtest/test_runners.py [--keep DIR]      SPDX-License-Identifier: MIT
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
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
# fake GPU guard: like the team's guard, one nvidia-smi query over both GPUs per check unless GUARD_NVML=0
echo "$(date +%s.%N | cut -c1-14) guard $1 GUARD_NVML=${GUARD_NVML:-unset} GUARD_NVML_GAP=${GUARD_NVML_GAP:-unset}" >> "$O2G_TEST_LOG"
mkdir -p "$2"
if [ "${GUARD_NVML:-1}" != 0 ]; then nvidia-smi --query-gpu=index,pci.bus_id,name --format=csv,noheader > /dev/null; fi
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
        self.sys_pci = fake_sysfs(os.path.join(base, "sysfs"))
        self.fake_nvml = fake_nvml
        self.n = 0

    def reset(self, stop=False, cleared=None, vm=None):
        for p in (self.stop, self.cleared, self.in_vm, self.vm_only):
            if os.path.exists(p):
                os.remove(p)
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
               if not k.startswith(("GPU_SAMPLING", "GUARD_NVML", "O2G_", "VK_", "PACER", "SPLITS"))}
        env.update({
            "PATH": self.bin + os.pathsep + env.get("PATH", ""),
            "O2G_TEST_LOG": log, "O2G_TEST_ROOT": ROOT, "O2G_TEST_FAKE_NVML": self.fake_nvml,
            "O2G_NVML_LIBRARY": self.fake_nvml, "O2G_SYS_PCI": self.sys_pci,
            "O2G_BENCH": os.path.join(self.bin, "bench"), "O2G_AFRTEST": os.path.join(self.bin, "afrtest"),
            "O2G_GUARD": self.guard, "O2G_STOP_FILE": self.stop, "O2G_GPU_STOP_FILE": self.stop,
            "IDLE_GAP": "0", "RAMP_S": "0",
            # a path that reached a Vulkan driver would fail, not touch a GPU
            "VK_DRIVER_FILES": "/nonexistent/o2g-none.json", "VK_ICD_FILENAMES": "/nonexistent/o2g-none.json",
            "VK_LOADER_LAYERS_DISABLE": "~all~",
        })
        env.update(extra_env or {})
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


def main():
    keep = sys.argv[sys.argv.index("--keep") + 1] if "--keep" in sys.argv else None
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
source "{ROOT}/tools/afrtest/run_p1b_common.sh"
OUT=$1
run probe single --gpu gpu1 --steps 10 --frames 20 --warmup 2
''')
        P1 = ["bash", one]
        F5 = ["bash", os.path.join(ROOT, "tools", "afrtest", "run_f5.sh")]
        AC = ["bash", os.path.join(ROOT, "tools", "bench", "run-afr-compare.sh"), "--afrtest", os.path.join(e.bin, "afrtest"),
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
