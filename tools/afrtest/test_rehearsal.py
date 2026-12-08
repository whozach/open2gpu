#!/usr/bin/env python3
"""Open2GPU: the end-to-end rehearsal on simulated GPU timings (CPU only; docs/rehearsal.md).

Builds simulated trees with the real runners (rehearse.py series: pacer, accept, split-claim, f5,
afr-compare, submit-trace) and one app run folder (rehearse.py app), then checks that every consumer reads them
and that none of them gives a simulated run a verdict:
  - o2g_simrun: the afrtest files, every one marked; the same command line as afrtest (--print-config,
    invalid values, the options it does not simulate); a live frame ring that fills while it runs
    (--sim-realtime); the submit trace;
  - the bench: summary.json "simulated": true, its text and table say SIMULATED;
  - p1b_report.py (pacer, accept, repeat, claim-pacer, claim-split): refused (exit 7, no numbers)
    without --allow-simulated; with it exit 8 and "Verdict: SIMULATED", never a PASS verdict; one
    simulated run among measured-looking ones refuses the whole tree;
  - frame_log_analysis.py: refused (7) without the flag, reads the files with it;
  - the frame ring reader (tools/framefeed/frame_ring.py): the records equal frames-detail.csv;
  - the app: Runs list (launcher.list_runs) shows the run with its frame summary, the Live page's
    FramesTail reads its frames, report export marks it SIMULATED;
  - no nvidia-smi call, and the real afrtest is never started (every run's log says SIMULATED);
  - GPU-PLAN.md's idle-flag O2G_PRERUN stops every runner with exit 3 before its first run.
Usage: tools/afrtest/test_rehearsal.py O2G_SIMRUN [--keep DIR]     SPDX-License-Identifier: MIT
"""
import csv
import glob
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
REPORT = os.path.join(HERE, "p1b_report.py")
FAIL = 0
CHECKS = 0


def check(cond, what):
    global FAIL, CHECKS
    CHECKS += 1
    FAIL += not cond
    print(("ok   " if cond else "FAIL ") + what)


def run(cmd, env=None, timeout=900):
    e = dict(os.environ)
    e.update({"VK_DRIVER_FILES": "/nonexistent/o2g-none.json", "VK_ICD_FILENAMES": "/nonexistent/o2g-none.json",
              "VK_LOADER_LAYERS_DISABLE": "~all~"})
    e.update(env or {})
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, env=e)
    return p.returncode, p.stdout + p.stderr


def report(mode, tree, allow=False):
    return run([sys.executable, REPORT, mode, tree] + (["--allow-simulated"] if allow else []))


def verdict_lines(out):
    return [x for x in out.splitlines() if x.startswith("Verdict:")]


def simrun_checks(sim, tmp):
    rc, out = run([sim, "--gpus", "gpu0,gpu1", "--steps", "100", "--print-config"])
    check(rc == 0 and out.startswith("pacer tick tick_hz 165.000") and "simulated 1" in out,
          f"o2g_simrun --print-config takes afrtest's command line: {out.strip()}")
    for bad in (["--pacer", "bogus"], ["--gpus", "gpu0,gpu1"], ["--list"], ["--latest-ready"], ["--dump-frame", "3"],
                ["--sim-jitter", "2"], ["--sim-nope", "1"]):
        rc, out = run([sim] + bad + ["--out", os.path.join(tmp, "never")])
        check(rc == 2 and not os.path.exists(os.path.join(tmp, "never")), f"o2g_simrun {' '.join(bad)}: exit 2, nothing written")
    # --fixed-start (tick at refresh / 2, starts one tick period apart), simulated: the same shown
    # rate as tick alone, without the queue wait; where frames barely keep up (22.5 ms per GPU),
    # a ring of 2 (--unshown 2) loses frames and the fixed start does not.
    res = {}
    for steps in ("585", "1100"):
        for name, extra in (("tick", []), ("fixed", ["--fixed-start"]), ("ring2", ["--unshown", "2"])):
            d = os.path.join(tmp, f"fs-{steps}-{name}")
            rc, out = run([sim, "--gpus", "gpu0,gpu1", "--steps", steps, "--tick-div", "2", "--frames", "600",
                           "--out", d] + extra)
            s = json.load(open(os.path.join(d, "summary.json"))) if rc == 0 else {}
            res[steps, name] = (rc, s.get("avg_fps", 0.0), s.get("latency_ms_p50", 0.0),
                                s.get("config", {}).get("fixed_start"))
    t, f, r = res["585", "tick"], res["585", "fixed"], res["585", "ring2"]
    check(t[0] == 0 and f[0] == 0 and abs(t[1] - 82.5) < 0.5 and abs(f[1] - 82.5) < 0.5 and f[2] + 30 < t[2]
          and f[3] in (True, "true") and t[3] in (False, "false"),
          f"--fixed-start, 12 ms frames: {f[1]:.1f} fps, latency p50 {f[2]:.1f} ms (tick alone {t[1]:.1f} fps, {t[2]:.1f} ms)")
    f2, r2 = res["1100", "fixed"], res["1100", "ring2"]
    check(f2[0] == 0 and r2[0] == 0 and abs(f2[1] - 82.5) < 0.5 and r2[1] < 70,
          f"--fixed-start, 22.5 ms frames: {f2[1]:.1f} fps (ring of 2: {r2[1]:.1f} fps; at 12 ms {r[1]:.1f} fps, {r[2]:.1f} ms)")
    d = os.path.join(tmp, "solo")
    ring = os.path.join(tmp, "solo.ring")
    rc, out = run([sim, "--gpus", "gpu0,gpu1", "--split", "2:3", "--steps", "584", "--frames", "300", "--warmup", "20",
                   "--trace-submit", "--hash-every", "1", "--feed", ring, "--out", d])
    files = sorted(os.listdir(d)) if os.path.isdir(d) else []
    s = json.load(open(os.path.join(d, "summary.json"))) if "summary.json" in files else {}
    check(rc == 0 and files == ["SIMULATED", "frames-detail.csv", "frames.csv", "submit-trace.csv", "summary.json"]
          and s.get("simulated") is True and s["config"].get("simulated") is True and s["frames"] == 300
          and [g.get("pci") for g in s.get("gpus", [])] == ["simulated", "simulated"]
          and s["driver"].startswith("SIMULATED") and "SIMULATED" in out,
          f"o2g_simrun writes afrtest's files, each run marked: {files}, {s.get('frames')} frames, {s.get('avg_fps', 0):.1f} fps")
    detail = list(csv.DictReader(open(os.path.join(d, "frames-detail.csv"))))
    counted = list(csv.DictReader(open(os.path.join(d, "frames.csv"))))
    check(len(detail) == 320 and len(counted) == 300 and int(counted[0]["frame"]) == 20
          and {r["gpu"] for r in counted} == {"0", "1"} and all(r["hash"].strip("0") for r in detail),
          f"frames-detail has every frame ({len(detail)}), frames.csv the counted ones ({len(counted)}), both GPUs, hashes")
    sys.path.insert(0, os.path.join(ROOT, "tools", "framefeed"))
    import frame_ring
    rd = frame_ring.RingReader(ring)
    recs = rd.poll()
    check(rd.state == "ok" and [r.frame for r in recs] == [int(r["frame"]) for r in detail]
          and [r.present_ns for r in recs] == [int(r["present_ns"]) for r in detail],
          f"frame ring: {len(recs)} records, the same frames and times as frames-detail.csv")
    rd.close()
    rc, out = run([sys.executable, os.path.join(HERE, "frame_log_analysis.py"), "trace", os.path.join(d, "submit-trace.csv")])
    check(rc == 7 and "REFUSED" in out, f"frame_log_analysis trace on simulated input: refused (exit {rc})")
    rc, out = run([sys.executable, os.path.join(HERE, "frame_log_analysis.py"), "trace",
                   os.path.join(d, "submit-trace.csv"), "--allow-simulated"])
    check(rc == 0 and out.startswith("SIMULATED INPUT") and "queue_submit" in out,
          f"frame_log_analysis trace --allow-simulated reads the simulated trace (exit {rc})")
    # live: the ring fills while the run goes (frames at their simulated times)
    ring2 = os.path.join(tmp, "live.ring")
    p = subprocess.Popen([sim, "--gpu", "gpu1", "--steps", "584", "--frames", "150", "--warmup", "0", "--sim-realtime",
                          "--feed", ring2, "--out", os.path.join(tmp, "live")], stdout=subprocess.DEVNULL)
    seen, t0 = [], time.time()
    rd = None
    while p.poll() is None and time.time() - t0 < 20:
        time.sleep(0.3)
        rd = rd or (frame_ring.RingReader(ring2) if os.path.exists(ring2) else None)
        if rd:
            seen.append(len(rd.poll()))
    p.wait()
    total = sum(seen) + (len(rd.poll()) if rd else 0)
    check(p.returncode == 0 and len([x for x in seen if x > 0]) >= 3 and total == 150,
          f"--sim-realtime: the ring grew over {len(seen)} polls ({seen[:6]}...), {total} records in the end")


def tree_checks(name, tree, sim_modes):
    runs = sorted(os.path.dirname(p) for p in glob.glob(os.path.join(tree, "**", "app"), recursive=True)
                  if os.path.exists(os.path.join(os.path.dirname(p), "summary.json")))
    marked = [r for r in runs if json.load(open(os.path.join(r, "summary.json"))).get("simulated") is True
              and json.load(open(os.path.join(r, "app", "summary.json"))).get("simulated") is True
              and os.path.exists(os.path.join(r, "app", "SIMULATED"))]
    logs = [r for r in runs if "SIMULATED: o2g_simrun" in open(os.path.join(r, "stdout.log")).read()]
    check(runs and len(marked) == len(runs) == len(logs),
          f"{name}: {len(runs)} run folders, every one marked in both summaries and app/SIMULATED, every log from o2g_simrun")
    for mode in sim_modes:
        rc, out = report(mode, tree)
        check(rc == 7 and verdict_lines(out) and verdict_lines(out)[0].startswith("Verdict: REFUSED") and "|" not in out,
              f"{name}: p1b_report {mode}: refused, no table (exit {rc})")
        rc, out = report(mode, tree, allow=True)
        v = verdict_lines(out)
        check(rc == 8 and v == [v[-1]] and v[-1].startswith("Verdict: SIMULATED") and "NOT an acceptance" in v[-1]
              and out.startswith("SIMULATED INPUT"),
              f"{name}: p1b_report {mode} --allow-simulated: exit 8, one verdict line: {v[-1] if v else '-'}")
        if mode.startswith("claim-"):
            # the rehearsal runs a claim series as the runner would (PREREG-1 amendment 2 pins included), so every
            # pair is valid and the claim rows are computed; a dropped pair here means the runner and the rules differ
            dropped = [x for x in out.splitlines() if "pair dropped" in x]
            check(not dropped and "INCOMPLETE" not in out and all(f"| {c} |" in out for c in ("6ms", "12ms", "24ms")),
                  f"{name}: p1b_report {mode} --allow-simulated: 5 valid pairs at every cost, claim rows computed"
                  + (f" (dropped: {dropped[:2]})" if dropped else ""))
    if any(m.startswith("claim-") for m in sim_modes):
        rc, out = run([sys.executable, REPORT, "--verdict", tree, "--allow-simulated"])
        check(rc == 8 and "rules computed" in out and "pair dropped" not in out and "NO VERDICT" not in out,
              f"{name}: --verdict --allow-simulated computes the rules on every pair (exit {rc})")


def mixed_check(tree, tmp):
    """One simulated run among runs without a mark: the whole tree is refused."""
    mixed = os.path.join(tmp, "mixed")
    shutil.copytree(tree, mixed)
    for p in glob.glob(os.path.join(mixed, "**", "SIMULATED"), recursive=True):
        os.remove(p)
    for p in glob.glob(os.path.join(mixed, "**", "*.json"), recursive=True):
        s = json.load(open(p))
        if not isinstance(s, dict):
            continue
        s.pop("simulated", None)
        (s.get("config") or {}).pop("simulated", None)
        json.dump(s, open(p, "w"))
    rc, out = report("pacer", mixed)
    check(rc in (0, 1, 2), f"the same tree with every mark removed is read as input (exit {rc}): the marks are what refuses it")
    one = sorted(glob.glob(os.path.join(mixed, "repeat", "*", "app")))[0]
    open(os.path.join(one, "SIMULATED"), "w").write("one simulated run\n")
    for mode in ("pacer", "claim-pacer"):
        rc, out = report(mode, mixed)
        check(rc == 7, f"one simulated run among unmarked ones: p1b_report {mode} refuses the whole tree (exit {rc})")
    os.remove(os.path.join(one, "SIMULATED"))
    s = json.load(open(os.path.join(os.path.dirname(one), "summary.json")))
    s["simulated"] = "yes"
    json.dump(s, open(os.path.join(os.path.dirname(one), "summary.json"), "w"))
    rc, out = report("pacer", mixed)
    check(rc == 7, f'"simulated": "yes" in one bench summary is enough (exit {rc})')


def prerun_stop_check(sim, tmp):
    """GPU-PLAN.md's idle-flag check (O2G_PRERUN) ends every runner with exit 3 before any run."""
    sys.path.insert(0, HERE)
    import rehearse
    st = rehearse.Stage(sim)
    try:
        for runner, extra in (("run_pacer_compare.sh", {"PARTS": "check"}), ("run_p1b_snap_accept.sh", {"PARTS": "repeat"}),
                              ("run_split_claim.sh", {}), ("run_submit_trace.sh", {}), ("run_f5.sh", {})):
            env = dict(st.env)
            env.update(extra)
            env["O2G_PRERUN"] = f'[ -e "{tmp}/IDLE_PAIR_READY" ] || {{ echo "STOP: GPU pair not idle"; exit 3; }}'
            o = os.path.join(tmp, "prerun-" + runner)
            p = subprocess.run(["bash", os.path.join(HERE, runner), o], env=env, capture_output=True, text=True, timeout=300)
            n = sum(1 for dp, dn, fn in os.walk(o) if "summary.json" in fn)
            check(p.returncode == 3 and n == 0 and "STOP: GPU pair not idle" in p.stdout,
                  f"{runner}: the idle-flag O2G_PRERUN of GPU-PLAN.md stops it with exit 3, {n} runs")
    finally:
        st.close()


def app_checks(sim, tmp):
    state = os.path.join(tmp, "state")
    env = {"XDG_STATE_HOME": state}
    rc, out = run([sys.executable, os.path.join(HERE, "rehearse.py"), "app", os.path.join(state, "open2gpu", "runs"),
                   "--simrun", sim], env)
    check(rc == 0, f"rehearse.py app: {out.strip()[-160:]}")
    code = r'''
import json, os, sys
sys.path.insert(0, sys.argv[1])
from o2gapp import launcher, live, paths, report
runs = launcher.list_runs()
r = runs[0] if runs else {}
tail = live.FramesTail(r.get("frames_csv", ""))
n = tail.poll()
st = tail.stats()
md = report.build(r["dir"]) if r else ""
out = report.export(r["dir"]) if r else None
print(json.dumps({"runs": len(runs), "in_runs_dir": str(paths.runs_dir()) in r.get("dir", ""), "sim": r.get("simulated"),
                  "fs": r.get("frame_summary"), "pacer": r.get("pacer_result"), "state": r.get("state"),
                  "exit": r.get("exit_code"), "tail": n, "has": st["has_frames"], "share": st["share"],
                  "md_sim": "SIMULATED run" in md.split("\n", 3)[2], "md_row": "| Simulated | yes: not a measurement |" in md,
                  "md_file": bool(out and os.path.exists(out))}))
'''
    rc, out = run([sys.executable, "-c", code, os.path.join(ROOT, "tools", "app")], env)
    try:
        j = json.loads(out.strip().splitlines()[-1])
    except (ValueError, IndexError):
        j = {}
        print(out[-2000:])
    fs = j.get("fs") or {}
    check(j.get("runs") == 1 and j.get("in_runs_dir") and j.get("sim") is True and j.get("state") == "ended"
          and j.get("exit") == 0, f"app Runs list: the simulated run, ended, exit 0, marked simulated ({j.get('runs')} run)")
    check(fs.get("frames") == 600 and fs.get("avg_fps", 0) > 0 and len(fs.get("share") or []) == 2,
          f"app frame summary from the run's frames.csv: {fs.get('frames')} frames, {fs.get('avg_fps')} fps, 2 GPUs")
    check(j.get("tail") == 600 and j.get("has") and len(j.get("share") or []) == 2,
          f"app Live page reader (FramesTail): {j.get('tail')} frames, both GPUs")
    check(j.get("md_sim") and j.get("md_row") and j.get("md_file"),
          "app report export: SIMULATED banner under the title, a Simulated row, report.md written")


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    sim = os.path.abspath(sys.argv[1])
    keep = sys.argv[sys.argv.index("--keep") + 1] if "--keep" in sys.argv else None
    tmp = tempfile.mkdtemp(prefix="o2g-test-rehearsal-")
    try:
        simrun_checks(sim, tmp)
        reh = [sys.executable, os.path.join(HERE, "rehearse.py"), "series"]
        trees = {}
        for name, extra, modes in (
                ("pacer", ["--parts", "check repeat"], ["pacer", "claim-pacer", "repeat"]),
                ("accept", ["--parts", "repeat"], ["accept"]),
                ("split-claim", [], ["claim-split"]),
                ("f5", [], []),
                ("afr-compare", [], []),
                ("submit-trace", [], [])):
            tree = os.path.join(tmp, name)
            rc, out = run(reh + [name, tree, "--simrun", sim] + extra)
            check(rc == 0 and "nvidia-smi calls 0" in out, f"rehearse.py series {name}: {out.strip().splitlines()[0] if out.strip() else rc}")
            tree_checks(name, tree, modes)
            trees[name] = tree
        rc, out = run([os.path.join(ROOT, "tools", "bench", "o2g-bench"), "table"] +
                      [os.path.join(trees["afr-compare"], r, "summary.json") for r in ("gpu0", "gpu1", "afr")])
        check(rc == 0 and "(SIMULATED)" in out and "SIMULATED runs" in out, "o2g-bench table marks the simulated runs")
        res = open(os.path.join(trees["afr-compare"], "results.md")).read() if os.path.exists(
            os.path.join(trees["afr-compare"], "results.md")) else ""
        check("SIMULATED" in res and "afr" in res, "run-afr-compare.sh results.md: the table says SIMULATED")
        tr = sorted(glob.glob(os.path.join(trees["submit-trace"], "*.trace.txt")))
        rep = open(os.path.join(trees["submit-trace"], "rehearsal-report.txt")).read()
        check(len(tr) == 3 and all(open(x).read().startswith("REFUSED") for x in tr)
              and "| queue_submit | 1 | 0 | 2041 | 1021 |" in rep,
              f"run_submit_trace.sh: {len(tr)} trace analyses, each refused as simulated by the runner; "
              "with --allow-simulated the injected stall at queue submission 1,021 is found")
        mixed_check(trees["pacer"], tmp)
        prerun_stop_check(sim, tmp)
        app_checks(sim, tmp)
        print(f"rehearsal: {CHECKS} checks, {FAIL} failed")
        return 1 if FAIL else 0
    finally:
        if keep:
            shutil.copytree(tmp, keep, dirs_exist_ok=True)
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
