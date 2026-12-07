#!/usr/bin/env python3
"""Open2GPU: the single-GPU overhead report (noise gate N0 and O1-O3 of the single-GPU runbook's
pre-registered criteria). Exact order-statistic interval, no random numbers: an independent re-implementation
must give the same numbers (numbers.tsv).

usage: single_report.py SERIES [--allow-simulated]
Layout (one folder per cost, each cost its own series; run_single_gpu.sh writes it):
  SERIES/<cost>/g3/rNN/            10 runs of the A-arm command (noise gate N0)
  SERIES/<cost>/g5/rNN-a/, rNN-b/  10 pairs in ABBA order, A = no layer, B = the layer loaded with AFR off
  cost: 6ms | 12ms | 24ms (steps 291 | 584 | 1169); NN = 01..10
Each run folder: app/frames.csv, app/frames-detail.csv, app/summary.json (afrtest), guard.rc,
guard.vm_running (yes|no), loader.log (VK_LOADER_DEBUG=layer output), run-meta.json (exit_code, kind, commit,
afrtest_sha256, layer_sha256, desktop_shared).
Counted frames = the frames listed in app/frames.csv (never 'frame >= warmup': with --ramp-s the ramp frames
are in frames-detail.csv too); their present_ns are read from app/frames-detail.csv. Intervals = the
consecutive differences of those present_ns, in ms (2000 frames -> 1999 intervals).
Per run: median interval; p99 interval (linear interpolation between order statistics, position
0.99 * (n - 1)); 1% low = mean of the slowest ceil(1% of n) intervals, in ms (fps = 1000 / that, shown only).
Pair difference d = 100 * (B - A) / A for every metric (positive = B slower). Sorted d(1)..d(10):
interval [d(2), d(9)]. N0 spread = 100 * (max - min) / median over 10 runs (median of 10 = mean of the
5th and 6th), computed twice per metric: over the 10 G3 runs and over the 10 G5 A-runs; N0 passes for a
metric only if both are below its gate. Decision per metric: d(2) > margin FAIL; else N0 failed or
d(9) - d(2) > 2 x margin INCONCLUSIVE; else d(9) > margin FAIL; else PASS.
Verdict scenes: 12ms and 24ms (both required). 6ms is a verdict scene only if its own N0 passes for every
metric; otherwise it is shown for the record, no verdict.
Exit: 0 every metric of every verdict scene PASS; 1 any FAIL or INCONCLUSIVE in a verdict scene; 2 NO VERDICT
(a verdict scene missing or incomplete, bad layout or input); 7 simulated input (refused); 8 simulated with
--allow-simulated (rules computed, no verdict).
SPDX-License-Identifier: MIT
"""
import csv
import json
import math
import os
import sys

COSTS = {"6ms": 291, "12ms": 584, "24ms": 1169}
VERDICT_COSTS = ("12ms", "24ms")      # 6ms: a verdict scene only if its own N0 passes
N_PAIRS = 10
N_N0 = 10
FIXED = {"mode": "single", "gpu_list": "gpu0", "frames": 2000, "warmup": 60, "inflight": 2, "ramp_s": 1.5,
         "pacer": "off"}
MARGINS = {"median": 1.0, "p99": 3.0, "low1": 3.0}   # % worse for B: O1, O2, O3
N0_GATES = {"median": 1.0, "p99": 3.0, "low1": 3.0}  # % max-min spread of 10 runs
LAYER = "VK_LAYER_OPEN2GPU_afr"
METRICS = ("median", "p99", "low1")
SAME_IN_A_COST = ("commit", "afrtest_sha256", "layer_sha256")


class BadInput(Exception):
    pass


def load_json(p):
    try:
        with open(p, encoding="utf-8") as f:
            d = json.load(f)
    except (OSError, ValueError) as e:
        raise BadInput(f"{p}: unreadable ({type(e).__name__})") from None
    if not isinstance(d, dict):
        raise BadInput(f"{p}: not an object")
    return d


def simulated(run):
    """SIMULATED by the rehearsal's rule: a SIMULATED file in the run or its app folder, or 'simulated' in
    app/summary.json set to anything but absent/false/0/null/""/"false"/"no" (fail closed)."""
    for p in (os.path.join(run, "SIMULATED"), os.path.join(run, "app", "SIMULATED")):
        if os.path.lexists(p):
            return True
    try:
        v = load_json(os.path.join(run, "app", "summary.json")).get("simulated")
    except BadInput:
        return False
    return v not in (None, False, 0, "", "false", "no")


def counted_intervals(run):
    """Intervals (ms) between the present times of the counted frames (app/frames.csv's frames)."""
    fp, dp = os.path.join(run, "app", "frames.csv"), os.path.join(run, "app", "frames-detail.csv")
    try:
        with open(fp, newline="", encoding="utf-8") as f:
            counted = [int(r["frame"]) for r in csv.DictReader(f)]
        pres = {}
        with open(dp, newline="", encoding="utf-8") as f:
            for r in csv.DictReader(f):
                pres[int(r["frame"])] = int(r["present_ns"])
    except (OSError, KeyError, TypeError, ValueError, csv.Error) as e:
        raise BadInput(f"{run}: broken frame log ({type(e).__name__})") from None
    missing = [x for x in counted if x not in pres]
    if missing:
        raise BadInput(f"{run}: {len(missing)} counted frames have no row in frames-detail.csv")
    if counted != sorted(set(counted)):
        raise BadInput(f"{run}: frames.csv is not in frame order or repeats a frame")
    t = [pres[x] for x in counted]
    iv = [(b - a) / 1e6 for a, b in zip(t, t[1:])]
    if any(v <= 0 for v in iv):
        raise BadInput(f"{run}: present times do not increase")
    return len(counted), iv


def median(v):
    s = sorted(v)
    n = len(s)
    return s[n // 2] if n % 2 else (s[n // 2 - 1] + s[n // 2]) / 2


def p99(v):
    s = sorted(v)
    pos = 0.99 * (len(s) - 1)
    lo = math.floor(pos)
    hi = min(lo + 1, len(s) - 1)
    return s[lo] + (s[hi] - s[lo]) * (pos - lo)


def low1_ms(v):
    k = max(1, math.ceil(len(v) * 0.01))
    slow = sorted(v)[-k:]
    return sum(slow) / k


def metrics(iv):
    return {"median": median(iv), "p99": p99(iv), "low1": low1_ms(iv)}


def spread(vals):
    return 100.0 * (max(vals) - min(vals)) / median(vals)


def run_invalid(run, cost, arm):
    """Why a run cannot be used (decided before its metrics are read), or ''. arm: 'g3', 'a' or 'b'."""
    try:
        cfg = load_json(os.path.join(run, "app", "summary.json")).get("config") or {}
        meta = load_json(os.path.join(run, "run-meta.json"))
    except BadInput as e:
        return str(e)
    want = dict(FIXED, steps=COSTS[cost])
    for k, v in want.items():
        have = cfg.get(k)
        try:
            same = float(have) == float(v) if isinstance(v, (int, float)) else str(have) == str(v)
        except (TypeError, ValueError):
            same = False
        if not same:
            return f"config {k}={have} (the series fixes {v})"
    rc = meta.get("exit_code")
    if not isinstance(rc, int) or isinstance(rc, bool):
        return "exit code not recorded"
    if rc != 0:
        return f"exit code {rc}"
    if meta.get("kind") != "perf":
        return f"run kind {meta.get('kind')!r} (a timing run is 'perf')"
    if meta.get("desktop_shared") not in ("yes", "no"):
        return "desktop-shared tag not recorded"
    for k in SAME_IN_A_COST:
        if not isinstance(meta.get(k), str) or not meta.get(k):
            return f"run-meta {k} not recorded"
    try:
        with open(os.path.join(run, "guard.rc")) as f:
            g = int(f.read().split("=")[-1])
    except (OSError, ValueError):
        return "guard.rc missing or unreadable"
    if g not in (0, 2):
        return f"guard rc={g}"
    for mark in ("GPU1_IN_VM", "guard.invalid", "DISTURBED"):
        if os.path.lexists(os.path.join(run, mark)):
            return f"marked {mark}"
    for name in ("guard.vm_running", "guard.vm_running.post"):
        try:
            with open(os.path.join(run, name)) as f:
                vm = f.read().strip()
        except OSError:
            return f"{name} not recorded"
        if vm != "no":
            return f"a VM was running ({name} {vm!r}): timing runs need none"
    try:
        with open(os.path.join(run, "loader.log"), encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except OSError:
        return "loader.log missing (layer-loaded proof)"
    inserted = any("insert" in ln.lower() and LAYER in ln for ln in lines)
    named = any(LAYER in ln for ln in lines)
    if arm == "b" and not inserted:
        return f"layer-loaded proof: {LAYER} not inserted in arm B"
    if arm != "b" and named:
        return f"layer-loaded proof: {LAYER} named in an A-arm run's loader log"
    return ""


def decide(d, margin, n0_ok):
    s = sorted(d)
    lo, hi = s[1], s[N_PAIRS - 2]
    if lo > margin:
        return lo, hi, "FAIL (overhead shown)"
    if not n0_ok or hi - lo > 2 * margin:
        return lo, hi, "INCONCLUSIVE"
    if hi > margin:
        return lo, hi, "FAIL (not excluded)"
    return lo, hi, "PASS"


def fmt(x):
    return f"{x:.6f}"


def report_cost(series, cost, rows, lines):
    """Returns ('PASS' | 'NOT PASS' | 'NO VERDICT', every N0 passed)."""
    base = os.path.join(series, cost)
    problems = []
    g3dir, g5dir = os.path.join(base, "g3"), os.path.join(base, "g5")
    want3 = [f"r{i:02d}" for i in range(1, N_N0 + 1)]
    want5 = [f"r{i:02d}-{a}" for i in range(1, N_PAIRS + 1) for a in "ab"]
    for sub, want in (("g3", want3), ("g5", want5)):
        d = os.path.join(base, sub)
        for name in sorted(os.listdir(d)) if os.path.isdir(d) else []:
            if name not in want:
                problems.append(f"{sub}/{name}: not a run of this series")
    for name in sorted(os.listdir(base)):
        if name not in ("g3", "g5"):
            problems.append(f"{name}: not part of the series layout")
    metas = {}

    def use(sub, name, arm):
        run = os.path.join(base, sub, name)
        if not os.path.isdir(run):
            problems.append(f"{sub}/{name}: missing")
            return None
        why = run_invalid(run, cost, arm)
        if why:
            problems.append(f"{sub}/{name}: invalid ({why})")
            return None
        n, iv = counted_intervals(run)
        if n != FIXED["frames"]:
            problems.append(f"{sub}/{name}: invalid ({n} counted frames, the series fixes {FIXED['frames']})")
            return None
        metas[f"{sub}/{name}"] = load_json(os.path.join(run, "run-meta.json"))
        return metrics(iv)

    g3vals = {m: [] for m in METRICS}
    for name in want3:
        got = use("g3", name, "g3")
        if got:
            for m in METRICS:
                g3vals[m].append(got[m])
    avals = {m: [] for m in METRICS}
    pairs = {m: [] for m in METRICS}
    for i in range(1, N_PAIRS + 1):
        a, b = use("g5", f"r{i:02d}-a", "a"), use("g5", f"r{i:02d}-b", "b")
        if a and b:
            for m in METRICS:
                avals[m].append(a[m])
                pairs[m].append(100.0 * (b[m] - a[m]) / a[m])
    for k in SAME_IN_A_COST:
        seen = sorted({str(md.get(k)) for md in metas.values()})
        if len(seen) > 1:
            problems.append(f"runs differ in {k}: {', '.join(seen)} (one build for the whole series)")
    lines.append(f"## {cost} (steps {COSTS[cost]})")
    for p in problems:
        lines.append(f"- {p}")
    if problems or any(len(v) != N_N0 for v in g3vals.values()) or any(len(v) != N_PAIRS for v in pairs.values()):
        lines.append(f"{cost}: NO VERDICT - every planned run must be valid (no replacement runs)")
        return "NO VERDICT", False
    out, all_n0 = "PASS", True
    for m in METRICS:
        s3, sa = spread(g3vals[m]), spread(avals[m])
        n0_ok = s3 < N0_GATES[m] and sa < N0_GATES[m]
        all_n0 = all_n0 and n0_ok
        lo, hi, verdict = decide(pairs[m], MARGINS[m], n0_ok)
        d = sorted(pairs[m])
        rows.append([cost, m, *map(fmt, d), fmt(lo), fmt(hi), fmt(s3), fmt(sa), "pass" if n0_ok else "fail",
                     fmt(MARGINS[m]), verdict])
        lines.append(f"{cost} {m}: [d(2), d(9)] = [{lo:+.3f}%, {hi:+.3f}%], margin +{MARGINS[m]:.1f}%, "
                     f"N0 spread G3 {s3:.3f}% / G5-A {sa:.3f}% ({'pass' if n0_ok else 'FAIL'} < {N0_GATES[m]:.1f}%): "
                     f"{verdict}")
        if verdict != "PASS":
            out = "NOT PASS"
    return out, all_n0


def main(argv):
    args = [a for a in argv if not a.startswith("--")]
    allow_sim = "--allow-simulated" in argv
    unknown = [a for a in argv if a.startswith("--") and a != "--allow-simulated"]
    if len(args) != 1 or unknown:
        print(__doc__)
        return 64
    series = args[0]
    if not os.path.isdir(series):
        print(f"Verdict: NO VERDICT (single GPU) - {series} is not a folder")
        return 2
    costs = sorted(c for c in os.listdir(series) if os.path.isdir(os.path.join(series, c)))
    stray = [c for c in costs if c not in COSTS]
    sim = []
    for dp, dn, fn in os.walk(series):
        if "SIMULATED" in fn or "summary.json" in fn and os.path.basename(dp) == "app" and simulated(os.path.dirname(dp)):
            sim.append(dp)
    if sim and not allow_sim:
        print(f"Verdict: REFUSED - simulated input ({len(sim)} folders); never a verdict")
        return 7
    rows, lines = [], []
    results, scenes, record = {}, [], []
    try:
        for c in [c for c in COSTS if c in costs]:
            results[c], n0_all = report_cost(series, c, rows, lines)
            if c in VERDICT_COSTS or (results[c] != "NO VERDICT" and n0_all):
                scenes.append(c)
            else:
                record.append(c)
    except BadInput as e:
        print(f"Verdict: NO VERDICT (single GPU) - broken input: {e}")
        return 2
    with open(os.path.join(series, "numbers.tsv"), "w") as f:
        f.write("\t".join(["cost", "metric", *[f"d{i}" for i in range(1, N_PAIRS + 1)], "d2", "d9", "n0_spread_g3",
                           "n0_spread_g5a", "n0", "margin", "decision"]) + "\n")
        for r in rows:
            f.write("\t".join(r) + "\n")
    missing = [c for c in VERDICT_COSTS if c not in results]
    rec = f"; for the record, no verdict: {', '.join(f'{c} ({results[c]})' for c in record)}" if record else ""
    if stray:
        v, rc = f"NO VERDICT (single GPU) - not a pre-registered cost: {', '.join(stray)}", 2
    elif missing:
        v, rc = f"NO VERDICT (single GPU) - verdict scene missing: {', '.join(missing)}", 2
    elif any(results[c] == "NO VERDICT" for c in scenes):
        v, rc = "NO VERDICT (single GPU) - " + ", ".join(f"{c}: {results[c]}" for c in scenes) + rec, 2
    elif all(results[c] == "PASS" for c in scenes):
        v, rc = "PASS (single GPU, pass-through costs nothing within the margins) at " + ", ".join(scenes) + rec, 0
    else:
        v, rc = "NOT PASS (single GPU) - " + ", ".join(f"{c}: {results[c]}" for c in scenes) + rec, 1
    if sim:
        print(f"Verdict: SIMULATED (rules computed: {v}; NOT a verdict)")
        rc = 8
    else:
        print(f"Verdict: {v}")
    for ln in lines:
        print(ln)
    print(f"numbers: {os.path.join(series, 'numbers.tsv')}")
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
