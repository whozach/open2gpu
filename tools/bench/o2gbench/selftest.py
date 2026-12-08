# SPDX-License-Identifier: MIT
"""Self-test: unit tests, then end-to-end runs of the runner on a synthetic load.

1. unit tests in tools/bench/tests (fixed inputs, exact expected numbers)
2. synthetic 1-GPU run, 100 FPS, 3 s   -> checks avg FPS, 10 Hz sampling of every GPU, files
3. synthetic AFR run, 2 GPUs, 180 FPS   -> checks frames per GPU, alternation, compare speedup ~1.8x
4. optional, only when asked (--afrtest PATH --gpu N): a real headless GPU run with afrtest, to see real load
The synthetic load uses no GPU; it proves the measurement path, not GPU behaviour.
"""
import argparse
import os
import shutil
import sys
import tempfile
import unittest

from . import cli, guard, stats

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def _check(results, name, ok, detail=""):
    results.append((name, ok, detail))
    print(f"  [{'PASS' if ok else 'FAIL'}] {name}{'  ' + detail if detail else ''}")


GUARD_ARGS = []      # set by run(): ["--guard", PATH] or ["--no-guard"]


def _run(rundir, label, extra, cmd):
    ap = argparse.ArgumentParser()
    cli.add_run_opts(ap)
    ap.add_argument("command", nargs=argparse.REMAINDER)
    a = ap.parse_args(["--label", label, "--out", rundir, "--idle-seconds", "0.5"] + GUARD_ARGS + extra + ["--"] + cmd)
    rundir, s = cli.cmd_run(a, quiet=True)
    if (s["run"].get("guard_post_rc") or 0) >= guard.STOP:
        raise guard.GuardError(f"GPU guard says STOP after {label}: end the series and report")
    return rundir, s


def check_gpu_run(a, count=None):
    """The real GPU run (step 4) happens only when asked: --afrtest PATH and --gpu N, both given. A built
    afrtest is never picked up by itself, and there is no default GPU. Refused (SystemExit, before anything
    starts) when only one of the two is given or GPU N is not on this PC. count: number of NVIDIA GPUs
    (default: from sysfs, vendor and class only)."""
    afr, gpu = getattr(a, "afrtest", None), getattr(a, "gpu", None)
    if not afr and gpu is None:
        return None
    if not afr:
        raise SystemExit("selftest: --gpu needs --afrtest PATH (the real GPU run is made only when asked)")
    if gpu is None:
        raise SystemExit("selftest: name the GPU for the real run: --gpu 0 or --gpu 1 (there is no default)")
    if str(gpu) not in ("0", "1"):
        raise SystemExit(f"selftest: --gpu must be 0 or 1, not {gpu}")
    if count is None:
        from . import sysfs
        count = sum(1 for d in sorted(os.listdir(sysfs.default_root()))
                    if sysfs.is_nvidia_display(os.path.join(sysfs.default_root(), d))) \
            if os.path.isdir(sysfs.default_root()) else 0
    if int(gpu) >= count:
        raise SystemExit(f"selftest: there is no GPU{gpu} on this PC ({count} NVIDIA GPU(s) found); "
                         "on a PC with one card use --gpu 0")
    return afr


def run(a):
    global GUARD_ARGS
    g = guard.resolve(a.guard, a.no_guard)      # checked before anything starts
    guard.check_stop(g)
    exe = check_gpu_run(a)                      # the optional real GPU run: refused before anything starts
    GUARD_ARGS = ["--guard", g] if g else ["--no-guard"]
    results = []
    print("1. unit tests")
    suite = unittest.defaultTestLoader.discover(os.path.join(HERE, "tests"), top_level_dir=HERE)
    r = unittest.TextTestRunner(verbosity=0, stream=sys.stdout).run(suite)
    _check(results, f"unit tests ({r.testsRun} run)", r.wasSuccessful())

    base = a.keep or tempfile.mkdtemp(prefix="o2g-bench-selftest-")
    os.makedirs(base, exist_ok=True)
    py = sys.executable
    synth = [py, "-c", "import sys; sys.path.insert(0, sys.argv[1]); from o2gbench import synthload; synthload.main(sys.argv[2:])", HERE]
    try:
        print("2. synthetic single-GPU run (100 FPS, 3 s, no GPU work)")
        _, s1 = _run(os.path.join(base, "synth-single"), "synth-single", ["--scene", "synthetic", "--resolution", "none"],
                     synth + ["--out", "{FRAMES}", "--fps", "100", "--seconds", "3", "--gpus", "1"])
        _check(results, "command exit 0", s1["run"]["exit_code"] == 0)
        fps = s1.get("avg_fps") or 0
        _check(results, "avg FPS 100 +-3%", abs(fps - 100) < 3, f"got {fps:.2f}")
        _check(results, "mode single, GPU 1", s1["config"]["mode"] == "single" and s1["config"]["gpus"] == [1])
        hz = {k: v.get("sample_hz") or 0 for k, v in s1["gpus"].items()}
        _check(results, "every GPU sampled at >= 9 Hz", bool(hz) and all(v >= 9 for v in hz.values()),
               ", ".join(f"GPU{k} {v:.1f} Hz" for k, v in sorted(hz.items())))
        _check(results, "sampler CPU < 10% of one core", s1["run"]["sampler_cpu_pct"] < 10,
               f"{s1['run']['sampler_cpu_pct']:.2f}%")
        files = ["summary.json", "summary.txt", "gpu.csv", "frames.csv", "stdout.log"]
        _check(results, "output files written", all(os.path.exists(os.path.join(base, "synth-single", f)) for f in files))
        with open(os.path.join(base, "synth-single", "gpu.csv")) as f:
            head = f.readline().strip()
        _check(results, "gpu.csv header = METRICS.md columns first",
               head.startswith("t_ns,gpu,util_pct,mem_used_mib,pcie_tx_kbs,pcie_rx_kbs,pcie_gen,pcie_width,power_w"))

        print("3. synthetic AFR run (2 GPUs, 180 FPS, 3 s) + compare")
        _, s2 = _run(os.path.join(base, "synth-afr"), "synth-afr", ["--scene", "synthetic", "--resolution", "none"],
                     synth + ["--out", "{FRAMES}", "--fps", "180", "--seconds", "3", "--gpus", "0,1"])
        fpg = s2.get("frames_per_gpu") or {}
        _check(results, "mode afr, frames split 50/50", s2["config"]["mode"] == "afr" and
               abs(fpg.get("0", 0) - fpg.get("1", 0)) <= 1, str(fpg))
        _check(results, "perfect alternation (0 same-GPU repeats)", s2.get("same_gpu_repeats") == 0)
        c = stats.compare(s1, s2)
        _check(results, "compare speedup 1.8x +-3%", c["speedup"] and abs(c["speedup"] - 1.8) < 0.054,
               f"got {c['speedup']:.3f}x, verdict {c['verdict']}")
        print()
        print(cli.report.compare_text(s1, s2, c))
        print()

        if exe:
            print(f"4. real GPU run: afrtest on GPU{a.gpu}, 300 frames, headless")
            _, s3 = _run(os.path.join(base, "afrtest"), "afrtest", ["--scene", "afrtest", "--resolution", "1280x720"],
                         [exe, "--gpu", f"gpu{a.gpu}", "--size", "1280x720", "--frames", "300", "--warmup", "30",
                          "--out", "{APPDIR}", "--vram-cap-mib", "512"])
            ok = s3["run"]["exit_code"] == 0 and (s3.get("avg_fps") or 0) > 0
            g = (s3.get("gpus") or {}).get(str(a.gpu), {})
            _check(results, "afrtest ran and frames were read", ok, f"{s3.get('avg_fps') or 0:.1f} FPS")
            _check(results, f"GPU{a.gpu} shows load in the samples", (g.get("util_avg") or 0) > 50,
                   f"util avg {g.get('util_avg') or 0:.0f}%")
            print()
            print(cli.report.summary_text(s3))
            print()
        else:
            print("4. real GPU run skipped (only when asked: --afrtest PATH --gpu N)")
    finally:
        if not a.keep:
            shutil.rmtree(base, ignore_errors=True)
    failed = [r for r in results if not r[1]]
    print(f"\nselftest: {len(results) - len(failed)}/{len(results)} checks passed")
    return 1 if failed else 0
