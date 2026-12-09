#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Open2GPU: GPU_STOP / GPU1_IN_VM in the d3d11smoke runners (run-wine.sh, afr-check.sh, bench-afr.sh).

CPU only: the runners are copied into a temporary folder and run with a fake wine, wineserver,
gamescope, nvidia-smi and o2g-bench (every call is logged; nothing reaches a GPU or a driver).
Checks: nothing starts while either file exists (exit 6, no wine, no nvidia-smi, no bench, the
output folder untouched); the GPU1_IN_VM place is handed to the fork; a run during which
GPU1_IN_VM appears is stopped within seconds, marked INVALID, and the series ends (exit 6).
GPU1_VM_ONLY: the fork gets its place (plain one-GPU mode); O2G_AFR, the afr/broadcast checks and
bench runs other than gpu0/cpu-off are refused with exit 2 before anything starts. bench-afr: GPU_SAMPLING
(none default: --no-nvml; gpu0; 5|2|1 through sampling_gate), never nvidia-smi.
dxvk-info.sh: dxvk-info.txt after every run-wine.sh run (DXVK version, fork marker, descriptor heap/buffer, binding model, DXVK_CONFIG).
run-wine.sh SMOKE_API=d3d10: d3d10smoke.exe with d3d10core, d3d11 and dxgi overridden; SMOKE_API=d3d12: d3d12smoke.exe
with DXVK's dxgi and VKD3D-Proton's d3d12 + d3d12core (VKD3D_DLLS, flat or build layout), VKD3D_CONFIG with
no_descriptor_heap, the vkd3d log in the run folder, vkd3d-info.txt after the run; other APIs refused. RUN_DRY=1:
the same refusals with the same exit codes, then the plan only (nothing created, copied or started).

  tools/d3d11smoke/test_gpu1_vm.py            the checks
  tools/d3d11smoke/test_gpu1_vm.py --mutate   each mutant of the runners must fail the checks
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
FILES = ("run-wine.sh", "afr-check.sh", "bench-afr.sh", "gpu1-vm.sh", "check-hashes.py", "dxvk-info.sh")

WINE = r'''#!/usr/bin/env bash
# fake wine: "$0 ./d3d11smoke.exe args..."
echo "$(date +%s.%N) wine vmfile=${O2G_GPU1_IN_VM_FILE:-unset} vmonly=${O2G_GPU1_VM_ONLY_FILE:-unset} afr=${O2G_AFR:-unset} $* vkd3d=${VKD3D_CONFIG:-unset} vkd3dlog=${VKD3D_LOG_FILE:-unset} dllov=${WINEDLLOVERRIDES:-unset}" >> "$T_LOG"
echo $$ > "$T_DIR/wine.pid"
[[ -n ${O2G_FRAMES_CSV:-} ]] && printf 'frame,present_ns,gpu\n0,1,0\n' > "$O2G_FRAMES_CSV"
if [[ ${T_TOUCH_VM:-} == 1 ]]; then : > "$T_VM"; sleep 30; fi
echo "result: fake ok"
'''
WINESERVER = '''#!/usr/bin/env bash
echo "$(date +%s.%N) wineserver $*" >> "$T_LOG"
'''
GAMESCOPE = '''#!/usr/bin/env bash
echo "$(date +%s.%N) gamescope $*" >> "$T_LOG"
while [[ $# -gt 0 && $1 != -- ]]; do shift; done
shift
exec "$@"
'''
SMI = '''#!/usr/bin/env bash
echo "$(date +%s.%N) nvidia-smi $*" >> "$T_LOG"
echo "0, 1, 100, 15000, 4, 16"; echo "1, 0, 100, 15000, 4, 4"
'''
BENCH = r'''#!/usr/bin/env python3
import os, subprocess, sys, time
a = sys.argv[1:]
with open(os.environ["T_LOG"], "a") as f:
    f.write(f"{time.time():.3f} bench {' '.join(a)}\n")
if not a or a[0] != "run":
    sys.exit(0)
out = a[a.index("--out") + 1]
cmd = a[a.index("--") + 1:]
app = os.path.join(out, "app")
os.makedirs(app, exist_ok=True)
cmd = [c.replace("{APPDIR}", app) for c in cmd]
with open(os.path.join(out, "stdout.log"), "w") as log:
    rc = subprocess.call(cmd, stdout=log, stderr=subprocess.STDOUT)
sys.exit(int(os.environ.get("T_BENCH_RC", "0")) or rc)
'''

FAIL = 0
CHECKS = 0
QUIET = False


def check(cond, what):
    global FAIL, CHECKS
    CHECKS += 1
    if not cond:
        FAIL += 1
    if not QUIET:
        print(("ok   " if cond else "FAIL ") + what)


def write(path, text, mode=0o755):
    with open(path, "w") as f:
        f.write(text)
    os.chmod(path, mode)


class Env:
    def __init__(self, base, src):
        self.base = base
        self.smoke = os.path.join(base, "d3d11smoke")
        os.makedirs(os.path.join(self.smoke, "bin"))
        for f in FILES:
            shutil.copy2(os.path.join(src, f), self.smoke)
        write(os.path.join(self.smoke, "bin", "d3d11smoke.exe"), "fake exe\n", 0o644)
        write(os.path.join(self.smoke, "bin", "d3d10smoke.exe"), "fake d3d10 exe\n", 0o644)
        write(os.path.join(self.smoke, "bin", "d3d10smoke32.exe"), "fake d3d10 exe 32\n", 0o644)
        write(os.path.join(self.smoke, "bin", "d3d12smoke.exe"), "fake d3d12 exe\n", 0o644)
        write(os.path.join(self.smoke, "bin", "d3d12smoke32.exe"), "fake d3d12 exe 32\n", 0o644)
        os.makedirs(os.path.join(base, "d3d12run"))
        for g in ("vkd3d-env.sh", "vkd3d-info.sh"):
            shutil.copy2(os.path.join(HERE, "..", "d3d12run", g), os.path.join(base, "d3d12run"))
        # VKD3D-Proton DLLs: the fork's build layout (libs/d3d12/, libs/d3d12core/) and a flat folder
        self.vkbuild = os.path.join(base, "vkbuild", "libs")
        self.vkflat = os.path.join(base, "vkflat")
        os.makedirs(self.vkflat)
        for d in ("d3d12", "d3d12core"):
            os.makedirs(os.path.join(self.vkbuild, d))
            write(os.path.join(self.vkbuild, d, d + ".dll"), "build " + d, 0o644)
            write(os.path.join(self.vkflat, d + ".dll"), "flat " + d, 0o644)
        os.makedirs(os.path.join(base, "bench"))
        os.makedirs(os.path.join(base, "afrtest"))
        shutil.copy2(os.path.join(HERE, "..", "afrtest", "sampling_gate.sh"), os.path.join(base, "afrtest"))
        write(os.path.join(base, "bench", "o2g-bench"), BENCH)
        self.winebin = os.path.join(base, "proton", "files", "bin")
        os.makedirs(self.winebin)
        write(os.path.join(self.winebin, "wine"), WINE)
        write(os.path.join(self.winebin, "wineserver"), WINESERVER)
        self.path = os.path.join(base, "path")
        os.makedirs(self.path)
        write(os.path.join(self.path, "gamescope"), GAMESCOPE)
        write(os.path.join(self.path, "nvidia-smi"), SMI)
        self.dlls = os.path.join(base, "dlls")
        os.makedirs(self.dlls)
        for d in ("d3d11.dll", "dxgi.dll", "d3d10core.dll"):
            write(os.path.join(self.dlls, d), "x " + d, 0o644)
        self.testing = os.path.join(base, "testing")
        os.makedirs(os.path.join(self.testing, "tools"))
        self.stop = os.path.join(self.testing, "GPU_STOP")
        self.vm = os.path.join(self.testing, "GPU1_IN_VM")
        self.vmonly = os.path.join(self.testing, "GPU1_VM_ONLY")
        self.n = 0

    def reset(self, stop=False, vm=False, vmonly=False):
        for p in (self.stop, self.vm, self.vmonly, os.path.join(self.base, "wine.pid")):
            if os.path.exists(p):
                os.remove(p)
        if stop:
            write(self.stop, "test\n", 0o644)
        if vm:
            write(self.vm, "test\n", 0o644)
        if vmonly:
            write(self.vmonly, "test\n", 0o644)

    def run(self, script, args=(), extra=None, places=True, timeout=120):
        self.n += 1
        log = os.path.join(self.base, f"calls-{self.n}.log")
        open(log, "w").close()
        env = {k: v for k, v in os.environ.items() if not k.startswith(("O2G_", "VK_", "DXVK_", "WINE", "GPU_SAMPLING"))}
        env.update({"PATH": self.path + os.pathsep + env.get("PATH", ""), "T_LOG": log, "T_DIR": self.base,
                    "T_VM": self.vm, "WINE": os.path.join(self.winebin, "wine"),
                    "WINEPREFIX": os.path.join(self.base, "prefix"), "DXVK_DLLS": self.dlls,
                    "VK_DRIVER_FILES": "/nonexistent/o2g-none.json", "VK_ICD_FILENAMES": "/nonexistent/o2g-none.json"})
        if places:
            env["O2G_GPU_STOP_FILE"] = self.stop
        env.update(extra or {})
        t = time.time()
        p = subprocess.run(["bash", os.path.join(self.smoke, script)] + list(args), env=env, cwd=self.base,
                           capture_output=True, text=True, timeout=timeout, stdin=subprocess.DEVNULL)
        time.sleep(0.6)                      # the watcher ends within 0.25 s of the run
        calls = open(log).read().splitlines()
        return p.returncode, p.stdout + p.stderr, calls, time.time() - t

    def wine_alive(self):
        f = os.path.join(self.base, "wine.pid")
        if not os.path.exists(f):
            return False
        try:
            os.kill(int(open(f).read()), 0)
            return True
        except (OSError, ValueError):
            return False


def has(calls, word):
    return [c for c in calls if c.split()[1:2] == [word]]


def checks(src):
    tmp = tempfile.mkdtemp(prefix="o2g-smoke-vm-")
    try:
        e = Env(tmp, src)
        rd = os.path.join(tmp, "rw")

        # run-wine.sh
        for what, kw in (("GPU1_IN_VM", {"vm": True}), ("GPU_STOP", {"stop": True})):
            e.reset(**kw)
            rc, out, calls, _ = e.run("run-wine.sh", ["--frames", "3"], {"RUN_DIR": rd})
            check(rc == 6 and not calls and not os.path.exists(rd) and f"NOT STARTED: {what}" in out,
                  f"run-wine: {what} exists: exit 6, no wine/gamescope, no run folder (rc {rc}, calls {len(calls)})")
        e.reset(vm=True)
        os.remove(e.vm)
        alt = os.path.join(tmp, "vm-elsewhere")
        write(alt, "x", 0o644)
        rc, out, calls, _ = e.run("run-wine.sh", [], {"RUN_DIR": rd, "O2G_GPU1_IN_VM_FILE": alt})
        check(rc == 6 and not calls, f"run-wine: O2G_GPU1_IN_VM_FILE present: exit 6 (rc {rc})")
        os.remove(alt)
        e.reset()
        rc, out, calls, _ = e.run("run-wine.sh", ["--frames", "3"], {"RUN_DIR": rd})
        w = has(calls, "wine")
        check(rc == 0 and len(w) == 1 and f"vmfile={e.vm} " in w[0] and not os.path.exists(os.path.join(rd, "GPU1_IN_VM.stopped")),
              f"run-wine: no file: runs, the fork gets O2G_GPU1_IN_VM_FILE (rc {rc})")
        info = open(os.path.join(rd, "dxvk-info.txt")).read() if os.path.exists(os.path.join(rd, "dxvk-info.txt")) else ""
        check("dll_version=" in info and "descriptor_heap=unknown" in info,
              "run-wine: dxvk-info.txt written after the run (fake DLL: values unknown)")
        check("dxvk_config=dxvk.enableDescriptorHeap = False" in info.splitlines(),
              "run-wine: descriptor heaps off by default (DXVK_CONFIG recorded in dxvk-info.txt)")
        rc, out, calls, _ = e.run("run-wine.sh", [], {"RUN_DIR": rd, "DXVK_CONFIG": "dxvk.enableDescriptorHeap = True"})
        info = open(os.path.join(rd, "dxvk-info.txt")).read() if os.path.exists(os.path.join(rd, "dxvk-info.txt")) else ""
        check(rc == 0 and "dxvk_config=dxvk.enableDescriptorHeap = True" in info.splitlines(),
              f"run-wine: an explicit DXVK_CONFIG wins and is recorded (rc {rc})")
        # SMOKE_API=d3d10 (the D3D10 variant) and RUN_DRY=1 (the plan only)
        rd10 = os.path.join(tmp, "rw10")
        e.reset()
        rc, out, calls, _ = e.run("run-wine.sh", ["--frames", "3"], {"RUN_DIR": rd10, "SMOKE_API": "d3d10", "RUN_DRY": "1"})
        check(rc == 0 and not calls and not os.path.exists(rd10) and "DRY RUN: nothing created" in out,
              f"run-wine dry (d3d10): exit 0, no wine/gamescope, no run folder (rc {rc}, calls {len(calls)})")
        copies = [l.split()[1] for l in out.splitlines() if l.startswith("copy ")]
        check([os.path.basename(c) for c in copies] == ["d3d10smoke.exe", "d3d10core.dll", "d3d11.dll", "dxgi.dll"],
              f"run-wine dry (d3d10): lists d3d10smoke.exe, d3d10core.dll, d3d11.dll, dxgi.dll ({[os.path.basename(c) for c in copies]})")
        check("WINEDLLOVERRIDES=d3d10core,d3d11,dxgi=n;mscoree=d;mshtml=d;winemenubuilder.exe=d" in out.splitlines()
              and "DXVK_CONFIG=dxvk.enableDescriptorHeap = False" in out.splitlines(),
              "run-wine dry (d3d10): overrides name d3d10core, d3d11, dxgi; heaps off by default")
        check(f"O2G_GPU1_IN_VM_FILE={e.vm}" in out.splitlines() and "O2G_AFR not set (no two-GPU mode)" in out
              and "./d3d10smoke.exe --frames 3" in out,
              "run-wine dry (d3d10): lists the O2G_* variables, no O2G_AFR, the command with its args")
        rc, out, calls, _ = e.run("run-wine.sh", [], {"RUN_DIR": rd10, "RUN_DRY": "1"}, places=False)
        copies = [os.path.basename(l.split()[1]) for l in out.splitlines() if l.startswith("copy ")]
        check(rc == 0 and copies == ["d3d11smoke.exe", "d3d11.dll", "dxgi.dll"] and not calls and not os.path.exists(rd10)
              and "WINEDLLOVERRIDES=d3d11,dxgi=n;mscoree=d;mshtml=d;winemenubuilder.exe=d" in out.splitlines(),
              f"run-wine dry (default d3d11, no O2G_* place known): d3d11smoke.exe, d3d11.dll, dxgi.dll only (rc {rc}, {copies})")
        rc, out, calls, _ = e.run("run-wine.sh", [], {"RUN_DIR": rd10, "RUN_DRY": "1", "SMOKE_API": "d3d10", "SMOKE_ARCH": "win32"})
        copies = [os.path.basename(l.split()[1]) for l in out.splitlines() if l.startswith("copy ")]
        check(rc == 0 and copies[:1] == ["d3d10smoke32.exe"], f"run-wine dry (d3d10, win32): the 32-bit exe ({copies[:1]})")
        for what, kw in (("GPU_STOP", {"stop": True}), ("GPU1_IN_VM", {"vm": True})):
            e.reset(**kw)
            rc, out, calls, _ = e.run("run-wine.sh", [], {"RUN_DIR": rd10, "SMOKE_API": "d3d10", "RUN_DRY": "1"})
            check(rc == 6 and "DRY RUN" not in out and f"NOT STARTED: {what}" in out and not os.path.exists(rd10),
                  f"run-wine dry (d3d10): {what} refuses as a real run would (exit 6, no plan) (rc {rc})")
        e.reset(vmonly=True)
        rc, out, calls, _ = e.run("run-wine.sh", [], {"RUN_DIR": rd10, "SMOKE_API": "d3d10", "RUN_DRY": "1", "O2G_AFR": "afr"})
        check(rc == 2 and "DRY RUN" not in out and not os.path.exists(rd10),
              f"run-wine dry (d3d10): GPU1_VM_ONLY + O2G_AFR=afr refused (exit 2) (rc {rc})")
        e.reset()
        os.rename(os.path.join(e.dlls, "d3d10core.dll"), os.path.join(e.dlls, "x.dll"))
        rc, out, calls, _ = e.run("run-wine.sh", [], {"RUN_DIR": rd10, "SMOKE_API": "d3d10", "RUN_DRY": "1"})
        check(rc == 1 and "MISSING " + os.path.join(e.dlls, "d3d10core.dll") in out and not calls and not os.path.exists(rd10),
              f"run-wine dry (d3d10): a missing d3d10core.dll: exit 1, named (rc {rc})")
        os.rename(os.path.join(e.dlls, "x.dll"), os.path.join(e.dlls, "d3d10core.dll"))
        rc, out, calls, _ = e.run("run-wine.sh", [], {"RUN_DIR": rd10, "SMOKE_API": "d3d9"})
        check(rc == 2 and not calls and not os.path.exists(rd10) and "SMOKE_API=d3d9 is not d3d11, d3d10 or d3d12" in out,
              f"run-wine: SMOKE_API=d3d9 refused, nothing started (rc {rc})")
        rc, out, calls, _ = e.run("run-wine.sh", ["--frames", "3"], {"RUN_DIR": rd10, "SMOKE_API": "d3d10"})
        w = has(calls, "wine")
        got = sorted(os.listdir(rd10)) if os.path.isdir(rd10) else []
        check(rc == 0 and len(w) == 1 and " ./d3d10smoke.exe --frames 3 " in w[0]
              and w[0].endswith("dllov=d3d10core,d3d11,dxgi=n;mscoree=d;mshtml=d;winemenubuilder.exe=d")
              and "d3d10smoke exit=0" in out,
              f"run-wine (d3d10, fake wine): runs ./d3d10smoke.exe with d3d10core,d3d11,dxgi=n (rc {rc})")
        check({"d3d10smoke.exe", "d3d10core.dll", "d3d11.dll", "dxgi.dll", "dxvk-info.txt"} <= set(got)
              and open(os.path.join(rd10, "d3d10smoke.exe")).read() == "fake d3d10 exe\n",
              f"run-wine (d3d10): exe and the three DLLs copied, dxvk-info.txt written ({got})")
        shutil.rmtree(rd10, ignore_errors=True)
        check(" vkd3d=unset vkd3dlog=unset " in w[0] if w else False,
              "run-wine (d3d10): no VKD3D_* variables outside SMOKE_API=d3d12")

        # SMOKE_API=d3d12 (the D3D12 variant, VKD3D-Proton fork + DXVK dxgi)
        rd12 = os.path.join(tmp, "rw12")
        d12 = {"RUN_DIR": rd12, "SMOKE_API": "d3d12", "VKD3D_DLLS": e.vkbuild}
        rc, out, calls, _ = e.run("run-wine.sh", ["--swapchain", "--frames", "3"], dict(d12, RUN_DRY="1"))
        copies = [l.split()[1] for l in out.splitlines() if l.startswith("copy ") and "sha256=" in l]
        check(rc == 0 and not calls and not os.path.exists(rd12),
              f"run-wine dry (d3d12): exit 0, no wine/gamescope, no run folder (rc {rc}, calls {len(calls)})")
        check(copies == [os.path.join(e.smoke, "bin", "d3d12smoke.exe"), os.path.join(e.dlls, "dxgi.dll"),
                         os.path.join(e.vkbuild, "d3d12", "d3d12.dll"), os.path.join(e.vkbuild, "d3d12core", "d3d12core.dll")],
              f"run-wine dry (d3d12): d3d12smoke.exe, DXVK dxgi.dll, d3d12.dll and d3d12core.dll from the build layout ({copies})")
        check("WINEDLLOVERRIDES=dxgi,d3d12,d3d12core=n;mscoree=d;mshtml=d;winemenubuilder.exe=d" in out.splitlines(),
              "run-wine dry (d3d12): overrides name dxgi, d3d12, d3d12core")
        check(f"VKD3D_CONFIG=no_descriptor_heap VKD3D_DEBUG=info VKD3D_LOG_FILE={rd12}/vkd3d.log" in out.splitlines()
              and "vkd3d-info.sh vkd3d.log d3d12core.dll" in out and "./d3d12smoke.exe --swapchain --frames 3" in out,
              "run-wine dry (d3d12): vkd3d heap path off, info log in the run folder, vkd3d-info after, the command")
        rc, out, calls, _ = e.run("run-wine.sh", [], dict(d12, RUN_DRY="1", VKD3D_CONFIG="force_static_cbv;no_descriptor_heap"))
        check(rc == 0 and "VKD3D_CONFIG=force_static_cbv;no_descriptor_heap VKD3D_DEBUG=info" in out,
              f"run-wine dry (d3d12): a VKD3D_CONFIG that already has no_descriptor_heap is kept as it is (rc {rc})")
        rc, out, calls, _ = e.run("run-wine.sh", [], dict(d12, RUN_DRY="1", VKD3D_DLLS=e.vkflat))
        copies = [l.split()[1] for l in out.splitlines() if l.startswith("copy ") and "sha256=" in l]
        check(rc == 0 and copies[2:] == [os.path.join(e.vkflat, "d3d12.dll"), os.path.join(e.vkflat, "d3d12core.dll")],
              f"run-wine dry (d3d12): a flat VKD3D_DLLS folder works too ({copies[2:]})")
        rc, out, calls, _ = e.run("run-wine.sh", [], {"RUN_DIR": rd12, "SMOKE_API": "d3d12", "RUN_DRY": "1"})
        check(rc != 0 and not calls and not os.path.exists(rd12) and "set VKD3D_DLLS" in out and "DRY RUN" not in out,
              f"run-wine dry (d3d12): VKD3D_DLLS unset: refused, nothing listed (rc {rc})")
        os.rename(os.path.join(e.vkbuild, "d3d12core", "d3d12core.dll"), os.path.join(e.vkbuild, "d3d12core", "x.dll"))
        rc, out, calls, _ = e.run("run-wine.sh", [], dict(d12, RUN_DRY="1"))
        check(rc == 1 and "MISSING " + os.path.join(e.vkbuild, "d3d12core.dll") in out and not calls,
              f"run-wine dry (d3d12): a missing d3d12core.dll: exit 1, named (rc {rc})")
        os.rename(os.path.join(e.vkbuild, "d3d12core", "x.dll"), os.path.join(e.vkbuild, "d3d12core", "d3d12core.dll"))
        rc, out, calls, _ = e.run("run-wine.sh", [], dict(d12, RUN_DRY="1", SMOKE_ARCH="win32"))
        copies = [os.path.basename(l.split()[1]) for l in out.splitlines() if l.startswith("copy ") and "sha256=" in l]
        check(rc == 0 and copies[:1] == ["d3d12smoke32.exe"], f"run-wine dry (d3d12, win32): the 32-bit exe ({copies[:1]})")
        for what, kw in (("GPU1_IN_VM", {"vm": True}), ("GPU_STOP", {"stop": True})):
            e.reset(**kw)
            rc, out, calls, _ = e.run("run-wine.sh", [], dict(d12, RUN_DRY="1"))
            check(rc == 6 and not calls and "DRY RUN" not in out and not os.path.exists(rd12),
                  f"run-wine dry (d3d12): {what} refuses as a real run would (exit 6, no plan) (rc {rc})")
        e.reset(vmonly=True)
        rc, out, calls, _ = e.run("run-wine.sh", [], dict(d12, RUN_DRY="1", O2G_AFR="afr"))
        check(rc == 2 and not calls and "DRY RUN" not in out,
              f"run-wine dry (d3d12): GPU1_VM_ONLY + O2G_AFR=afr refused (exit 2) (rc {rc})")
        e.reset()
        rc, out, calls, _ = e.run("run-wine.sh", ["--swapchain", "--frames", "3"], d12)
        w = has(calls, "wine")
        got = sorted(os.listdir(rd12)) if os.path.isdir(rd12) else []
        check(rc == 0 and len(w) == 1 and " ./d3d12smoke.exe --swapchain --frames 3 " in w[0]
              and w[0].endswith("dllov=dxgi,d3d12,d3d12core=n;mscoree=d;mshtml=d;winemenubuilder.exe=d")
              and "d3d12smoke exit=0" in out,
              f"run-wine (d3d12, fake wine): runs ./d3d12smoke.exe with dxgi,d3d12,d3d12core=n (rc {rc})")
        check(f" vkd3d=no_descriptor_heap vkd3dlog={rd12}/vkd3d.log " in (w[0] if w else ""),
              "run-wine (d3d12): the program gets VKD3D_CONFIG=no_descriptor_heap and the run folder's vkd3d.log")
        rd_read = lambda n: open(os.path.join(rd12, n)).read() if os.path.exists(os.path.join(rd12, n)) else ""
        check({"d3d12smoke.exe", "dxgi.dll", "d3d12.dll", "d3d12core.dll", "vkd3d-config.txt", "vkd3d-info.txt"} <= set(got)
              and rd_read("d3d12.dll") == "build d3d12" and rd_read("d3d12core.dll") == "build d3d12core"
              and rd_read("dxgi.dll") == "x dxgi.dll",
              f"run-wine (d3d12): exe, DXVK dxgi and the fork's d3d12 + d3d12core copied by name ({got})")
        info = rd_read("vkd3d-info.txt")
        check("no_heap_flag=yes" in info.splitlines() and "vkd3d_config=no_descriptor_heap" in info.splitlines()
              and "descriptor_path=unknown" in info.splitlines(),
              "run-wine (d3d12): vkd3d-info.txt written after the run (fake run: no log, path unknown, flag recorded)")
        shutil.rmtree(rd12, ignore_errors=True)
        rc, out, calls, _ = e.run("run-wine.sh", [], {"RUN_DIR": rd}, places=False)
        check(rc == 0 and len(has(calls, "wine")) == 1 and "GPU1_IN_VM not checked" in out,
              f"run-wine: no place known: runs with a note (rc {rc})")
        e.reset()
        rc, out, calls, secs = e.run("run-wine.sh", [], {"RUN_DIR": rd, "T_TOUCH_VM": "1"})
        ws = has(calls, "wineserver")
        check(secs < 8 and os.path.exists(os.path.join(rd, "GPU1_IN_VM.stopped")) and not e.wine_alive()
              and len(ws) == 1 and ws[0].split()[2:] == ["-k"],
              f"run-wine: GPU1_IN_VM appears mid-run: stopped in {secs:.1f} s, marked, wineserver -k (rc {rc})")

        # afr-check.sh (mode off: no verify CSV needed)
        od = os.path.join(tmp, "check")
        for what, kw in (("GPU1_IN_VM", {"vm": True}), ("GPU_STOP", {"stop": True})):
            e.reset(**kw)
            os.makedirs(os.path.join(od, "off"), exist_ok=True)
            write(os.path.join(od, "off", "keep"), "x", 0o644)
            rc, out, calls, _ = e.run("afr-check.sh", ["off", "3"], {"OUT_DIR": od})
            check(rc == 6 and not calls and os.path.exists(os.path.join(od, "off", "keep")),
                  f"afr-check: {what} exists: exit 6, nothing run, output folder untouched (rc {rc})")
        e.reset()
        rc, out, calls, _ = e.run("afr-check.sh", ["off", "3"], {"OUT_DIR": od})
        check(rc == 0 and "result: fake ok" in out and not os.path.exists(os.path.join(od, "off", "INVALID")),
              f"afr-check: no file: runs (rc {rc})")
        rc, out, calls, secs = e.run("afr-check.sh", ["off", "3"], {"OUT_DIR": od, "T_TOUCH_VM": "1"})
        check(rc == 6 and secs < 10 and os.path.exists(os.path.join(od, "off", "INVALID")) and "INVALID" in out,
              f"afr-check: GPU1_IN_VM appears mid-run: INVALID, exit 6, {secs:.1f} s (rc {rc})")

        # bench-afr.sh
        bd = os.path.join(tmp, "bench-out")
        base = {"OUT_DIR": bd, "LOOPS": "1", "FRAMES": "3"}
        for what, kw in (("GPU1_IN_VM", {"vm": True}), ("GPU_STOP", {"stop": True})):
            e.reset(**kw)
            rc, out, calls, _ = e.run("bench-afr.sh", ["gpu0", "gpu1"], base)
            check(rc == 6 and not calls and not os.path.exists(bd),
                  f"bench-afr: {what} exists: exit 6, no nvidia-smi, no bench, no output folder (rc {rc}, calls {len(calls)})")
        e.reset()
        rc, out, calls, _ = e.run("bench-afr.sh", ["gpu0", "gpu1"], base)
        runs = [c for c in has(calls, "bench") if c.split()[2] == "run"]
        check(rc == 0 and len(runs) == 2 and not has(calls, "nvidia-smi")
              and all(" --no-nvml " in c for c in runs)
              and any(c.split()[2] == "table" for c in has(calls, "bench")),
              f"bench-afr: no file: 2 runs, table, default GPU_SAMPLING=none: bench --no-nvml, no nvidia-smi (rc {rc})")
        rc, out, calls, _ = e.run("bench-afr.sh", ["gpu0"], dict(base, GPU_SAMPLING="gpu0"))
        runs = [c for c in has(calls, "bench") if c.split()[2] == "run"]
        check(rc == 0 and len(runs) == 1 and "--no-nvml" not in runs[0] and "--gpu1-interval-ms" not in runs[0]
              and not has(calls, "nvidia-smi"), f"bench-afr: GPU_SAMPLING=gpu0: NVML for GPU0 only, no nvidia-smi (rc {rc})")
        rc, out, calls, _ = e.run("bench-afr.sh", ["gpu0"], dict(base, GPU_SAMPLING="5"))
        runs = [c for c in has(calls, "bench") if c.split()[2] == "run"]
        check(rc == 0 and len(runs) == 1 and "--gpu1-interval-ms 5000 --nvml-min-ms 5000" in runs[0]
              and not has(calls, "nvidia-smi"), f"bench-afr: GPU_SAMPLING=5: GPU1 every 5 s (rc {rc})")
        for val, why in (("2", "rate not cleared"), ("7", "bad value")):
            rc, out, calls, _ = e.run("bench-afr.sh", ["gpu0"], dict(base, GPU_SAMPLING=val))
            check(rc == 2 and not calls, f"bench-afr: GPU_SAMPLING={val} ({why}): exit 2, nothing started (rc {rc})")
        clr = os.path.join(e.testing, "GPU_SAMPLING_CLEARED")
        write(clr, "2\n", 0o644)
        rc, out, calls, _ = e.run("bench-afr.sh", ["gpu0"], dict(base, GPU_SAMPLING="2"))
        runs = [c for c in has(calls, "bench") if c.split()[2] == "run"]
        os.remove(clr)
        check(rc == 0 and len(runs) == 1 and "--gpu1-interval-ms 2000 --nvml-min-ms 2000" in runs[0],
              f"bench-afr: GPU_SAMPLING=2 cleared next to the stop file: runs (rc {rc})")
        rc, out, calls, secs = e.run("bench-afr.sh", ["gpu0", "gpu1"], dict(base, T_TOUCH_VM="1"))
        runs = [c for c in has(calls, "bench") if c.split()[2] == "run"]
        check(rc == 6 and len(runs) == 1 and not has(calls, "nvidia-smi") and secs < 15
              and os.path.exists(os.path.join(bd, "gpu0", "INVALID")) and not has(calls, "bench")[-1].split()[2] == "table",
              f"bench-afr: GPU1_IN_VM during run 1: INVALID, no run 2, exit 6, {secs:.1f} s (rc {rc})")
        e.reset()
        rc, out, calls, _ = e.run("bench-afr.sh", ["gpu0", "gpu1"], dict(base, T_BENCH_RC="3"))
        runs = [c for c in has(calls, "bench") if c.split()[2] == "run"]
        check(rc == 6 and len(runs) == 1, f"bench-afr: bench says STOP (exit 3): series ended, exit 6 (rc {rc})")

        # GPU1_VM_ONLY (GPU1 kept for a VM): one GPU, fork in plain mode, steps that need GPU1 refused
        e.reset(vmonly=True)
        rd1 = os.path.join(tmp, "rw-one")
        rc, out, calls, _ = e.run("run-wine.sh", ["--frames", "3"], {"RUN_DIR": rd1, "O2G_AFR": "afr"})
        check(rc == 2 and not calls and not os.path.exists(rd1) and "REFUSED" in out and "GPU1_VM_ONLY" in out,
              f"run-wine: GPU1_VM_ONLY + O2G_AFR=afr: exit 2, nothing started (rc {rc}, calls {len(calls)})")
        rc, out, calls, _ = e.run("run-wine.sh", ["--frames", "3"], {"RUN_DIR": rd1, "O2G_AFR": "0"})
        w = has(calls, "wine")
        check(rc == 0 and len(w) == 1 and f"vmonly={e.vmonly} " in w[0],
              f"run-wine: GPU1_VM_ONLY, O2G_AFR=0: runs, the fork gets O2G_GPU1_VM_ONLY_FILE (rc {rc})")
        for mode in ("afr", "broadcast"):
            os.makedirs(os.path.join(od, mode), exist_ok=True)
            write(os.path.join(od, mode, "keep"), "x", 0o644)
            rc, out, calls, _ = e.run("afr-check.sh", [mode, "3"], {"OUT_DIR": od})
            check(rc == 2 and not calls and os.path.exists(os.path.join(od, mode, "keep")) and "REFUSED" in out,
                  f"afr-check {mode}: GPU1_VM_ONLY: exit 2, nothing run, output folder untouched (rc {rc})")
        rc, out, calls, _ = e.run("afr-check.sh", ["off", "3"], {"OUT_DIR": od})
        w = has(calls, "wine")
        check(rc == 0 and len(w) == 1 and "afr=unset" in w[0] and f"vmonly={e.vmonly} " in w[0],
              f"afr-check off: GPU1_VM_ONLY: runs on one GPU, no O2G_AFR (rc {rc})")
        e.reset(vmonly=True)
        rc, out, calls, _ = e.run("afr-check.sh", ["logical", "3"], {"OUT_DIR": od})
        w = has(calls, "wine")
        check(len(w) == 1 and " afr=logical " in w[0] and f"vmonly={e.vmonly} " in w[0] and "REFUSED" not in out,
              f"afr-check logical: GPU1_VM_ONLY: runs on one GPU with O2G_AFR=logical, the fork gets the VM-only place (calls {len(w)})")
        e.reset(vmonly=True)
        rc, out, calls, _ = e.run("afr-check.sh", ["logicalx", "3"], {"OUT_DIR": od})
        check(rc == 2 and not calls and "mode must be" in out, f"afr-check logicalx: unknown mode, exit 2, nothing run (rc {rc})")
        e.reset(vmonly=True)
        rc, out, calls, _ = e.run("run-wine.sh", ["--frames", "3"], {"RUN_DIR": rd1, "O2G_AFR": "logical"})
        w = has(calls, "wine")
        check(rc == 0 and len(w) == 1 and " afr=logical " in w[0],
              f"run-wine: GPU1_VM_ONLY, O2G_AFR=logical: runs (one GPU, logical owners) (rc {rc})")
        for v in ("logical2", "Logical", "afr"):
            e.reset(vmonly=True)
            rc, out, calls, _ = e.run("run-wine.sh", ["--frames", "3"], {"RUN_DIR": rd1 + v, "O2G_AFR": v})
            check(rc == 2 and not calls and not os.path.exists(rd1 + v),
                  f"run-wine: GPU1_VM_ONLY, O2G_AFR={v}: exit 2, nothing started (only exactly 'logical' is one-GPU) (rc {rc})")
        e.reset(vmonly=True)
        bd1 = os.path.join(tmp, "bench-one")
        rc, out, calls, _ = e.run("bench-afr.sh", ["gpu0", "afr"], dict(base, OUT_DIR=bd1))
        check(rc == 2 and not calls and not os.path.exists(bd1) and "bench-afr run 'afr'" in out,
              f"bench-afr gpu0 afr: GPU1_VM_ONLY: exit 2 before run 1, no output folder (rc {rc}, calls {len(calls)})")
        rc, out, calls, _ = e.run("bench-afr.sh", ["gpu1"], dict(base, OUT_DIR=bd1))
        check(rc == 2 and not calls, f"bench-afr gpu1: GPU1_VM_ONLY: exit 2 (rc {rc})")
        rc, out, calls, _ = e.run("bench-afr.sh", ["gpu0", "cpu-off"], dict(base, OUT_DIR=bd1))
        runs = [c for c in has(calls, "bench") if c.split()[2] == "run"]
        check(rc == 0 and len(runs) == 2 and not has(calls, "nvidia-smi"),
              f"bench-afr gpu0 cpu-off: GPU1_VM_ONLY: 2 runs, no nvidia-smi (rc {rc})")
        rc, out, calls, _ = e.run("bench-afr.sh", ["gpu0"], dict(base, GPU_SAMPLING="gpu0"))
        check(rc == 2 and not calls, f"bench-afr: GPU1_VM_ONLY with GPU_SAMPLING=gpu0: exit 2, nothing started (rc {rc})")
        e.reset()

        # dxvk-info.sh on a DXVK log (CRLF line ends, as Wine writes them) and a DLL with markers
        ld = os.path.join(tmp, "logs")
        os.makedirs(ld)
        with open(os.path.join(ld, "x_dxgi.log"), "w", newline="") as f:
            f.write("info:  DXVK: v3.2-15-gabc1234+\r\ninfo:  Build: x86_64\r\n")
        with open(os.path.join(ld, "x_d3d11.log"), "w", newline="") as f:
            f.write("info:  VK_EXT_descriptor_buffer:\r\ninfo:    descriptorBuffer               : 0\r\n"
                    "info:  VK_EXT_descriptor_heap:\r\ninfo:    descriptorHeap                 : 1\r\n"
                    "info:    descriptorHeap                 : 0\r\n"
                    "info:  Binding model: Descriptor heap\r\ninfo:  Binding model: Legacy\r\n")
        with open(os.path.join(ld, "d3d11.dll"), "wb") as f:
            f.write(b"\0junk\0v3.2-15-gabc1234+\0" + "Open2GPU (DXVK fork)".encode("utf-16-le") + b"\0\0")
        env = dict(os.environ, DXVK_CONFIG="dxvk.enableDescriptorHeap = False")
        p = subprocess.run(["bash", os.path.join(e.smoke, "dxvk-info.sh"), ld], capture_output=True, text=True, env=env)
        want = ["dll_version=v3.2-15-gabc1234+", "dll_kind=open2gpu-fork", "log_version=v3.2-15-gabc1234+",
                "descriptor_heap=1", "descriptor_buffer=0", "binding_model=Descriptor heap",
                "dxvk_config=dxvk.enableDescriptorHeap = False"]
        check(p.stdout.splitlines() == want,
              f"dxvk-info: version, fork marker, first device's heap/buffer, binding model, DXVK_CONFIG ({p.stdout.splitlines()})")
        with open(os.path.join(ld, "d3d11.dll"), "wb") as f:
            f.write(b"\0v3.1.1-240-g9e57fa0b\0")
        env = {k: v for k, v in os.environ.items() if k != "DXVK_CONFIG"}
        p = subprocess.run(["bash", os.path.join(e.smoke, "dxvk-info.sh"), ld], capture_output=True, text=True, env=env)
        check("dll_kind=no-open2gpu-marker" in p.stdout and "dll_version=v3.1.1-240-g9e57fa0b" in p.stdout,
              "dxvk-info: a stock DLL has no fork marker")
        check("dxvk_config=<unset>" in p.stdout.splitlines(), "dxvk-info: DXVK_CONFIG not set is written as <unset>")
        # a D3D9 run: DXVK logs the device to <exe>_d3d9.log (no d3d11 log); the d3d11 log wins when both exist
        l9 = os.path.join(tmp, "logs9")
        os.makedirs(l9)
        with open(os.path.join(l9, "x_d3d9.log"), "w", newline="") as f:
            f.write("info:  DXVK: v3.2-18-g4239fe63\r\ninfo:    descriptorHeap                 : 0\r\n"
                    "info:    descriptorBuffer               : 1\r\ninfo:  Binding model: Descriptor buffer\r\n")
        p = subprocess.run(["bash", os.path.join(e.smoke, "dxvk-info.sh"), l9, os.path.join(l9, "d3d9.dll")],
                           capture_output=True, text=True, env=env)
        got = p.stdout.splitlines()
        check(all(x in got for x in ("log_version=v3.2-18-g4239fe63", "descriptor_heap=0", "descriptor_buffer=1",
                                     "binding_model=Descriptor buffer")),
              f"dxvk-info: a D3D9 run's heap/buffer and binding model come from its d3d9 log ({got})")
        with open(os.path.join(l9, "x_d3d11.log"), "w", newline="") as f:
            f.write("info:    descriptorHeap                 : 1\r\ninfo:  Binding model: Descriptor heap\r\n")
        got = subprocess.run(["bash", os.path.join(e.smoke, "dxvk-info.sh"), l9], capture_output=True, text=True,
                             env=env).stdout.splitlines()
        check("descriptor_heap=1" in got and "binding_model=Descriptor heap" in got,
              f"dxvk-info: the d3d11 log comes first when both exist ({got})")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


MUTANTS = [
    ("gpu1-vm.sh", 'o2g_vm_set() { [[ -n $O2G_VMF && -e $O2G_VMF ]]; }', 'o2g_vm_set() { false; }'),
    ("gpu1-vm.sh", 'O2G_VMF="$(dirname "$O2G_STOPF")/GPU1_IN_VM"', 'O2G_VMF="$(dirname "$O2G_STOPF")/GPU1_IN_VMX"'),
    ("gpu1-vm.sh", 'if [[ -n $O2G_VMF ]]; then export O2G_GPU1_IN_VM_FILE=$O2G_VMF; fi', ':'),
    ("gpu1-vm.sh", 'if [[ -n $O2G_STOPF && -e $O2G_STOPF ]]; then', 'if false; then'),
    ("gpu1-vm.sh", 'O2G_GPU1_IN_VM_FILE:-}', 'O2G_GPU1_IN_VM_FILE_X:-}'),
    ("run-wine.sh", 'o2g_refuse_if_stopped            # exit 6, nothing started', ':'),
    ("run-wine.sh", '      if [[ -e $vmf ]]; then', '      if false; then'),
    ("run-wine.sh", '        kill -TERM "$main" 2>/dev/null\n', ''),
    ("run-wine.sh", '        "$ws" -k 2>/dev/null\n', ''),
    ("afr-check.sh", 'o2g_refuse_if_stopped            # exit 6 before the output folder is touched', ':'),
    ("afr-check.sh", 'if o2g_vm_set || [[ -e $out/run/GPU1_IN_VM.stopped ]]; then', 'if false; then'),
    ("bench-afr.sh", 'if o2g_vm_set || [[ -e $out/$label/app/GPU1_IN_VM.stopped ]]; then', 'if false; then'),
    ("bench-afr.sh", 'if (( ${brc:-0} == 3 )); then', 'if false; then'),
    ("bench-afr.sh", 'source "$here/gpu1-vm.sh"\no2g_refuse_if_stopped\n', 'source "$here/gpu1-vm.sh"\n'),
    ("gpu1-vm.sh", 'o2g_one_gpu() { [[ -n $O2G_VMOF && -e $O2G_VMOF ]]; }', 'o2g_one_gpu() { false; }'),
    ("gpu1-vm.sh", 'if [[ -n $O2G_VMOF ]]; then export O2G_GPU1_VM_ONLY_FILE=$O2G_VMOF; fi', ':'),
    ("gpu1-vm.sh", 'O2G_VMOF="$(dirname "$O2G_STOPF")/GPU1_VM_ONLY"', 'O2G_VMOF="$(dirname "$O2G_STOPF")/GPU1_VM_ONLYX"'),
    ("gpu1-vm.sh", '  exit 2\n}', '  return 0\n}'),
    ("run-wine.sh", 'if o2g_one_gpu && [[ -n ${O2G_AFR:-} && ${O2G_AFR} != 0 && ${O2G_AFR} != logical ]]', 'if false'),
    ("run-wine.sh", ' && ${O2G_AFR} != 0 && ${O2G_AFR} != logical ]]', ' && ${O2G_AFR} != logical ]]'),
    ("afr-check.sh", 'if o2g_one_gpu && [[ $mode != off && $mode != logical ]]', 'if false'),
    ("afr-check.sh", 'case $mode in broadcast|afr|logical|off) ;;', 'case $mode in broadcast|afr|off) ;;'),
    ("afr-check.sh", 'if o2g_one_gpu && [[ $mode != off && $mode != logical ]]', 'if o2g_one_gpu && [[ $mode != off ]]'),
    ("afr-check.sh", 'case $mode in broadcast|afr|logical|off) ;; *)', 'case $mode in *) ;; x)'),
    ("run-wine.sh", ' && ${O2G_AFR} != logical ]]', ' ]]'),
    ("run-wine.sh", ' && ${O2G_AFR} != logical ]]', ' && ${O2G_AFR} != logical* ]]'),
    ("run-wine.sh", ' && ${O2G_AFR} != logical ]]', ' && ${O2G_AFR,,} != logical ]]'),
    ("bench-afr.sh", '[[ $r == gpu0 || $r == cpu-off ]] ||', 'true ||'),
    ("bench-afr.sh", '  none)  SAMPLING_ARGS=(--no-nvml) ;;', '  none)  SAMPLING_ARGS=() ;;'),
    ("bench-afr.sh", 'if o2g_one_gpu && [[ $GPU_SAMPLING != none ]]; then', 'if false; then'),
    ("bench-afr.sh", 'sampling_gate "$GPU_SAMPLING" "${O2G_STOPF:-}"', ':'),
    ("bench-afr.sh", '  *) echo "GPU_SAMPLING must be', '  7) SAMPLING_ARGS=() ;;\n  *) echo "GPU_SAMPLING must be'),
    ("bench-afr.sh", 'env "$@" "$bench" run "${SAMPLING_ARGS[@]}" --label', 'env "$@" "$bench" run --label'),
    ("bench-afr.sh", 'if [[ ${#done_runs[@]} -ge 2 ]]; then "$bench" compare "${done_runs[@]}" | tee "$out/compare.txt"; fi',
     '[[ ${#done_runs[@]} -ge 2 ]] && "$bench" compare "${done_runs[@]}" | tee "$out/compare.txt"'),
    ("run-wine.sh", 'bash "\'"$here"\'/dxvk-info.sh" . > dxvk-info.txt 2>&1\n', ':\n'),
    ("run-wine.sh", '  d3d10) SMOKE_PROG=d3d10smoke; dlls=(d3d10core.dll d3d11.dll dxgi.dll) ;;', '  d3d10) SMOKE_PROG=d3d10smoke; dlls=(d3d11.dll dxgi.dll) ;;'),
    ("run-wine.sh", '  d3d10) SMOKE_PROG=d3d10smoke;', '  d3d10) SMOKE_PROG=d3d11smoke;'),
    ("run-wine.sh", '  *) echo "REFUSED: SMOKE_API=$SMOKE_API is not d3d11, d3d10 or d3d12. Nothing started." >&2; exit 2 ;;', '  *) SMOKE_PROG=d3d11smoke; dlls=(d3d11.dll dxgi.dll) ;;'),
    ("run-wine.sh", '  d3d12) SMOKE_PROG=d3d12smoke; dlls=(dxgi.dll) ;;', '  d3d12) SMOKE_PROG=d3d12smoke; dlls=() ;;'),
    ("run-wine.sh", '  d3d12) SMOKE_PROG=d3d12smoke;', '  d3d12) SMOKE_PROG=d3d11smoke;'),
    ("run-wine.sh", '    if [[ -f $VKD3D_DLLS/${d%.dll}/$d && ! -f $VKD3D_DLLS/$d ]]; then', '    if false; then'),
    ("run-wine.sh", '    dlls+=("$d")\n', ''),
    ("run-wine.sh", '  : "${VKD3D_DLLS:?', '  : "${VKD3D_DLLS-'),
    ("run-wine.sh", 'if [[ $SMOKE_PROG == d3d12smoke ]]; then vkd3d_run_env "$run"; fi', ':'),
    ("run-wine.sh", '    if [ "$SMOKE_PROG" = d3d12smoke ]; then bash', '    if false; then bash'),
    ("run-wine.sh", '    echo "VKD3D_CONFIG=$(vkd3d_config_with_no_heap "${VKD3D_CONFIG-}") VKD3D_DEBUG', '    echo "VKD3D_CONFIG=${VKD3D_CONFIG-} VKD3D_DEBUG'),
    ("run-wine.sh", '  [[ $SMOKE_PROG == d3d12smoke ]] && echo "then: vkd3d-info.sh', '  false && echo "then: vkd3d-info.sh'),
    ("run-wine.sh", '  exit "$miss"\nfi', '  exit 0\nfi'),
    ("run-wine.sh", 'if [[ ${RUN_DRY:-0} == 1 ]]; then', 'if false; then'),
    ("run-wine.sh", 'export WINEDLLOVERRIDES="$ovr=n;', 'export WINEDLLOVERRIDES="d3d11,dxgi=n;'),
    ("run-wine.sh", 'for i in "${!srcs[@]}"; do cp "${srcs[i]}" "$run/${dlls[i]}"; done', 'cp "${dlls[@]/#/$DXVK_DLLS/}" "$run/"'),
    ("run-wine.sh", 'sh -c \'"$0" "./$SMOKE_PROG.exe" "$@";', 'sh -c \'"$0" ./d3d11smoke.exe "$@";'),
    ("run-wine.sh", 'echo "DXVK_CONFIG=${DXVK_CONFIG-dxvk.enableDescriptorHeap = False}"', 'echo "DXVK_CONFIG=${DXVK_CONFIG-}"'),
    ("dxvk-info.sh", "| tr -d '\\r' ", ""),
    ("run-wine.sh", 'export DXVK_CONFIG="${DXVK_CONFIG-dxvk.enableDescriptorHeap = False}"', 'export DXVK_CONFIG="${DXVK_CONFIG-}"'),
    ("run-wine.sh", 'export DXVK_CONFIG="${DXVK_CONFIG-dxvk.enableDescriptorHeap = False}"', 'export DXVK_CONFIG="dxvk.enableDescriptorHeap = False"'),
    ("dxvk-info.sh", 'echo "dxvk_config=${DXVK_CONFIG-<unset>}"', 'echo "dxvk_config=<unset>"'),
    ("dxvk-info.sh", "-m1 -E '^info: +Binding model: ' \"$dir\"/*d3d11.log \"$dir\"/*d3d9.log 2>/dev/null | head -1",
     "-E '^info: +Binding model: ' \"$dir\"/*d3d11.log \"$dir\"/*d3d9.log 2>/dev/null | tail -1"),
    ("dxvk-info.sh", 'bm=${bm#*Binding model: }', 'bm=${bm#*Binding }'),
    ("dxvk-info.sh", "k=open2gpu-fork; else", "k=no-open2gpu-marker; else"),
    ("dxvk-info.sh", '-m1 -E "^info: +$1 +: [0-9]+" "$dir"/*d3d11.log "$dir"/*d3d9.log 2>/dev/null | head -1',
     '-E "^info: +$1 +: [0-9]+" "$dir"/*d3d11.log "$dir"/*d3d9.log 2>/dev/null | tail -1'),
    ("dxvk-info.sh", '[0-9]+" "$dir"/*d3d11.log "$dir"/*d3d9.log 2>/dev/null', '[0-9]+" "$dir"/*d3d11.log 2>/dev/null'),
    ("dxvk-info.sh", "-m1 -E '^info: +Binding model: ' \"$dir\"/*d3d11.log \"$dir\"/*d3d9.log", "-m1 -E '^info: +Binding model: ' \"$dir\"/*d3d11.log"),
    ("dxvk-info.sh", '[0-9]+" "$dir"/*d3d11.log "$dir"/*d3d9.log 2>/dev/null', '[0-9]+" "$dir"/*d3d9.log "$dir"/*d3d11.log 2>/dev/null'),
]


def mutate():
    global QUIET, FAIL, CHECKS
    QUIET = True
    caught = 0
    only = os.environ.get("MUTANT_ONLY", "")   # debugging: run only the mutants whose text contains this
    todo = [m for m in MUTANTS if only in m[1]]
    for f, old, new in todo:
        tmp = tempfile.mkdtemp(prefix="o2g-smoke-mut-")
        try:
            for g in FILES:
                shutil.copy2(os.path.join(HERE, g), tmp)
            p = os.path.join(tmp, f)
            s = open(p).read()
            if s.count(old) != 1:
                print(f"MUTANT NOT APPLIED {f}: {old[:60]!r}")
                FAIL, CHECKS = 0, 0
                return 1
            open(p, "w").write(s.replace(old, new))
            FAIL, CHECKS = 0, 0
            checks(tmp)
            ok = FAIL > 0
            caught += ok
            print(("caught   " if ok else "SURVIVED ") + f"{f}: {old.strip()[:70]}")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
    print(f"mutants: {caught}/{len(todo)} caught" + (f" (only '{only}')" if only else ""))
    return 0 if caught == len(todo) else 1


if __name__ == "__main__":
    if "--mutate" in sys.argv:
        sys.exit(mutate())
    checks(HERE)
    print(f"d3d11smoke GPU1_IN_VM: {CHECKS} checks, {FAIL} failed")
    sys.exit(1 if FAIL else 0)
