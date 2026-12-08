#!/usr/bin/env python3
"""Open2GPU: end-to-end rehearsal on SIMULATED GPU timings (CPU only; docs/rehearsal.md).

  rehearse.py series NAME OUT [--simrun PATH] [--repeats N] [--parts "..."]
      NAME = pacer | accept | f5 | split-claim | afr-compare | submit-trace: runs the REAL runner
      script (run_pacer_compare.sh, run_p1b_snap_accept.sh, run_f5.sh, run_split_claim.sh,
      tools/bench/run-afr-compare.sh, run_submit_trace.sh) with o2g_simrun in place of afrtest, through the real bench
      runner, so OUT gets the same tree a GPU series would. Then the reports are run with
      --allow-simulated into OUT/rehearsal-report.txt.
  rehearse.py app RUNS_DIR [--simrun PATH] [--realtime]
      one app run folder (run.json as the app writes it, env.txt, log.txt, frames.csv,
      frames-detail.csv, summary.json, submit-trace.csv) in RUNS_DIR/<id>, for the app's Runs page,
      Live page (with --realtime the frames arrive at their simulated times) and report export.

Everything it writes is marked SIMULATED (OUT/SIMULATED, each run folder's app/SIMULATED,
"simulated": true in the summaries and run.json); the report and analysis tools refuse it unless
asked (--allow-simulated) and never give it a verdict.

What stands in for the GPU side: o2g_simrun (no Vulkan), a fake sysfs tree with two made-up GPUs
(O2G_SYS_PCI; nothing under the real /sys is read for GPU data), the bench with --no-nvml
(GPU_SAMPLING=none), a fake guard and stop file in a temporary folder (with SIMULATED stand-ins for the two-GPU
gate: a pair idle flag, idle-flag.sh and pair-refuse.sh that allow, pair_gate_fakes.py), and an nvidia-smi on PATH
that only counts calls (the rehearsal fails if any is made). The Vulkan loader is pointed at no
driver. The real stop file is never touched and is not needed: no GPU is used.
Exit: 0 rehearsal complete, 1 it failed (message says why), 2 usage.
SPDX-License-Identifier: MIT
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pair_gate_fakes  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
MARK = "SIMULATED rehearsal (tools/afrtest/rehearse.py): every run below comes from o2g_simrun, a model, not a GPU. Not a measurement.\n"

RUNNERS = {
    "pacer": ([os.path.join(HERE, "run_pacer_compare.sh")], ["pacer", "claim-pacer"]),
    "accept": ([os.path.join(HERE, "run_p1b_snap_accept.sh")], ["accept"]),
    "f5": ([os.path.join(HERE, "run_f5.sh")], []),
    "split-claim": ([os.path.join(HERE, "run_split_claim.sh")], ["claim-split"]),
    "afr-compare": ([os.path.join(ROOT, "tools", "bench", "run-afr-compare.sh")], []),
    "submit-trace": ([os.path.join(HERE, "run_submit_trace.sh")], []),
}

GUARD = """#!/usr/bin/env bash
# rehearsal guard: checks nothing (no GPU is used), writes the files a guard writes, says so
mkdir -p "$2"
echo "SIMULATED guard ($1): rehearsal, no GPU checked" > "$2/guard.$1.sim"
echo "SIMULATED guard $1 rc=0 (rehearsal, nothing checked)"
exit 0
"""

SMI = """#!/usr/bin/env bash
# rehearsal nvidia-smi: never asks a GPU; counts the call so the rehearsal can fail on it
echo "$*" >> "$O2G_REHEARSAL_SMI_LOG"
echo "nvidia-smi is not used in a rehearsal" >&2
exit 1
"""


def write(path, text, mode=0o644):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)
    os.chmod(path, mode)


def fake_sysfs(base):
    """Two made-up NVIDIA GPUs behind made-up ports (link Gen5 x16 and Gen4 x4), no AER counts.
    Returns the bus folder for O2G_SYS_PCI."""
    bus = os.path.join(base, "bus")
    root = os.path.join(base, "devices", "pci0000:00")
    os.makedirs(bus)
    for pci, port, speed, width in (("0000:01:00.0", "0000:00:01.1", "32.0 GT/s PCIe", "16"),
                                    ("0000:07:00.0", "0000:00:1d.0", "16.0 GT/s PCIe", "4")):
        d = os.path.join(root, port, pci)
        for k, v in {"vendor": "0x10de", "class": "0x030000", "max_link_speed": speed, "max_link_width": width,
                     "aer_dev_correctable": "TOTAL_ERR_COR 0"}.items():
            write(os.path.join(d, k), v + "\n")
        for k, v in {"current_link_speed": speed, "current_link_width": width, "max_link_speed": speed,
                     "max_link_width": width, "aer_dev_correctable": "TOTAL_ERR_COR 0",
                     "aer_dev_nonfatal": "TOTAL_ERR_NONFATAL 0", "aer_dev_fatal": "TOTAL_ERR_FATAL 0"}.items():
            write(os.path.join(root, port, k), v + "\n")
        os.symlink(d, os.path.join(bus, pci))
    return bus


def find_simrun(path):
    for p in ([path] if path else []) + [os.path.join(ROOT, "build", "afrtest", "o2g_simrun")]:
        if p and os.access(p, os.X_OK):
            out = subprocess.run([p, "--help"], capture_output=True, text=True, timeout=30).stdout
            if "SIMULATED" in out and os.path.basename(p).startswith("o2g_simrun"):
                return os.path.abspath(p)
    raise SystemExit("o2g_simrun not found (build it: cmake --build build/afrtest), or not a simulator")


class Stage:
    """The stand-ins for the GPU side, in a temporary folder."""

    def __init__(self, simrun, ramp_s="1.5"):  # the runners' default; PREREG-1 amendment 2 pins it in claim series
        self.tmp = tempfile.mkdtemp(prefix="o2g-rehearsal-")
        self.bin = os.path.join(self.tmp, "bin")
        self.guard = os.path.join(self.tmp, "testing", "tools", "guard")
        self.stop = os.path.join(self.tmp, "testing", "GPU_STOP")       # never created
        self.smi_log = os.path.join(self.tmp, "nvidia-smi.calls")
        write(self.guard, GUARD, 0o755)
        write(os.path.join(self.bin, "nvidia-smi"), SMI, 0o755)
        open(self.smi_log, "w").close()
        self.env = {k: v for k, v in os.environ.items()
                    if not k.startswith(("GPU_SAMPLING", "GUARD_NVML", "O2G_", "VK_", "PACER", "SPLITS", "PARTS",
                                         "REPEATS", "COSTS"))}
        self.env.update({
            "PATH": self.bin + os.pathsep + self.env.get("PATH", ""),
            "O2G_AFRTEST": simrun, "O2G_GUARD": self.guard, "O2G_GPU_GUARD": self.guard,
            "O2G_STOP_FILE": self.stop, "O2G_GPU_STOP_FILE": self.stop,
            "O2G_SYS_PCI": fake_sysfs(os.path.join(self.tmp, "sys")), "O2G_NVML_LIBRARY": "/nonexistent/no-nvml.so",
            "O2G_REHEARSAL_SMI_LOG": self.smi_log, "GPU_SAMPLING": "none",
            "IDLE_GAP": "0", "RAMP_S": ramp_s, "PAUSE": "0", "BENCH_IDLE_S": "0.1",
            # the runners' burn part starts its burner RAMP_S + 8 s in, for 4 s: the same window here
            "O2G_SIM_BURN": f"{float(ramp_s) + 8:g}:4:40",
            "VK_DRIVER_FILES": "/nonexistent/o2g-none.json", "VK_ICD_FILENAMES": "/nonexistent/o2g-none.json",
            "VK_LOADER_LAYERS_DISABLE": "~all~",
        })
        # the runners' two-GPU gate (pair idle flag, idle-flag.sh check-pair, pair-refuse.sh): SIMULATED stand-ins that allow
        self.env.update(pair_gate_fakes.install(os.path.join(self.tmp, "testing")))

    def smi_calls(self):
        with open(self.smi_log) as f:
            return [x for x in f.read().splitlines() if x]

    def close(self):
        shutil.rmtree(self.tmp, ignore_errors=True)


def run_folders(out):
    """Every bench run folder under out (<label>/summary.json with an app/ folder)."""
    found = []
    for dp, dn, fn in os.walk(out):
        if "summary.json" in fn and os.path.isdir(os.path.join(dp, "app")):
            found.append(dp)
    return sorted(found)


def series(name, out, simrun, repeats=None, parts=None):
    if name not in RUNNERS:
        raise SystemExit(f"unknown series {name} (one of {', '.join(RUNNERS)})")
    out = os.path.abspath(out)
    os.makedirs(out, exist_ok=True)
    write(os.path.join(out, "SIMULATED"), MARK)
    st = Stage(simrun)
    try:
        cmd, reports = RUNNERS[name]
        env = dict(st.env)
        if repeats:
            env["REPEATS"] = str(repeats)
        if parts:
            env["PARTS"] = parts
        if name == "submit-trace":  # a stall at every 1,021st GPU1 submission, for the analysis to find
            env["O2G_SIM_ARGS"] = "--sim-stall-every 1021 --sim-stall-ms 2"
        if name == "afr-compare":
            cmd = cmd + ["--afrtest", simrun, "--guard", st.guard, "--force", "--gap-seconds", "0",
                         "--out", out, "--frames", "300", "--warmup", "30"]
        else:
            cmd = cmd + [out]
        t = time.time()
        p = subprocess.run(["bash"] + cmd, env=env, cwd=out, capture_output=True, text=True, timeout=3600)
        with open(os.path.join(out, "rehearsal-runner.log"), "w") as f:
            f.write(p.stdout + p.stderr)
        runs = run_folders(out)
        problems = []
        if p.returncode not in (0, 7):  # 7 = the series' own report refused the simulated input, as it must
            problems.append(f"runner exit {p.returncode} (see rehearsal-runner.log)")
        if not runs:
            problems.append("no run folder written")
        unmarked = [r for r in runs if not os.path.exists(os.path.join(r, "app", "SIMULATED"))]
        if unmarked:
            problems.append(f"{len(unmarked)} run folder(s) without app/SIMULATED")
        smi = st.smi_calls()
        if smi:
            problems.append(f"{len(smi)} nvidia-smi call(s) made: {smi[:3]}")
        lines = [f"rehearsal {name}: {len(runs)} run folders, {time.time() - t:.0f} s, runner exit {p.returncode}, "
                 f"nvidia-smi calls {len(smi)}"]
        for mode in reports:
            r = subprocess.run([sys.executable, os.path.join(HERE, "p1b_report.py"), mode, out, "--allow-simulated"],
                               capture_output=True, text=True, timeout=600)
            lines.append(f"\n=== p1b_report.py {mode} --allow-simulated (exit {r.returncode})\n{r.stdout}{r.stderr}")
            if r.returncode != 8:
                problems.append(f"p1b_report {mode} --allow-simulated exit {r.returncode} (want 8)")
        for tr in ([os.path.join(r, "app", "submit-trace.csv") for r in runs] if name == "submit-trace" else []):
            r = subprocess.run([sys.executable, os.path.join(HERE, "frame_log_analysis.py"), "trace", tr, "--allow-simulated"],
                               capture_output=True, text=True, timeout=600)
            lines.append(f"\n=== frame_log_analysis.py trace {os.path.relpath(tr, out)} --allow-simulated "
                         f"(exit {r.returncode})\n{r.stdout}{r.stderr}")
            if r.returncode != 0:
                problems.append(f"frame_log_analysis trace {os.path.relpath(tr, out)} exit {r.returncode} (want 0)")
        with open(os.path.join(out, "rehearsal-report.txt"), "w") as f:
            f.write("\n".join(lines) + "\n")
        print(lines[0])
        for x in problems:
            print("FAILED: " + x)
        return 1 if problems else 0
    finally:
        st.close()


def app_run(runs_dir, simrun, realtime=False):
    """One app run folder of kind 'test' with the run record the app writes (launcher.Runner.start +
    the fields it adds at the end), from a simulated AFR run."""
    sys.path.insert(0, os.path.join(ROOT, "tools", "app"))
    from o2gapp import launcher  # the app's own record writer and readers
    rid = time.strftime("%Y%m%d-%H%M%S") + "-sim-rehearsal"
    d = os.path.join(os.path.abspath(runs_dir), rid)
    os.makedirs(d)
    argv = [simrun, "--gpus", "gpu0,gpu1", "--split", "2:3", "--steps", "584", "--frames", "600", "--warmup", "30",
            "--trace-submit", "--out", d]
    if realtime:
        argv.append("--sim-realtime")
    env_shown = {"O2G_AFR": "1", "O2G_SPLIT": "2:3", "O2G_PACER": "tick", "O2G_PACER_HZ": "165"}
    write(os.path.join(d, "env.txt"), "".join(f"{k}={v}\n" for k, v in env_shown.items()))
    write(os.path.join(d, "argv.txt"), " ".join(argv) + "\n")
    write(os.path.join(d, "SIMULATED"), MARK)
    rec = {"id": rid, "dir": d, "profile_id": "sim-rehearsal", "profile_name": "SIMULATED rehearsal (o2g_simrun)",
           "kind": "test", "enabled": True, "split": "2:3", "hidden": True,
           "frames_csv": os.path.join(d, "frames.csv"), "prefix": "", "wineserver": "",
           "guard": "", "guard_pre_rc": None, "guard_rc": None, "pid": None, "pid_start": None,
           "started": time.time(), "ended": None, "exit_code": None, "state": "running", "stopped_by_user": False,
           "simulated": True}
    launcher.write_record(rec)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("O2G_", "VK_"))}
    env.update({"VK_DRIVER_FILES": "/nonexistent/o2g-none.json", "VK_ICD_FILENAMES": "/nonexistent/o2g-none.json"})
    with open(os.path.join(d, "log.txt"), "w") as log:
        rc = subprocess.run(argv, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=600).returncode
        log.write(f"{launcher.EXIT_TAG}{rc}\n")
    rec.update({"exit_code": rc, "outer_exit": rc, "ended": time.time(), "state": "ended"})
    launcher._guard_fields(rec)       # what the app adds when a run ends (pacer line, frame summary)
    launcher.write_record(rec)
    print(f"rehearsal app run: {d} (exit {rc}, {rec.get('frame_summary', {}).get('frames', 0)} frames, SIMULATED)")
    return 0 if rc == 0 else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("series")
    s.add_argument("name", choices=sorted(RUNNERS))
    s.add_argument("out")
    s.add_argument("--simrun")
    s.add_argument("--repeats", type=int)
    s.add_argument("--parts")
    a = sub.add_parser("app")
    a.add_argument("runs_dir")
    a.add_argument("--simrun")
    a.add_argument("--realtime", action="store_true")
    ns = ap.parse_args(argv)
    simrun = find_simrun(ns.simrun)
    if ns.cmd == "series":
        return series(ns.name, ns.out, simrun, ns.repeats, ns.parts)
    return app_run(ns.runs_dir, simrun, ns.realtime)


if __name__ == "__main__":
    sys.exit(main())
