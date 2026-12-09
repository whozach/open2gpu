#!/usr/bin/env python3
"""CPU tests of run_single_gpu.sh (the single-GPU G3/C0'/G5 runner) with the fake testing-folder tools and fake afrtest of
single_fakes/ (o2g_simrun underneath): order of every call, ABBA, the arm's environment, what each run folder
records, and every stop and refusal. No GPU, no driver, no real guard.

usage: python3 -I test_single_runner.py PATH/TO/o2g_simrun [--mutants | --mutants-only]
  --mutants: also break run_single_gpu.sh in copies (MUTANTS) and require these tests to fail on each.
  --mutants-only: the mutation check alone (it runs the unbroken copy first); ctest runs it through
    tools/ci/if-mutants.sh (label mutants, skipped unless O2G_MUTANTS=1).
SPDX-License-Identifier: MIT
"""
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import single_rehearsal  # noqa: E402

RUNNER = os.path.join(HERE, "run_single_gpu.sh")
fails = checks = 0


def check(cond, what):
    global fails, checks
    checks += 1
    print(f"{'ok  ' if cond else 'FAIL'} {what}")
    fails += not cond
    if not cond and os.environ.get("O2G_TEST_FAIL_FAST"):  # the mutation check needs only the first failure
        sys.exit(1)


class Box:
    def __init__(self, tmp, sim, name):
        self.dir = os.path.join(tmp, name)
        os.makedirs(self.dir)
        self.t, self.layer = single_rehearsal.fake_testing(self.dir)
        self.series = os.path.join(self.dir, "series")
        self.sim = sim

    def touch(self, name, text=""):
        with open(os.path.join(self.t, name), "w") as f:
            f.write(text)

    def run(self, *args, timeout=600, **env):
        e = single_rehearsal.runner_env(self.t, self.layer, self.sim)
        e.update({k: str(v) for k, v in env.items()})
        for k in [k for k, v in env.items() if v is None]:
            e.pop(k, None)
        t0 = time.time()
        p = subprocess.run(["bash", RUNNER, *args, "--out", self.series], env=e, capture_output=True, text=True,
                           timeout=timeout)
        self.secs = time.time() - t0
        self.out = p.stdout + p.stderr
        try:
            self.calls = open(os.path.join(self.t, "calls.log")).read().splitlines()
        except OSError:
            self.calls = []
        return p.returncode

    def during_run(self, name):
        """Create T/name as soon as the first afrtest has started (not on a timer: a loaded machine is slow)."""
        def go():
            started = os.path.join(self.t, "afr_started")
            for _ in range(600):
                if os.path.exists(started):
                    time.sleep(0.2)
                    self.touch(name)
                    return
                time.sleep(0.05)
        threading.Thread(target=go, daemon=True).start()

    def guard_env(self):
        try:
            return open(os.path.join(self.t, "guard_env.log")).read().splitlines()
        except OSError:
            return []

    def afr(self):
        return [c for c in self.calls if c.startswith("afrtest ")]

    def meta(self, rel):
        return json.load(open(os.path.join(self.series, rel, "run-meta.json")))


def tests(sim):
    tmp = tempfile.mkdtemp(prefix="o2g-single-runner-")
    try:
        n = [0]

        def box():
            n[0] += 1
            return Box(tmp, sim, f"b{n[0]}")

        # --- dry run: prints everything, runs nothing
        b = box()
        rc = b.run("--cost", "12ms", "--stage", "both", "--dry-run")
        check(rc == 0 and not b.calls and not os.path.exists(b.series) and b.out.count("gpu-guard.sh pre") == 30
              and "DRY RUN" in b.out and "OPEN2GPU_AFR=1" in b.out,
              f"dry run: 30 runs printed, nothing called, no folder (exit {rc})")
        rc = b.run("--cost", "12ms", "--stage", "g3", "--dry-run", O2G_PACER="tick", O2G_SLOT_OWNER=None)
        check(rc == 0 and "WOULD REFUSE (exit 2): the environment sets O2G_PACER" in b.out
              and "WOULD STOP (exit 3): O2G_SLOT_OWNER is not set" in b.out and not b.calls,
              "dry run names what a real run would refuse")

        # --- a whole series: order of calls, ABBA, arms
        b = box()
        rc = b.run("--cost", "24ms", "--stage", "both")
        afr = b.afr()
        order = [c.split()[-1].split("/")[-2] for c in afr]
        want = [f"r{i:02d}" for i in range(1, 11)] + [x for i in range(1, 11)
                                                      for x in ((f"r{i:02d}-a", f"r{i:02d}-b") if i % 2 else (f"r{i:02d}-b", f"r{i:02d}-a"))]
        check(rc == 0 and order == want, f"30 runs, G3 then G5 in ABBA order (exit {rc})")
        check(all(("AFR=1 " in c) == c.split()[-1].split("/")[-2].endswith("-b") for c in afr),
              "OPEN2GPU_AFR=1 in arm B only (G3 and arm A without it)")
        seq = [c.split()[0] + ("" if c.split()[0] != "guard" else " " + c.split()[1]) for c in b.calls]
        body = seq[2:-1]
        # afrtest and the watch start together: either may log first
        norm = [x for k in range(0, len(body), 5) for x in body[k:k + 2] + sorted(body[k + 2:k + 4]) + body[k + 4:k + 5]]
        check(b.calls[0] == "idle check-pair" and b.calls[1] == "slot take rehearsal" and b.calls[-1] == "slot release rehearsal"
              and norm == ["refuse", "guard pre", "afrtest", "guard watch", "guard post"] * 30,
              "idle flag (pair mode: check-pair) checked first, then the slot taken, released last; per run: refuse, pre, then afrtest with "
              "its watch, then post")
        refuse_b = [c for c in b.calls if c.startswith("refuse") and "r01-b/app" in c]
        check(refuse_b and "AFR=1 KIND=perf" in refuse_b[0] and "--gpu gpu0 --pacer off --steps 1169 --frames 2000 "
              "--warmup 60 --inflight 2 --ramp-s 1.5" in refuse_b[0],
              "the refusal sees arm B's environment (perf) and the fixed command")
        m = b.meta("24ms/g5/r03-b")
        check(m["exit_code"] == 0 and m["kind"] == "perf" and m["arm"] == "b" and m["desktop_shared"] == "yes"
              and len(m["afrtest_sha256"]) == 64 and len(m["layer_sha256"]) == 64 and m["commit"]
              and "OPEN2GPU_AFR=1" in m["env"] and "VK_LOADER_DEBUG=layer" in m["env"], "run-meta.json records the run")
        r = os.path.join(b.series, "24ms/g5/r03-b")
        check(all(os.path.exists(os.path.join(r, f)) for f in ("guard.rc", "guard.pre.rc", "guard.post.rc", "guard.vm_running", "guard.vm_running.post",
                                                               "loader.log", "app/frames.csv", "app/frames-detail.csv"))
              and open(os.path.join(r, "guard.rc")).read() == "guard rc=0\n"
              and open(os.path.join(r, "guard.pre.rc")).read() == "guard rc=0\n", "every run folder has the report's inputs")
        check(not os.path.exists(os.path.join(b.t, ".gpu-lock")), "slot released")
        ge = b.guard_env()
        check(len(ge) == 90 and all(x.endswith(" NVML=0 KIND=perf") for x in ge),
              "every guard call (30 x pre, watch, post) gets GUARD_NVML=0 and RUN_KIND=perf")
        check(not any("verdict" in x.lower() for x in os.listdir(b.series)) and "Verdict" not in b.out,
              "verdict inputs only, no verdict text")
        rc = b.run("--cost", "24ms", "--stage", "g5")
        check(rc == 64 and "exists" in b.out and len(b.afr()) == 30, "a stage folder that exists: refused (no re-runs)")

        # --- C0' (G4): RUN_KIND=correctness, --frames 300 --hash-every 1, both arms, allowed while a VM runs
        b = box()
        rc = b.run("--cost", "12ms", "--stage", "c0", "--dry-run")
        check(rc == 0 and not b.calls and b.out.count("gpu-guard.sh pre") == 2 and "--hash-every 1" in b.out
              and "GUARD_NVML=0" in b.out and "RUN_KIND=correctness" in b.out, f"c0 dry run: 2 runs printed (exit {rc})")
        rc = b.run("--cost", "12ms", "--stage", "c0")
        afr = b.afr()
        check(rc == 0 and [c.split()[-1].split("/")[-2] for c in afr] == ["r01-a", "r01-b"]
              and "AFR=1 " not in afr[0] and "AFR=1 " in afr[1], f"c0: r01-a then r01-b, OPEN2GPU_AFR=1 in B only (exit {rc})")
        refuse = [c for c in b.calls if c.startswith("refuse")]
        check(len(refuse) == 2 and all("KIND=correctness" in c and "--steps 584 --frames 300 --warmup 60 --inflight 2 "
                                       "--ramp-s 1.5 --hash-every 1 --out" in c for c in refuse),
              "c0: the refusal sees RUN_KIND=correctness and the C0' command")
        ge = b.guard_env()
        check(len(ge) == 6 and all(x.endswith(" NVML=0 KIND=correctness") for x in ge),
              "c0: every guard call gets GUARD_NVML=0 and RUN_KIND=correctness")
        m = b.meta("12ms/c0/r01-b")
        rb = os.path.join(b.series, "12ms/c0/r01-b")
        la = open(os.path.join(b.series, "12ms/c0/r01-a/loader.log")).read()
        hashes = [r.split(",")[8] for r in open(os.path.join(rb, "app/frames-detail.csv")).read().splitlines()[1:]]
        check(m["kind"] == "correctness" and m["stage"] == "c0" and "--hash-every 1" in m["command"]
              and 'Insert instance layer "VK_LAYER_OPEN2GPU_afr"' in open(os.path.join(rb, "loader.log")).read()
              and "VK_LAYER_OPEN2GPU_afr" not in la and "VkLayer_open2gpu_afr.json" in la and hashes and all(hashes),
              "c0: run-meta says correctness; B's log inserts the layer, A's lists only the manifest file; every frame hashed")
        rc = b.run("--cost", "12ms", "--stage", "c0")
        check(rc == 64 and len(b.afr()) == 2, f"c0 folder exists: refused, no re-run (exit {rc})")
        rc = b.run("--cost", "12ms", "--stage", "both")
        check(rc == 0 and len(b.afr()) == 32, f"timing runs after C0' in the same series (exit {rc})")
        b = box()
        b.touch("GPU1_IN_VM")
        rc = b.run("--cost", "24ms", "--stage", "c0")
        r = os.path.join(b.series, "24ms/c0/r01-a")
        check(rc == 0 and len(b.afr()) == 2 and open(os.path.join(r, "guard.vm_running")).read().strip() == "yes",
              f"c0 while a VM runs: allowed, tagged vm_running yes (exit {rc})")
        b = box()
        b.touch("AFR_SLEEP", "2")
        b.during_run("GPU1_IN_VM")
        rc = b.run("--cost", "24ms", "--stage", "c0")
        check(rc == 3 and len(b.afr()) == 1 and not os.path.exists(os.path.join(b.series, "24ms/c0/r01-a/guard.invalid"))
              and "the GPU1 tag changed" in b.out,
              f"a VM starting during a C0' run: that run is not invalid, but the GPU1 tag changes, so the series stops "
              f"before r01-b (runbook v8 A2) (exit {rc})")

        # --- refusals before anything starts
        for name, env in (("O2G_PACER set", {"O2G_PACER": "tick"}), ("OPEN2GPU_AFR inherited", {"OPEN2GPU_AFR": "1"}),
                          ("VK_LOADER_DEBUG set", {"VK_LOADER_DEBUG": "all"}),
                          ("VK_LOADER_LAYERS_DISABLE set", {"VK_LOADER_LAYERS_DISABLE": "~all~"}),
                          ("O2G_GPU0 remap", {"O2G_GPU0": "0000:01:00.0"}), ("GPU_SAMPLING 5", {"GPU_SAMPLING": "5"}),
                          ("GUARD_NVML=1", {"GUARD_NVML": "1"})):
            b = box()
            rc = b.run("--cost", "12ms", "--stage", "g3", **env)
            check(rc == 2 and not b.calls and not os.path.exists(b.series), f"{name}: refused, nothing called (exit {rc})")
        for var in ("O2G_TESTING", "O2G_SLOT_OWNER", "O2G_LAYER_PATH"):
            b = box()
            rc = b.run("--cost", "12ms", "--stage", "g3", **{var: None})
            check(rc == 3 and not b.calls, f"{var} unset: stopped, nothing called (exit {rc})")
        b = box()
        os.remove(os.path.join(b.t, "tools", "gpu-guard.sh"))
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 3 and not b.calls, f"guard missing: stopped, nothing called (exit {rc})")
        for args in (("--cost", "9ms"), ("--cost", "12ms", "--stage", "g4"), ("--cost", "12ms", "--bogus")):
            b = box()
            check(b.run(*args) == 64 and not b.calls, f"usage {args}: exit 64")

        # --- the testing-folder tools say no
        b = box()
        b.touch("GPU_STOP")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 3 and not b.calls, f"GPU_STOP: stopped before the slot (exit {rc})")
        b = box()
        b.touch("GAME")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 4 and b.calls == ["idle check-pair", "slot take rehearsal"], f"a game running: slot busy, queued (exit {rc})")

        # --- the idle flag and the quiet gate (a runner started by hand, not through run-queue.sh)
        b = box()
        b.touch("IDLE_PAIR_REFUSE")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 2 and b.calls == ["idle check-pair"] and "REFUSED: idle flag (check-pair, GPU1 mode pair, rc 2)" in b.out,
              f"pair mode without a pair idle flag: refused before the slot, nothing started (exit {rc})")
        b = box()
        b.touch("GPU1_VM_ONLY")
        b.touch("IDLE_REFUSE")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 2 and b.calls == ["idle check"] and "REFUSED: idle flag (check, GPU1 mode single, rc 2)" in b.out,
              f"single mode (GPU1_VM_ONLY) without IDLE_GPU0_READY: refused before the slot (exit {rc})")
        b = box()
        b.touch("GPU1_VM_ONLY")
        b.touch("IDLE_PAIR_REFUSE")   # the pair flag does not matter in single mode
        rc = b.run("--cost", "12ms", "--stage", "g3")
        m = b.meta("12ms/g3/r01")
        check(rc == 0 and b.calls[0] == "idle check" and m["gpu1_present"] == "no" and m["gpu1_state"] == "vm-only-vfio"
              and m["gpu_mode"] == "single", f"single mode: idle check, run-meta gpu1_present no, vm-only-vfio (exit {rc})")

        # --- runbook v8: pair mode needs the first GPU1 touch of this boot (GPU1_TOUCH_OK boot_id=<this boot>)
        for what, change in (("no GPU1_TOUCH_OK", lambda b: os.remove(os.path.join(b.t, "GPU1_TOUCH_OK"))),
                             ("GPU1_TOUCH_OK of another boot", lambda b: b.touch("GPU1_TOUCH_OK", "boot_id=OTHER\n")),
                             ("GPU1_TOUCH_OK naming this boot only in a longer line",
                              lambda b: b.touch("GPU1_TOUCH_OK", f"boot_id={single_rehearsal.FAKE_BOOT} not\n")),
                             ("an unreadable boot id (and a touch file with an empty boot_id line)",
                              lambda b: (open(os.path.join(b.dir, "boot_id"), "w").close(),
                                         b.touch("GPU1_TOUCH_OK", "boot_id=\n")))):
            b = box()
            change(b)
            rc = b.run("--cost", "12ms", "--stage", "g3")
            why = "the boot id is unreadable" if "unreadable" in what else "needs GPU1_TOUCH_OK of this boot"
            check(rc == 2 and not b.calls and "needs GPU1_TOUCH_OK of this boot" in b.out and why in b.out,
                  f"pair mode, {what}: refused, nothing called (exit {rc})")
        b = box()
        os.remove(os.path.join(b.t, "GPU1_TOUCH_OK"))
        b.touch("GPU1_VM_ONLY")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 0, f"single mode needs no GPU1_TOUCH_OK (exit {rc})")
        b = box()
        os.remove(os.path.join(b.t, "GPU1_TOUCH_OK"))
        rc = b.run("--cost", "12ms", "--stage", "g3", "--dry-run")
        check(rc == 0 and not b.calls and "WOULD REFUSE (exit 2): GPU1 touch: no " in b.out,
              "dry run names the missing GPU1_TOUCH_OK")

        # --- runbook v8: the GPU1 tag (guard.gpu_mode) and the device pin
        b = box()
        rc = b.run("--cost", "12ms", "--stage", "g3")
        m = b.meta("12ms/g3/r05")
        check(rc == 0 and m["gpu1_present"] == "yes" and m["gpu1_state"] == "idle-unpolled" and m["gpu_mode"] == "pair"
              and m["device_pci"] == "0000:01:00.0" and m["device_name"] == "SIMULATED gpu0"
              and m["gpu0_pci_pin"] == "0000:01:00.0", f"pair mode: run-meta has the GPU1 tag and the device (exit {rc})")
        rc = b.run("--cost", "12ms", "--stage", "c0")
        check(rc == 0, f"the same series, same mode: a second stage runs (exit {rc})")
        b.touch("GPU1_VM_ONLY")
        n0 = len(b.calls)
        rc = b.run("--cost", "24ms", "--stage", "c0")
        check(rc == 3 and len(b.calls) == n0 and "a new GPU1 tag is a new series" in b.out,
              f"a series with pair-mode runs, now single mode: refused before anything starts (exit {rc})")
        b = box()
        b.touch("NO_GPU_MODE")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 3 and not b.afr() and "guard.gpu_mode missing" in b.out and b.calls[-1] == "slot release rehearsal",
              f"guard.gpu_mode missing: the series stops before afrtest (exit {rc})")
        b = box()
        b.touch("GPU_MODE", "triple\n")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 3 and not b.afr() and "'triple' unknown" in b.out, f"guard.gpu_mode unknown: stops (exit {rc})")
        b = box()
        b.touch("GPU_MODE", "single\n")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 3 and not b.afr() and "the GPU1 tag changed" in b.out,
              f"guard.gpu_mode differs from the runner's mode: stops before afrtest (exit {rc})")
        b = box()
        b.touch("AFR_SLEEP", "2")
        b.during_run("GPU1_VM_ONLY")
        rc = b.run("--cost", "24ms", "--stage", "c0")
        check(rc == 3 and len(b.afr()) == 1 and "the GPU1 tag changed" in b.out,
              f"GPU1 goes VM-only during a run: the next run's tag differs, the series stops (exit {rc})")
        b = box()
        b.touch("AFR_PCI", "0000:07:00.0")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 3 and len(b.afr()) == 1 and "stop-class: tell the test lead and the system owner" in b.out and "not GPU0 0000:01:00.0" in b.out
              and b.meta("12ms/g3/r01")["device_pci"] == "0000:07:00.0", f"a run on another device: series stops (exit {rc})")
        b = box()
        b.touch("AFR_PCI_STDOUT", "0000:07:00.0")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 3 and len(b.afr()) == 1 and "device unclear" in b.out,
              f"summary.json and the device line disagree: series stops (exit {rc})")
        b = box()
        b.touch("AFR_NO_DEVICE")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 3 and len(b.afr()) == 1 and "without recording its device" in b.out,
              f"a run that exits 0 without a device: series stops (exit {rc})")
        b = box()
        b.touch("AFR_PCI", "0000:02:00.0")
        rc = b.run("--cost", "12ms", "--stage", "g3", O2G_GPU0_PCI="0000:02:00.0")
        check(rc == 0 and b.meta("12ms/g3/r01")["gpu0_pci_pin"] == "0000:02:00.0", f"O2G_GPU0_PCI sets the pin (exit {rc})")
        for bad, want in (("01:00.0", 64), ("0000:07:00.0", 2)):
            b = box()
            rc = b.run("--cost", "12ms", "--stage", "g3", O2G_GPU0_PCI=bad)
            check(rc == want and not b.calls, f"O2G_GPU0_PCI={bad}: exit {rc} (want {want}), nothing called")
        for stage in ("g3", "g5", "both"):
            b = box()
            rc = b.run("--cost", "12ms", "--stage", stage, O2G_PRERUN=None)
            check(rc == 2 and not b.calls and "O2G_PRERUN is empty" in b.out,
                  f"timing stage {stage} without O2G_PRERUN: refused, nothing called (exit {rc})")
        b = box()
        rc = b.run("--cost", "12ms", "--stage", "c0", O2G_PRERUN=None)
        check(rc == 0 and len(b.afr()) == 2, f"c0 without O2G_PRERUN: allowed (correctness) (exit {rc})")
        b = box()
        rc = b.run("--cost", "12ms", "--stage", "g3", "--dry-run", O2G_PRERUN=None)
        check(rc == 0 and not b.calls and "WOULD REFUSE (exit 2): a timing stage needs O2G_PRERUN" in b.out
              and "idle-flag.sh check-pair" in b.out and "GPU1 mode pair" in b.out and "device pin 0000:01:00.0" in b.out, "dry run names the missing O2G_PRERUN and the idle flag check")

        # --- a TERM or INT to the runner itself
        def stop_runner(b, sig, group=False):
            """Start the runner, wait for its first afrtest, send sig to the runner (or its process group)."""
            e = single_rehearsal.runner_env(b.t, b.layer, b.sim)
            p = subprocess.Popen(["bash", RUNNER, "--cost", "12ms", "--stage", "g3", "--out", b.series], env=e,
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)
            started = os.path.join(b.t, "afr_started")
            for _ in range(600):
                if os.path.exists(started):
                    break
                time.sleep(0.05)
            time.sleep(0.3)
            if group:
                os.killpg(p.pid, sig)
            else:
                p.send_signal(sig)
            out, _ = p.communicate(timeout=120)
            b.out = out
            b.calls = open(os.path.join(b.t, "calls.log")).read().splitlines()
            return p.returncode

        for sig, group, what in ((signal.SIGTERM, False, "TERM to the runner"), (signal.SIGINT, False, "INT to the runner"),
                                 (signal.SIGTERM, True, "TERM to the runner's process group (as run-queue.sh)")):
            b = box()
            b.touch("AFR_SLEEP", "20")
            rc = stop_runner(b, sig, group)
            terms = [c for c in b.calls if c.startswith("TERM afrtest")]
            check(rc == 3 and terms == ["TERM afrtest"] and len(b.afr()) == 1
                  and os.path.exists(os.path.join(b.series, "12ms/g3/r01/STOP")) and b.calls[-1] == "slot release rehearsal"
                  and "one TERM to afrtest" in b.out,
                  f"{what}: afrtest gets exactly one TERM, STOP file, slot released, exit 3 (exit {rc}, {terms})")
        b = box()
        b.touch("AFR_SLEEP", "1")
        b.touch("AFR_IGNORE_TERM")
        e_wait = {"TERM_WAIT_S": "2"}
        os.environ.update(e_wait)  # runner_env copies os.environ minus the O2G_/VK_ names
        try:
            rc = stop_runner(b, signal.SIGTERM)
        finally:
            os.environ.pop("TERM_WAIT_S", None)
        kept = os.path.exists(os.path.join(b.t, ".gpu-lock"))
        os.remove(os.path.join(b.t, "AFR_IGNORE_TERM"))  # lets the fake end
        check(rc == 3 and kept and "no kill -9" in b.out and [c for c in b.calls if c.startswith("TERM afrtest")] == ["TERM afrtest ignored"],
              f"a TERM to the runner while afrtest ignores its TERM: left alone, slot kept, exit 3 (exit {rc})")
        b = box()
        os.makedirs(os.path.join(b.t, ".gpu-lock"))
        b.touch(".gpu-lock/owner", "someone")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 3 and not b.afr() and os.path.exists(os.path.join(b.t, ".gpu-lock")), f"slot held: stopped (exit {rc})")
        b = box()
        b.touch("GPU1_IN_VM")
        rc = b.run("--cost", "12ms", "--stage", "g5")
        check(rc == 2 and not b.afr() and not any(c.startswith("guard") for c in b.calls)
              and b.calls[-1] == "slot release rehearsal", f"GPU1_IN_VM: the perf run refused before the guard (exit {rc})")
        b = box()
        b.touch("PRE_RC", "1")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 3 and not b.afr() and open(os.path.join(b.series, "12ms/g3/r01/guard.pre.rc")).read() == "guard rc=1\n",
              f"guard pre refuses: nothing started, guard.pre.rc records it (exit {rc})")
        b = box()
        b.touch("POST_RC", "3")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 3 and len(b.afr()) == 1 and open(os.path.join(b.series, "12ms/g3/r01/guard.rc")).read() == "guard rc=3\n",
              f"guard post rc 3: the series stops after that run (exit {rc})")
        b = box()
        b.touch("POST_RC", "2")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 0 and len(b.afr()) == 10 and open(os.path.join(b.series, "12ms/g3/r10/guard.post.rc")).read()
              == "guard rc=2\n", f"guard post rc 2 (correctable AER): guard.post.rc, the series goes on (exit {rc})")
        # PREREG-SINGLE amendment v9: guard.noise (NVIDIA flip-timeout lines) = INVALID-noise, the series goes on
        b = box()
        b.touch("NOISE")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        noisy = [n for n in range(1, 11) if os.path.exists(os.path.join(b.series, f"12ms/g3/r{n:02d}/guard.noise"))]
        check(rc == 0 and len(b.afr()) == 10 and len(noisy) == 10 and b.out.count(" INVALID-noise (1 NVIDIA flip-timeout") == 10
              and "STOP" not in b.out, f"guard.noise after every run: noted, kept, the series goes on (exit {rc})")
        b = box()
        b.touch("NOISE")
        rc = b.run("--cost", "24ms", "--stage", "c0")
        check(rc == 0 and len([c for c in b.afr()]) > 0 and "STOP" not in b.out and " INVALID-noise (" in b.out
              and os.path.exists(os.path.join(b.series, "24ms/c0/r01-a/guard.noise")),
              f"guard.noise in a C0' series: noted, kept, the series goes on (exit {rc})")
        b = box()
        b.touch("AFR_RC", "1")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        check(rc == 1 and len(b.afr()) == 1 and b.meta("12ms/g3/r01")["exit_code"] == 1,
              f"afrtest fails: recorded, the series stops (exit {rc})")
        b = box()
        rc = b.run("--cost", "12ms", "--stage", "g3", O2G_PRERUN="exit 5")
        check(rc == 5 and not b.afr(), f"O2G_PRERUN fails: its exit code, nothing started (exit {rc})")

        # --- during a run
        b = box()
        b.touch("AFR_SLEEP", "3")
        b.during_run("GAME")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        terms = [c for c in b.calls if c.startswith("watch TERM")]
        r1 = os.path.join(b.series, "12ms/g3/r01")
        check(rc == 3 and len(b.afr()) == 1 and len(terms) == 1 and os.path.exists(os.path.join(r1, "guard.invalid"))
              and b.calls[-1] == "slot release rehearsal",
              f"a game starts during a run: the watch's one TERM, guard.invalid, series stops (exit {rc})")
        b = box()
        b.touch("AFR_SLEEP", "2")
        b.during_run("GPU1_IN_VM")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        r1 = os.path.join(b.series, "12ms/g3/r01")
        check(rc == 3 and len(b.afr()) == 1 and os.path.exists(os.path.join(r1, "guard.invalid"))
              and open(os.path.join(r1, "guard.rc")).read() == "guard rc=0\n",
              f"a VM starting during a timing run: guard.invalid with guard rc 0, the series still stops (exit {rc})")
        b = box()
        b.touch("AFR_SLEEP", "2")
        b.during_run("GPU_STOP")
        rc = b.run("--cost", "12ms", "--stage", "g3")
        pres = [c for c in b.calls if c.startswith("guard pre")]
        check(rc == 3 and len(b.afr()) == 1 and len(pres) == 1 and "GPU_STOP exists - stopping before g3/r02" in b.out,
              f"GPU_STOP appearing during a run: the runner stops before the next run's refusal and guard (exit {rc})")
        b = box()
        b.touch("AFR_SLEEP", "8")
        rc = b.run("--cost", "12ms", "--stage", "g3", RUN_TIMEOUT_S="1")
        check(rc == 3 and len(b.afr()) == 1 and os.path.exists(os.path.join(b.series, "12ms/g3/r01/timeout"))
              and b.meta("12ms/g3/r01")["timeout"] is True and b.secs < 8,
              f"a run past its timeout: one TERM, marked, series stops (exit {rc}, {b.secs:.1f} s)")
        b = box()
        b.touch("AFR_SLEEP", "1")
        b.touch("AFR_IGNORE_TERM")
        rc = b.run("--cost", "12ms", "--stage", "g3", RUN_TIMEOUT_S="1", TERM_WAIT_S="2", timeout=120)
        stuck_ok = (rc == 3 and "no kill -9" in b.out and "2 s after its TERM" in b.out and b.secs < 30 and os.path.exists(os.path.join(b.series, "12ms/g3/r01/STOP"))
                    and os.path.exists(os.path.join(b.t, ".gpu-lock")) and not os.path.exists(os.path.join(b.series, "12ms/g3/r02")))
        os.remove(os.path.join(b.t, "AFR_IGNORE_TERM"))  # lets the fake end
        check(stuck_ok, f"a run that ignores its TERM: left alone (no kill -9), slot kept, series stops (exit {rc})")
        b = box()
        rc = b.run("--cost", "12ms", "--stage", "g3", IDLE_GAP="1")
        check(rc == 0 and b.secs >= 9, f"idle gap: 9 gaps of 1 s between 10 runs ({b.secs:.1f} s)")
    finally:
        time.sleep(1.5)
        shutil.rmtree(tmp, ignore_errors=True)


MUTANTS = [  # run_single_gpu.sh: name, original (exactly once), replacement
    ("no ABBA", 'if [ $((i % 2)) -eq 1 ]; then runs+=', 'if true; then runs+='),
    ("arm B without the layer", 'if [ "$1" = b ]; then ENVW+=(OPEN2GPU_AFR=1); fi', ":"),
    ("no loader debug", "RUN_KIND=$KIND GPU_SAMPLING=none VK_LOADER_DEBUG=layer", "RUN_KIND=$KIND GPU_SAMPLING=none"),
    ("no refusal call", '[ "$rrc" = 0 ] || { echo "REFUSED before', 'true || { echo "REFUSED before'),
    ("guard pre ignored", '[ "$grc" = 0 ] || { echo "STOP: guard pre', 'true || { echo "STOP: guard pre'),
    ("no watch", 'env "${GUARDW[@]}" "$T/tools/gpu-guard.sh" watch "$run" "$pid"', "true"),
    ("guard post rc 3 goes on", 'if [ "$prc" -ge 3 ]; then', 'if [ "$prc" -ge 4 ]; then'),
    ("invalid run goes on", 'if [ -e "$run/guard.invalid" ] || [ "$wrc" = 3 ]; then', "if false; then"),
    ("an INVALID-noise run stops the series", 'if [ -e "$run/guard.noise" ] || [ -L "$run/guard.noise" ]; then echo "note:', 'if [ -e "$run/guard.noise" ] || [ -L "$run/guard.noise" ]; then echo "STOP"; exit 3; echo "note:'),
    ("INVALID-noise not noted", 'if [ -e "$run/guard.noise" ] || [ -L "$run/guard.noise" ]; then echo "note:', 'if false; then echo "note:'),
    ("guard.noise removed by the runner", '  if [ -e "$run/guard.invalid" ] || [ "$wrc" = 3 ]; then echo "STOP: $s/$n marked invalid',
     '  rm -f "$run/guard.noise"\n  if [ -e "$run/guard.invalid" ] || [ "$wrc" = 3 ]; then echo "STOP: $s/$n marked invalid'),
    ("failed run goes on", 'if [ "$arc" != 0 ]; then echo "FAILED', 'if false; then echo "FAILED'),
    ("no timeout", '[ $((SECONDS - start)) -ge "$RUN_TIMEOUT_S" ]', "false"),
    ("stuck run waited for", 'then stuck=1; break; fi', "then :; fi"),
    ("slot released while stuck", "    SLOT=0   # keep the slot lock", "    :   # keep the slot lock"),
    ("busy slot not queued", "  4) echo \"$slot_out (queued", "  44) echo \"$slot_out (queued"),
    ("environment not checked", '[ ${#bad_env[@]} -eq 0 ] || { echo "REFUSED: the environment', 'true || { echo "REFUSED: the environment'),
    ("sampling allowed", "case ${GPU_SAMPLING:-none} in none) ;;", "case ${GPU_SAMPLING:-none} in *) ;;"),
    ("re-run into a series", '[ ! -e "$OUT/$COST/$s" ] || { echo "REFUSED:', 'true || { echo "REFUSED:'),
    ("no idle gap", '[ "$LAST_END" = 0 ] || [ "$w" -le 0 ] || { sleep "$w" & wait $!; }', ":"),
    ("dry run runs", 'if [ "$DRY" = 1 ]; then', "if false; then"),
    ("exit code not recorded", '"exit_code": $arc,', '"exit_code": 0,'),
    ("c0 as a timing kind", "c0) KIND=correctness ;;", "c0) KIND=perf ;;"),
    ("c0 without hashes", "--ramp-s 1.5 --hash-every 1 --out", "--ramp-s 1.5 --out"),
    ("c0 with the timing frame count", "--frames 300 --warmup", "--frames 2000 --warmup"),
    ("c0 only one arm", 'runs+=("c0 r01-a a" "c0 r01-b b")', 'runs+=("c0 r01-a a")'),
    ("guard with NVML", "GUARDW=(RUN_KIND=$KIND GUARD_NVML=0)", "GUARDW=(RUN_KIND=$KIND)"),
    ("guard always told perf", "GUARDW=(RUN_KIND=$KIND GUARD_NVML=0)", "GUARDW=(RUN_KIND=perf GUARD_NVML=0)"),
    ("GUARD_NVML=1 accepted", "case ${GUARD_NVML-0} in 0) ;;", "case ${GUARD_NVML-0} in *) ;;"),
    ("no guard.pre.rc", 'echo "guard rc=$grc" > "$run/guard.pre.rc"', ":"),
    ("no guard.post.rc", 'echo "guard rc=$prc" > "$run/guard.post.rc"', ":"),
    ("GPU_STOP not checked before a run", '[ ! -e "$T/GPU_STOP" ] || { echo "STOP: $T/GPU_STOP exists - stopping', 'true || { echo "'),
    ("afrtest in the runner's session (a group TERM reaches it twice)", 'setsid env "${ENVW[@]}" "$B"', 'env "${ENVW[@]}" "$B"'),
    ('no TERM or INT trap', 'trap on_stop TERM INT', ':'),
    ('TERM not forwarded to afrtest', '    [ -e "$run/guard.invalid" ] || kill -TERM "$pid" 2>/dev/null\n    local w=$SECONDS', '    local w=$SECONDS'),
    ('no STOP file on a runner TERM', '    echo "runner stopped (TERM or INT)" > "$run/STOP"', ':'),
    ('slot released while afrtest ignores the TERM', '      SLOT=0   # afrtest still runs: the slot stays taken\n    fi\n  else', '      :\n    fi\n  else'),
    ('timing stage without O2G_PRERUN accepted', '[ "$prerun_missing" = 0 ] || { echo "REFUSED: stage', 'true || { echo "REFUSED: stage'),
    ('c0 needs O2G_PRERUN too', '[ "$KIND" != perf ] || [ -n "${O2G_PRERUN:-}" ] || prerun_missing=1', '[ -n "${O2G_PRERUN:-}" ] || prerun_missing=1'),
    ('no idle flag check', '[ "$irc" = 0 ] || { echo "REFUSED: idle flag', 'true || { echo "REFUSED: idle flag'),
    ('GPU1 mode ignores the markers', 'MODE=pair; [ ! -e "$T/GPU1_VM_ONLY" ] && [ ! -e "$T/GPU1_IN_VM" ] || MODE=single', 'MODE=pair'),
    ('idle flag not chosen by mode', 'IDLE_CMD=$([ "$MODE" = pair ] && echo check-pair || echo check)', 'IDLE_CMD=check'),
    ('GPU1 tag always yes / idle-unpolled', '[ "$1" = pair ] && echo "yes idle-unpolled" || echo "no vm-only-vfio"', 'echo "yes idle-unpolled"'),
    ('a series with another tag accepted', '[ -z "$other" ] || { echo "STOP: $OUT has runs tagged', 'true || { echo "STOP: $OUT has runs tagged'),
    ('guard.gpu_mode missing accepted', '    "") echo "STOP: guard.gpu_mode missing after guard pre of $s/$n (fail closed); the series stops"; exit 3 ;;', '    "") ;;'),
    ('guard.gpu_mode change accepted', '[ "$gm" = "$MODE" ] || { echo "STOP: guard.gpu_mode says', 'true || { echo "STOP: guard.gpu_mode says'),
    ('guard.gpu_mode unknown accepted', '    *) echo "STOP: guard.gpu_mode \'$gm\' unknown before $s/$n (fail closed); the series stops"; exit 3 ;;', '    *) ;;'),
    ('a run on another device accepted', 'if [ -n "$dpci" ] && [ "$dpci" != "$GPU0_PCI" ]; then', 'if false; then'),
    ('summary and device line may disagree', 'if s and l and s[0] != l[0]:', 'if False:'),
    ('device unclear not a stop', 'if [ -n "$dwhy" ]; then echo "STOP', 'if false; then echo "STOP'),
    ('a run without a device accepted', 'if [ -z "$dpci" ] && [ "$arc" = 0 ]; then', 'if false; then'),
    ('run-meta records the pin, not the device', '"device_pci": "$dpci",', '"device_pci": "$GPU0_PCI",'),
    ('O2G_GPU0_PCI ignored', 'GPU0_PCI=${O2G_GPU0_PCI:-0000:01:00.0}', 'GPU0_PCI=0000:01:00.0'),
    ('pin format unchecked', '[[ $GPU0_PCI =~ ^[0-9a-f]{4}:[0-9a-f]{2}:[0-9a-f]{2}\\.[0-7]$ ]] ||', 'true ||'),
    ('pin on GPU1 accepted', 'case $GPU0_PCI in 0000:07:00.*) echo "REFUSED', 'case $GPU0_PCI in 0000:99:00.*) echo "REFUSED'),
    ('GPU1_TOUCH_OK not required', 'tw=$(touch_why); [ -z "$tw" ] || { echo "REFUSED: GPU1 mode pair needs', 'tw=; [ -z "$tw" ] || { echo "REFUSED: GPU1 mode pair needs'),
    ('GPU1_TOUCH_OK of any boot', 'grep -qx "boot_id=$cur" "$T/GPU1_TOUCH_OK" ||', 'grep -q "boot_id=" "$T/GPU1_TOUCH_OK" ||'),
    ('GPU1_TOUCH_OK matched inside a line', 'grep -qx "boot_id=$cur" "$T/GPU1_TOUCH_OK" ||', 'grep -q "boot_id=$cur" "$T/GPU1_TOUCH_OK" ||'),
    ('an unreadable boot id accepted', '[[ $cur =~ ^[0-9a-f-]{8,64}$ ]] || { echo "the boot id is unreadable (fail closed)"; return 0; }', ':'),
    ('GPU1_TOUCH_OK required in single mode too', '  [ "$MODE" = pair ] || return 0\n  local cur;', '  local cur;'),
]


def mutants(sim):
    src = open(RUNNER).read()
    survivors = []
    with tempfile.TemporaryDirectory() as tmp:
        for f in ("run_single_gpu.sh", "single_rehearsal.py", "test_single_runner.py"):
            shutil.copy(os.path.join(HERE, f), tmp)
        shutil.copytree(os.path.join(HERE, "single_fakes"), os.path.join(tmp, "single_fakes"))
        # the copy's ROOT (../..) has no git tree: the runner records 'unknown' as the commit there

        def run(text):
            with open(os.path.join(tmp, "run_single_gpu.sh"), "w") as f:
                f.write(text)
            return subprocess.run([sys.executable, "-I", os.path.join(tmp, "test_single_runner.py"), sim],
                                  capture_output=True, text=True, timeout=1200,
                                  env=dict(os.environ, O2G_TEST_FAIL_FAST="1")).returncode

        if run(src) != 0:
            p = subprocess.run([sys.executable, "-I", os.path.join(tmp, "test_single_runner.py"), sim],
                               capture_output=True, text=True, timeout=1200)
            print("the unmutated runner does not pass in the copy:")
            print("\n".join(x for x in (p.stdout + p.stderr).splitlines() if not x.startswith("ok"))[-3000:])
            return 1
        for name, old, new in MUTANTS:
            if src.count(old) != 1:
                print(f"STALE mutant '{name}': its text occurs {src.count(old)} times")
                survivors.append(name)
            elif run(src.replace(old, new, 1)) == 0:
                print(f"SURVIVED '{name}'")
                survivors.append(name)
    print(f"single runner mutants: {len(MUTANTS) - len(survivors)}/{len(MUTANTS)} caught")
    return 1 if survivors else 0


def main():
    args = [a for a in sys.argv[1:] if a not in ("--mutants", "--mutants-only")]
    if len(args) != 1:
        print(__doc__)
        return 64
    sim = os.path.abspath(args[0])
    if "--mutants-only" in sys.argv:
        return mutants(sim)
    tests(sim)
    print(f"single runner: {checks} checks, {fails} failed")
    if fails:
        return 1
    return mutants(sim) if "--mutants" in sys.argv else 0


if __name__ == "__main__":
    sys.exit(main())
