#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Open2GPU: the single-GPU overhead report (correctness C0', noise gate N0 and O1-O3 of the single-GPU
runbook's pre-registered criteria, and the overall claim "AFR off costs nothing"). Exact order-statistic
interval, no random numbers: an independent re-implementation must give the same numbers (numbers.tsv).

usage: single_report.py SERIES [SERIES ...] [--allow-simulated]
Several SERIES (runbook v7 series rule, no series shopping): every series counts; a cost FAILs if any series
fails it, and PASSes only if no series fails or is inconclusive on it and at least one passes; an incomplete
series (NO VERDICT) neither helps nor hurts.
Layout (one folder per cost, each cost its own series; run_single_gpu.sh writes it):
  SERIES/<cost>/g3/rNN/            10 runs of the A-arm command (noise gate N0)
  SERIES/<cost>/g5/rNN-a/, rNN-b/  10 pairs in ABBA order, A = no layer, B = the layer loaded with AFR off
  SERIES/<cost>/c0/rNN-a/, rNN-b/  C0' pairs (--frames 300 --hash-every 1, RUN_KIND=correctness), NN = 01..
  cost: 6ms | 12ms | 24ms (steps 291 | 584 | 1169); NN = 01..10
Each run folder: app/frames.csv, app/frames-detail.csv, app/summary.json (afrtest), guard.pre.rc (must be 0),
guard.post.rc (0 or 2; both required), guard.rc (= post),
guard.vm_running (yes|no), loader.log (VK_LOADER_DEBUG=layer output), run-meta.json (exit_code, kind, commit,
afrtest_sha256, layer_sha256, desktop_shared, and from runbook v8: gpu1_present, gpu1_state, device_pci).
GPU1 tag (runbook v8 A2): gpu1_present/gpu1_state must be yes/idle-unpolled or no/vm-only-vfio in every run, and one
tag for the whole series (C0' and timing runs, every cost); missing, unknown or mixed = NO VERDICT. The claim
names the tag. Device pin (v8 A5): run-meta device_pci must be GPU0's address (O2G_GPU0_PCI, default 0000:01:00.0)
and equal app/summary.json gpus[0].pci; otherwise the run is invalid.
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
C0' (every cost, every pair in c0/; every run counts, no replacements): per pair, the hash column of
app/frames-detail.csv compared by frame number over the frames listed in each run's app/frames.csv. A pair
PASSes with equal counted-frame counts, at least 200 common frames, a hash for every common frame in both runs
and zero differences; any difference, a missing hash or fewer than 200 common frames is a FAIL. A missing or
invalid C0' run (or no c0/ for a cost) is NO VERDICT. C0' = FAIL if any pair fails, else NO VERDICT if anything
is missing, else PASS.
Overall claim (first line): FAIL if C0' or any metric of a verdict scene FAILs; PASS if C0' and every metric of
every verdict scene PASS; otherwise INCONCLUSIVE (exit 2 when something was missing or invalid).
INVALID-noise (PREREG-SINGLE amendment v9, the rule of PREREG-1 amendment 3; every kind of run): a run folder
holding the guard's guard.noise (any file or link of that name, empty or not: NVIDIA display-engine flip-timeout
lines in the run's kernel log; not a GPU fault, the guard's rc is unchanged and the runner goes on) is invalid,
checked right after the guard exit codes: no replacement, so a stage short of its 10 valid runs or pairs gives
that cost no verdict (the claim: INCONCLUSIVE, no verdict). Every run of a series is read, so every noise run
is counted: the line "Runs excluded as NVIDIA flip-timeout noise (guard.noise, amendment v9): N (labels)" is
always printed (also with N = 0) and the claim line ends with "INVALID-noise runs: N".
Exit: 0 PASS; 1 FAIL or INCONCLUSIVE; 2 no verdict (something missing or invalid, bad layout or input, none
FAIL); 7 simulated input (refused); 8 simulated with --allow-simulated (rules computed, no verdict).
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
         "pacer": "off", "hash_every": 0}   # timing runs never hash (C0_FIXED: 1)
MARGINS = {"median": 1.0, "p99": 3.0, "low1": 3.0}   # % worse for B: O1, O2, O3
N0_GATES = {"median": 1.0, "p99": 3.0, "low1": 3.0}  # % max-min spread of 10 runs
LAYER = "VK_LAYER_OPEN2GPU_afr"
METRICS = ("median", "p99", "low1")
SAME_IN_A_COST = ("commit", "afrtest_sha256", "layer_sha256")
C0_FIXED = dict(FIXED, frames=300, hash_every=1)
C0_MIN_COMMON = 200
GPU1_TAGS = {("yes", "idle-unpolled"), ("no", "vm-only-vfio")}   # runbook v8 A2: (gpu1_present, gpu1_state)
GPU0_PCI = os.environ.get("O2G_GPU0_PCI") or "0000:01:00.0"   # runbook v8 A5


NOISE_REASON = "INVALID-noise: NVIDIA flip-timeout lines in the kernel log (guard.noise)"
NOISE_LINE = "Runs excluded as NVIDIA flip-timeout noise (guard.noise, amendment v9)"


def noise_runs(series):
    """Labels (<cost>/<stage>/<run>) of the run folders of a series (SERIES/<cost>/<stage>/<run>/) holding the
    guard's guard.noise; every run of a series is read (no replacements), so every one is counted."""
    got = []
    for cost in sorted(os.listdir(series)) if os.path.isdir(series) else ():
        for stage in ("g3", "g5", "c0"):
            d = os.path.join(series, cost, stage)
            if os.path.isdir(d):
                got += [f"{cost}/{stage}/{r}" for r in sorted(os.listdir(d)) if os.path.lexists(os.path.join(d, r, "guard.noise"))]
    return got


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
                if int(r["frame"]) in pres:
                    raise BadInput(f"{run}: frame {r['frame']} appears twice in frames-detail.csv")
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


def run_invalid(run, cost, arm, kind="perf"):
    """Why a run cannot be used (decided before its metrics are read), or ''. arm: 'g3', 'a' or 'b'.
    kind 'correctness' (C0'): the C0' command, and a VM may run (the runbook allows it); every other rule holds."""
    try:
        summ = load_json(os.path.join(run, "app", "summary.json"))
        cfg = summ.get("config") or {}
        meta = load_json(os.path.join(run, "run-meta.json"))
    except BadInput as e:
        return str(e)
    want = dict(C0_FIXED if kind == "correctness" else FIXED, steps=COSTS[cost])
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
    for name, d in (("app/summary.json", load_json(os.path.join(run, "app", "summary.json"))),
                    ("bench/summary.json", load_json(os.path.join(run, "bench", "summary.json"))
                     if os.path.lexists(os.path.join(run, "bench", "summary.json")) else {})):
        brc = (d.get("run") or {}).get("exit_code") if isinstance(d.get("run"), dict) else None
        if brc is not None and (not isinstance(brc, int) or isinstance(brc, bool) or brc != 0):
            return f"exit code {brc} in {name}"   # every recorded exit code must be 0, not only run-meta's
    for mark in ("timeout", "STOP"):
        if os.path.lexists(os.path.join(run, mark)):
            return f"the runner stopped it ({mark} file)"
    if meta.get("timeout") not in (False, None):
        return f"the runner stopped it (run-meta timeout {meta.get('timeout')!r})"
    w = meta.get("watch_rc")
    if not isinstance(w, int) or isinstance(w, bool) or w != 0:
        return f"guard watch rc {w!r} (0 needed)"
    for name in ("guard.txt", "guard.pre.txt", "guard.post.txt", "guard.watch.txt"):
        try:
            with open(os.path.join(run, name), errors="replace") as f:
                bad = [ln.strip() for ln in f if ln.lstrip().startswith("INVALID")]
        except OSError:
            continue
        if bad:
            return f"{name}: {bad[0][:120]}"
    if meta.get("kind") != kind:
        return f"run kind {meta.get('kind')!r} (this stage needs {kind!r})"
    if meta.get("desktop_shared") not in ("yes", "no"):
        return "desktop-shared tag not recorded"
    tag = (meta.get("gpu1_present"), meta.get("gpu1_state"))
    if tag[0] is None or tag[1] is None:
        return "GPU1 tag not recorded (run-meta gpu1_present, gpu1_state)"
    if tag not in GPU1_TAGS:
        return f"GPU1 tag unknown: gpu1_present={tag[0]!r}, gpu1_state={tag[1]!r}"
    dev = meta.get("device_pci")
    if not isinstance(dev, str) or not dev:
        return "device_pci not recorded"
    if dev != GPU0_PCI:
        return f"device {dev} is not GPU0 ({GPU0_PCI})"
    gl = summ.get("gpus")
    sp = gl[0].get("pci") if isinstance(gl, list) and gl and isinstance(gl[0], dict) else None
    if sp != dev:
        return f"app/summary.json gpus[0].pci {sp!r} is not run-meta's device_pci {dev}"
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
    for name, ok in (("guard.pre.rc", (0,)), ("guard.post.rc", (0, 2))):
        try:
            with open(os.path.join(run, name)) as f:
                gv = int(f.read().split("=")[-1])
        except (OSError, ValueError):
            return f"{name} missing or unreadable"
        if gv not in ok:
            return f"{name} rc={gv}"
    if os.path.lexists(os.path.join(run, "guard.noise")):   # amendment v9 (= PREREG-1 amendment 3), every kind of run
        return NOISE_REASON
    for mark in ("GPU1_IN_VM", "guard.invalid", "DISTURBED"):
        if os.path.lexists(os.path.join(run, mark)) and (kind == "perf" or mark != "GPU1_IN_VM"):
            return f"marked {mark}"
    for name in ("guard.vm_running", "guard.vm_running.post") if kind == "perf" else ():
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


def counted_hashes(run):
    """{frame: hash} for the counted frames (app/frames.csv); a frame without a hash, or with an all-zero one
    (a read-back that read nothing, which would look identical in both arms), maps to ''."""
    fp, dp = os.path.join(run, "app", "frames.csv"), os.path.join(run, "app", "frames-detail.csv")
    try:
        with open(fp, newline="", encoding="utf-8") as f:
            counted = [int(r["frame"]) for r in csv.DictReader(f)]
        hashes = {}
        with open(dp, newline="", encoding="utf-8") as f:
            for r in csv.DictReader(f):
                if int(r["frame"]) in hashes:
                    raise BadInput(f"{run}: frame {r['frame']} appears twice in frames-detail.csv")
                h = (r["hash"] or "").strip()
                hashes[int(r["frame"])] = "" if set(h) <= {"0"} else h   # all zeros = nothing was read back
    except (OSError, KeyError, TypeError, ValueError, AttributeError, csv.Error) as e:
        raise BadInput(f"{run}: broken frame log ({type(e).__name__})") from None
    if counted != sorted(set(counted)):
        raise BadInput(f"{run}: frames.csv is not in frame order or repeats a frame")
    return {x: hashes.get(x, "") for x in counted}


def c0_pair(a, b):
    """(PASS|FAIL, why) for one C0' pair of valid runs."""
    ha, hb = counted_hashes(a), counted_hashes(b)
    common = sorted(set(ha) & set(hb))
    if len(ha) != len(hb):
        return "FAIL", f"counted frames differ ({len(ha)} A, {len(hb)} B)"
    if len(common) < C0_MIN_COMMON:
        return "FAIL", f"{len(common)} common frames (at least {C0_MIN_COMMON})"
    nohash = [x for x in common if not ha[x] or not hb[x]]
    if nohash:
        return "FAIL", f"{len(nohash)} common frames without a hash (first: frame {nohash[0]})"
    diff = [x for x in common if ha[x] != hb[x]]
    if diff:
        return "FAIL", f"{len(diff)} of {len(common)} common frames hash differently (first: frame {diff[0]})"
    return "PASS", f"{len(common)} common frames, 0 differ"


def report_c0(series, cost, lines):
    """C0' for one cost: 'PASS' | 'FAIL' | 'NO VERDICT'."""
    base = os.path.join(series, cost, "c0")
    lines.append(f"## {cost} C0' (steps {COSTS[cost]})")
    if not os.path.isdir(base):
        lines.append(f"- c0/: missing (C0' runs for every cost)")
        lines.append(f"{cost} C0': NO VERDICT")
        return "NO VERDICT"
    names = sorted(os.listdir(base))
    nums = sorted({n[:3] for n in names if len(n) == 5 and n[0] == "r" and n[1:3].isdigit() and n[3:] in ("-a", "-b")})
    problems = [f"c0/{n}: not a C0' run name (rNN-a|b)" for n in names if n[:3] not in nums or n[3:] not in ("-a", "-b")]
    want = [f"r{i:02d}" for i in range(1, len(nums) + 1)]
    if nums != want:
        problems.append(f"c0 pairs {', '.join(nums) or 'none'}: they must be r01.. with no gap")
    results, metas = [], {}
    for n in nums:
        ok = True
        for arm in "ab":
            run = os.path.join(base, f"{n}-{arm}")
            if not os.path.isdir(run):
                problems.append(f"c0/{n}-{arm}: missing")
                ok = False
                continue
            why = run_invalid(run, cost, arm, "correctness")
            if why:
                problems.append(f"c0/{n}-{arm}: invalid ({why})")
                ok = False
            else:
                metas[n + arm] = load_json(os.path.join(run, "run-meta.json"))
        if ok:
            res, why = c0_pair(os.path.join(base, f"{n}-a"), os.path.join(base, f"{n}-b"))
            results.append(res)
            lines.append(f"{cost} C0' {n}: {res} ({why})")
    for k in SAME_IN_A_COST:
        seen = sorted({str(md.get(k)) for md in metas.values()})
        if len(seen) > 1:
            problems.append(f"C0' runs differ in {k}: {', '.join(seen)} (one build)")
    timed = {}
    for sub in ("g3", "g5"):   # C0' must speak for the binary that was timed at this cost
        d = os.path.join(series, cost, sub)
        for name in sorted(os.listdir(d)) if os.path.isdir(d) else []:
            try:
                timed[f"{sub}/{name}"] = load_json(os.path.join(d, name, "run-meta.json"))
            except BadInput:
                pass
    if metas and timed:
        for k in SAME_IN_A_COST:
            a = {str(md.get(k)) for md in metas.values()}
            b = {str(md.get(k)) for md in timed.values()}
            if a != b and len(a) == 1:
                problems.append(f"C0' runs and the timing runs differ in {k}: {', '.join(sorted(a | b))} (one build)")
    for p in problems:
        lines.append(f"- {p}")
    out = "FAIL" if "FAIL" in results else "NO VERDICT" if problems or not results else "PASS"
    lines.append(f"{cost} C0': {out}")
    return out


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
    """Timing (G3/G5) of one cost: ('PASS' | 'FAIL' | 'INCONCLUSIVE' | 'NO VERDICT', every N0 passed)."""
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
        if name not in ("g3", "g5", "c0"):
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
    order = [f"g5/r{i:02d}-{a}" for i in range(1, N_PAIRS + 1) for a in ("ab" if i % 2 else "ba")]
    if all(o in metas for o in order):   # ABBA: the runs started in this order (run-meta t_start)
        ts = [metas[o].get("t_start") for o in order]
        if any(not isinstance(t, (int, float)) or isinstance(t, bool) for t in ts):
            problems.append("G5 order cannot be checked: run-meta t_start missing")
        elif any(b <= a for a, b in zip(ts, ts[1:])):
            got = [o for _, o in sorted(zip(ts, order))]
            problems.append("G5 runs not in the ABBA order (run-meta t_start): " + " ".join(x[3:] for x in got))
    lines.append(f"## {cost} (steps {COSTS[cost]})")
    for p in problems:
        lines.append(f"- {p}")
    if problems or any(len(v) != N_N0 for v in g3vals.values()) or any(len(v) != N_PAIRS for v in pairs.values()):
        lines.append(f"{cost}: NO VERDICT - every planned run must be valid (no replacement runs)")
        return "NO VERDICT", False
    found, all_n0 = set(), True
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
        found.add(verdict.split()[0])
    out = "FAIL" if "FAIL" in found else "INCONCLUSIVE" if "INCONCLUSIVE" in found else "PASS"
    lines.append(f"{cost}: {out}")
    return out, all_n0


def judge_series(series):
    """One series folder: {'c0': {cost: status}, 'results': {cost: status}, 'scene': {cost: True if a verdict
    scene}, 'stray': [...], 'lines': [...]}; writes SERIES/numbers.tsv. Raises BadInput on a broken input."""
    costs = sorted(c for c in os.listdir(series) if os.path.isdir(os.path.join(series, c)))
    rows, lines = [], []
    results, scene, c0 = {}, {}, {}
    for c in COSTS:
        c0[c] = report_c0(series, c, lines)
    tags = set()
    for c in costs:   # every run of the series, C0' and timing, every cost: one GPU1 tag (runbook v8 A2)
        for sub in sorted(os.listdir(os.path.join(series, c))) if c in COSTS else []:
            d = os.path.join(series, c, sub)
            for name in sorted(os.listdir(d)) if os.path.isdir(d) else []:
                try:
                    md = load_json(os.path.join(d, name, "run-meta.json"))
                except BadInput:
                    continue   # that run is invalid on its own
                tags.add((str(md.get("gpu1_present")), str(md.get("gpu1_state"))))
    for c in [c for c in COSTS if c in costs]:
        if c not in VERDICT_COSTS and not any(os.path.isdir(os.path.join(series, c, s)) for s in ("g3", "g5")):
            continue   # a cost with C0' runs only: no timing scene
        results[c], n0_all = report_cost(series, c, rows, lines)
        scene[c] = c in VERDICT_COSTS or (results[c] != "NO VERDICT" and n0_all)
    with open(os.path.join(series, "numbers.tsv"), "w") as f:
        f.write("\t".join(["cost", "metric", *[f"d{i}" for i in range(1, N_PAIRS + 1)], "d2", "d9", "n0_spread_g3",
                           "n0_spread_g5a", "n0", "margin", "decision"]) + "\n")
        for r in rows:
            f.write("\t".join(r) + "\n")
    if len(tags) > 1:
        lines.append("- runs differ in the GPU1 tag: " + ", ".join("/".join(t) for t in sorted(tags))
                     + " (one tag per series, runbook v8 A2): NO VERDICT for the series")
        c0 = {c: "NO VERDICT" for c in c0}
        results = {c: "NO VERDICT" for c in results}
    return {"c0": c0, "results": results, "scene": scene, "lines": lines,
            "stray": [c for c in costs if c not in COSTS],
            "tag": "/".join(next(iter(tags))) if len(tags) == 1 else "mixed" if tags else "none recorded"}


def combine(states):
    """Series rule (runbook v7): every series counts. Per cost: FAIL if any series FAILs it; else INCONCLUSIVE if
    any series is INCONCLUSIVE; else PASS if a series PASSes it; else NO VERDICT (an incomplete series neither
    helps nor hurts). 6 ms is a verdict scene only if it is one in every series that judged it."""
    def worst(vals):
        for v in ("FAIL", "INCONCLUSIVE", "PASS"):
            if v in vals:
                return v
        return "NO VERDICT"
    c0 = {c: worst([st["c0"][c] for st in states]) for c in COSTS}
    results, scenes, record = {}, [], []
    for c in COSTS:
        judged = [st for st in states if c in st["results"]]
        if not judged:
            continue
        results[c] = worst([st["results"][c] for st in judged])
        decided = [st for st in judged if st["results"][c] != "NO VERDICT"]
        if c in VERDICT_COSTS or (decided and all(st["scene"][c] for st in decided)):
            scenes.append(c)
        else:
            record.append(c)
    return c0, results, scenes, record


def main(argv):
    args = [a for a in argv if not a.startswith("--")]
    allow_sim = "--allow-simulated" in argv
    unknown = [a for a in argv if a.startswith("--") and a != "--allow-simulated"]
    if not args or unknown:
        print(__doc__)
        return 64
    for series in args:
        if not os.path.isdir(series):
            print(f"Verdict: NO VERDICT (single GPU) - {series} is not a folder")
            return 2
    sim = []
    for series in args:
        for dp, dn, fn in os.walk(series):
            if "SIMULATED" in fn or "summary.json" in fn and os.path.basename(dp) == "app" and simulated(os.path.dirname(dp)):
                sim.append(dp)
    if sim and not allow_sim:
        print(f"Verdict: REFUSED - simulated input ({len(sim)} folders); never a verdict")
        return 7
    states = []
    try:
        for series in args:
            states.append(judge_series(series))
    except BadInput as e:
        print(f"Verdict: NO VERDICT (single GPU) - broken input: {e}")
        return 2
    c0, results, scenes, record = combine(states)
    stray = sorted({x for st in states for x in st["stray"]})
    missing = [c for c in VERDICT_COSTS if c not in results]
    c0_all = "FAIL" if "FAIL" in c0.values() else "PASS" if all(v == "PASS" for v in c0.values()) else "NO VERDICT"
    parts = [f"C0' {c0_all}"] + [f"{c}: {results[c]}" for c in scenes] + [f"{c}: verdict scene missing" for c in missing]
    rec = f"; for the record, no verdict: {', '.join(f'{c} ({results[c]})' for c in record)}" if record else ""
    every = [c0_all] + [results[c] for c in scenes]
    many = f"; {len(args)} series, every one counts" if len(args) > 1 else ""
    if len(args) == 1:
        cond = f"; GPU1 present/state: {states[0]['tag']}, device {GPU0_PCI}"
    else:
        cond = ("; GPU1 present/state per series: " + ", ".join(f"{os.path.basename(os.path.normpath(a))} {st['tag']}"
                                                              for a, st in zip(args, states)) + f", device {GPU0_PCI}")
    noisy = [(os.path.basename(os.path.normpath(a)) + ":" if len(args) > 1 else "") + x for a in args for x in noise_runs(a)]
    what = ("(single GPU, AFR off costs nothing within the margins) - " + ", ".join(parts) + rec + many + cond
            + f"; INVALID-noise runs: {len(noisy)}")
    if stray:
        v, rc = f"NO VERDICT (single GPU) - not a pre-registered cost: {', '.join(stray)}", 2
    elif "FAIL" in every:
        v, rc = "FAIL " + what, 1
    elif not missing and all(x == "PASS" for x in every):
        v, rc = "PASS " + what, 0
    elif missing or "NO VERDICT" in every:
        v, rc = "INCONCLUSIVE, no verdict " + what, 2
    else:
        v, rc = "INCONCLUSIVE " + what, 1
    if sim:
        print(f"Verdict: SIMULATED (rules computed: {v}; NOT a verdict)")
        rc = 8
    else:
        print(f"Verdict: {v}")
    print(f"{NOISE_LINE}: {len(noisy)}" + (f" ({', '.join(noisy)})" if noisy else ""))
    for series, st in zip(args, states):
        if len(args) > 1:
            print(f"# series {series}")
        for ln in st["lines"]:
            print(ln)
        print(f"numbers: {os.path.join(series, 'numbers.tsv')}")
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
