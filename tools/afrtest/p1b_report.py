#!/usr/bin/env python3
"""Open2GPU P1b report helper (standard library only).

  p1b_report.py split   OUTDIR   auto vs fixed splits + burn windows (run_p1b_split.sh)
  p1b_report.py lowcost OUTDIR   where time goes per frame at low cost (run_p1b_lowcost.sh)
  p1b_report.py latency OUTDIR   submit -> shown latency table (run_p1b_latency.sh)
  p1b_report.py repeat  OUTDIR   mean and spread over repeats (run_p1b_repeat.sh)
  p1b_report.py pacer   OUTDIR   tick vs ema, pass/fail (run_pacer_compare.sh; exit 0/1/2)
  p1b_report.py accept  OUTDIR   snapped auto split vs 2:3, pass/fail (run_p1b_snap_accept.sh; exit 0/1/2)
  p1b_report.py claim-pacer OUTDIR  pre-registered claims tick vs ema (docs/acceptance-criteria.md;
                                 run_pacer_compare.sh output; exit 0 complete, 2 incomplete)
  p1b_report.py claim-split OUTDIR  pre-registered claims 2:3 vs 1:1 (run_split_claim.sh output; same exits)
  p1b_report.py --verdict OUTDIR    the one PREREG-1 verdict for a claim series folder (either kind, found
                                 from the folder); fails closed: exit 0 every claim supported at every cost,
                                 1 complete but a claim not supported, 2 missing / invalid / unknown runs
                                 or not exactly one series kind (no verdict)

Reads the bench runner folders (<label>/summary.json, <label>/app/...).
Simulated runs (o2g_simrun, docs/rehearsal.md) are refused: exit 7, no numbers. With
--allow-simulated (any position) the rules and claims are computed and printed, but no verdict
is given: exit 8, never 0.
SPDX-License-Identifier: MIT
"""
import csv
import glob
import json
import math
import os
import re
import statistics
import sys
from statistics import StatisticsError


class BadInput(Exception):
    """A run file that is missing, not JSON / CSV, or of the wrong shape."""


_reading = ["-"]  # the file read last, named when the input turns out broken


def load(path):
    _reading[0] = path
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            data = json.load(f)
    except ValueError as e:
        raise BadInput(f"{path}: not valid JSON ({e})") from None
    if not isinstance(data, dict):
        raise BadInput(f"{path}: not a summary object")
    return data


def detail(run):
    p = os.path.join(run, "app", "frames-detail.csv")
    if not os.path.exists(p):
        p = os.path.join(run, "frames-detail.csv")
    _reading[0] = p
    try:
        with open(p, newline="", encoding="utf-8", errors="replace") as f:
            rd = csv.DictReader(f)
            if not {"frame", "present_ns", "gpu"} <= set(rd.fieldnames or []):
                raise BadInput(f"{p}: not a frame log (needs frame, present_ns, gpu)")
            return list(rd)
    except csv.Error as e:
        raise BadInput(f"{p}: not a readable CSV ({e})") from None


def pct(v, p):
    if not v:
        return float("nan")
    s = sorted(v)
    k = (len(s) - 1) * p / 100.0
    lo, hi = math.floor(k), math.ceil(k)
    return s[lo] + (s[hi] - s[lo]) * (k - lo)


def interval_stats(present_ns):
    iv = [(b - a) / 1e6 for a, b in zip(present_ns, present_ns[1:])]
    if len(iv) < 3:
        return None
    s = sorted(iv)
    k = max(1, math.ceil(len(s) * 0.01))
    mean = sum(iv) / len(iv)
    med = pct(iv, 50)
    sd = math.sqrt(sum((x - mean) ** 2 for x in iv) / len(iv))
    return {
        "fps": 1000.0 / mean,
        "low1": 1000.0 / (sum(s[-k:]) / k),
        "cv": sd / mean,
        "runts": sum(1 for x in iv if x < 0.5 * med),
        "p99": pct(iv, 99),
        "n": len(iv),
    }


def runs_in(outdir):
    return sorted(d for d in glob.glob(os.path.join(outdir, "*")) if os.path.exists(os.path.join(d, "summary.json")))


def label(run):
    return os.path.basename(run.rstrip("/"))


def gpu_field(s, i, key):
    g = s.get("gpus", {})
    if isinstance(g, dict):
        return g.get(str(i), {}).get(key)
    return None


def fmt(x, nd=1):
    return "-" if x is None or (isinstance(x, float) and math.isnan(x)) else f"{x:.{nd}f}"


def burn_windows(run, outdir):
    """Windows of a burn run: [(name, seconds, interval stats, GPU0 shares, GPU0 costs ms)], None if no burner output."""
    burner = os.path.join(outdir, label(run) + "-burner", "frames.csv")  # written by afrtest directly
    try:
        with open(burner, newline="", encoding="utf-8", errors="replace") as f:
            bt = [int(r["present_ns"]) for r in csv.DictReader(f)]
        b0, b1 = bt[0], bt[-1]
    except OSError:
        return None
    except (IndexError, KeyError, TypeError, ValueError, csv.Error) as e:
        raise BadInput(f"{burner}: broken burner frame log ({type(e).__name__})") from None
    d = detail(run)
    warm = int(load(os.path.join(run, "app", "summary.json"))["config"].get("warmup", 30))
    d = [r for r in d if int(r["frame"]) >= warm]
    t0 = int(d[0]["present_ns"])
    t1 = int(d[-1]["present_ns"])
    windows = [("before", t0 + 1_000_000_000, b0), ("burn first 1 s", b0, b0 + 1_000_000_000),
               ("burn rest", b0 + 1_000_000_000, b1), ("after first 1 s", b1, b1 + 1_000_000_000),
               ("after rest", b1 + 1_000_000_000, t1)]
    out = []
    for name, a, b in windows:
        w = [r for r in d if a <= int(r["present_ns"]) < b]
        st = interval_stats([int(r["present_ns"]) for r in w])
        if not st:
            continue
        sh = [float(r["share0"]) for r in w]
        c0 = [int(r["cost_ns"]) / 1e6 for r in w if r["gpu"] == "0" and int(r["cost_ns"]) > 0]
        out.append((name, (b - a) / 1e9, st, sh, c0))
    return out


def pacers_line(outdir):
    """Which pacer the runs under outdir used (afrtest's config.pacer), e.g. 'tick x 18'."""
    seen = {}
    for sj in glob.glob(os.path.join(outdir, "**", "app", "summary.json"), recursive=True):
        try:
            cfg = load(sj).get("config", {})
            name = str(cfg.get("pacer", "?"))
            if name == "tick" and cfg.get("tick_hz") not in (None, "null"):
                name += f" ({float(cfg['tick_hz']):.0f} Hz)"
        except (OSError, ValueError, TypeError, AttributeError, OverflowError, BadInput):
            name = "unreadable summary"
        seen[name] = seen.get(name, 0) + 1
    return "Pacer: " + (", ".join(f"{k} x {v}" for k, v in sorted(seen.items())) or "unknown (no run summaries)")


# ----------------------------------------------------------------- split
def report_split(outdir):
    rows = []
    for run in runs_in(outdir):
        lb = label(run)
        if lb.startswith("burn-") or lb.endswith("-burner"):
            continue
        s = load(os.path.join(run, "summary.json"))
        app = load(os.path.join(run, "app", "summary.json"))
        rows.append((lb, s, app))
    print("## Auto vs fixed splits")
    print("| run | avg fps | 1% low | interval_cv | runts | GPU0 idle load % (before) | GPU0 / GPU1 util % | final share GPU0 | cost/frame GPU0 / GPU1 ms |")
    print("|---|---|---|---|---|---|---|---|---|")
    for lb, s, app in rows:
        share = app.get("split_final", "")
        print(f"| {lb} | {fmt(s['avg_fps'])} | {fmt(s['fps_1pct_low'])} | {fmt(s['interval_cv'], 3)} | {s['runts']} | "
              f"{fmt(gpu_field(s, 0, 'idle_util_avg'), 0)} | {fmt(gpu_field(s, 0, 'util_avg'), 0)} / {fmt(gpu_field(s, 1, 'util_avg'), 0)} | "
              f"{share.split(':')[0] if share else '-'} | {fmt(app.get('cost_ms_gpu0'), 2)} / {fmt(app.get('cost_ms_gpu1'), 2)} |")

    burns = [r for r in runs_in(outdir) if label(r).startswith("burn-") and not label(r).endswith("-burner")]
    if not burns:
        return
    print("\n## Load change on GPU0 (burn: 6 ms frames at 60 fps on GPU0 only)")
    print("| run | window | s | fps | 1% low | interval_cv | runts | share GPU0 (mean / end) | GPU0 cost ms (median) |")
    print("|---|---|---|---|---|---|---|---|---|")
    for run in burns:
        lb = label(run)
        ws = burn_windows(run, outdir)
        if ws is None:
            print(f"| {lb} | burner output missing | | | | | | | |")
            continue
        for name, secs, st, sh, c0 in ws:
            print(f"| {lb} | {name} | {secs:.1f} | {fmt(st['fps'])} | {fmt(st['low1'])} | {fmt(st['cv'], 3)} | "
                  f"{st['runts']} | {sum(sh) / len(sh):.3f} / {sh[-1]:.3f} | {fmt(pct(c0, 50), 2)} |")


# --------------------------------------------------------------- lowcost
def report_lowcost(outdir):
    print("## Per-frame time budget (all ms; p50 / p99 unless noted)")
    print("| run | avg fps | 1% low | cv | runts | render GPU0 / GPU1 | cost GPU0 / GPU1 | wait render | wait copy | copy (render end -> ready) p50/p95 | sleep late p50/p99 | hold p50 |")
    print("|---|---|---|---|---|---|---|---|---|---|---|---|")
    for run in runs_in(outdir):
        s = load(os.path.join(run, "summary.json"))
        a = load(os.path.join(run, "app", "summary.json"))
        g = a.get("gpus", [])
        rm = " / ".join(fmt(x.get("render_ms_median"), 2) for x in g)
        print(f"| {label(run)} | {fmt(s['avg_fps'])} | {fmt(s['fps_1pct_low'])} | {fmt(s['interval_cv'], 3)} | {s['runts']} | {rm} | "
              f"{fmt(a.get('cost_ms_gpu0'), 2)} / {fmt(a.get('cost_ms_gpu1'), 2)} | {fmt(a.get('wait_render_ms_p50'), 2)} / {fmt(a.get('wait_render_ms_p99'), 2)} | "
              f"{fmt(a.get('wait_copy_ms_p50'), 2)} / {fmt(a.get('wait_copy_ms_p99'), 2)} | {fmt(a.get('copy_ms_p50'), 2)} / {fmt(a.get('copy_ms_p95'), 2)} | "
              f"{fmt(a.get('sleep_late_ms_p50'), 3)} / {fmt(a.get('sleep_late_ms_p99'), 3)} | {fmt(a.get('hold_ms_p50'), 2)} |")
    print("\n## Slowest 1% of intervals: what the late frame was waiting for")
    print("| run | slow intervals | from GPU1 frames % | late frame: wait render ms | wait copy ms | GPU0 cost ms | interval ms (median of slow) |")
    print("|---|---|---|---|---|---|---|")
    for run in runs_in(outdir):
        d = detail(run)
        warm = int(load(os.path.join(run, "app", "summary.json"))["config"].get("warmup", 30))
        d = [r for r in d if int(r["frame"]) >= warm]
        iv = [(int(b["present_ns"]) - int(a["present_ns"])) / 1e6 for a, b in zip(d, d[1:])]
        if len(iv) < 100:
            continue
        cut = pct(iv, 99)
        slow = [i for i, x in enumerate(iv) if x >= cut]
        late = [d[i + 1] for i in slow]
        g1 = sum(1 for r in late if r["gpu"] != str(d[0]["gpu"]) and r["gpu"] == "1")
        c0 = [int(r["cost_ns"]) / 1e6 for r in d if r["gpu"] == "0"]
        print(f"| {label(run)} | {len(slow)} | {100.0 * g1 / len(late):.0f} | "
              f"{fmt(statistics.median(int(r['wait_render_ns']) / 1e6 for r in late), 2)} | "
              f"{fmt(statistics.median(int(r['wait_copy_ns']) / 1e6 for r in late), 2)} | "
              f"{fmt(pct(c0, 50), 2)} (p99 {fmt(pct(c0, 99), 2)}) | {fmt(statistics.median(iv[i] for i in slow), 2)} |")


# --------------------------------------------------------------- latency
def report_latency(outdir):
    print("| run | avg fps | 1% low | latency submit -> shown p50 / p95 / p99 ms | submit -> ready p50 | pacer hold p50 / p95 | frames of latency (p50 x fps) |")
    print("|---|---|---|---|---|---|---|")
    for run in runs_in(outdir):
        s = load(os.path.join(run, "summary.json"))
        a = load(os.path.join(run, "app", "summary.json"))
        print(f"| {label(run)} | {fmt(s['avg_fps'])} | {fmt(s['fps_1pct_low'])} | {fmt(a['latency_ms_p50'], 2)} / {fmt(a['latency_ms_p95'], 2)} / {fmt(a['latency_ms_p99'], 2)} | "
              f"{fmt(a['ready_latency_ms_p50'], 2)} | {fmt(a['hold_ms_p50'], 2)} / {fmt(a['hold_ms_p95'], 2)} | {a['latency_ms_p50'] * s['avg_fps'] / 1000:.1f} |")


# ---------------------------------------------------------------- repeat
def report_repeat(outdir):
    groups = {}
    for run in runs_in(outdir):
        m = re.match(r"(.+)-r(\d+)$", label(run))
        if not m:
            continue
        s = load(os.path.join(run, "summary.json"))
        groups.setdefault(m.group(1), []).append(s)

    def ms(vals, nd=1):
        if len(vals) < 2:
            return fmt(vals[0], nd) if vals else "-"
        return f"{statistics.mean(vals):.{nd}f} ± {statistics.stdev(vals):.{nd}f} ({min(vals):.{nd}f}-{max(vals):.{nd}f})"

    print("Values: mean ± sample stddev (min-max) over the repeats.")
    print("| config | n | avg fps | 1% low | interval_cv | runts (sum) | GPU0 idle load % before (per run) | GPU0 util % during |")
    print("|---|---|---|---|---|---|---|---|")
    order = sorted(groups, key=lambda k: (int(re.match(r"(\d+)", k).group(1)) if re.match(r"(\d+)", k) else 0, k))
    for k in order:
        g = groups[k]
        idle = [gpu_field(s, 0, "idle_util_avg") for s in g]
        util = [gpu_field(s, 0, "util_avg") for s in g]
        print(f"| {k} | {len(g)} | {ms([s['avg_fps'] for s in g])} | {ms([s['fps_1pct_low'] for s in g])} | "
              f"{ms([s['interval_cv'] for s in g], 3)} | {sum(s['runts'] for s in g)} | "
              f"{', '.join(fmt(x, 0) for x in idle)} | {ms([u for u in util if u is not None], 0)} |")
    # speedups from means
    print("\nSpeedup of AFR over one GPU (ratio of means; range = worst/best pairing of single runs):")
    for cost in sorted({k.split("-")[0] for k in groups}, key=lambda c: int(re.match(r"(\d+)", c).group(1))):
        for afr in sorted(k for k in groups if k.startswith(cost + "-afr")):
            for base in (cost + "-gpu1", cost + "-gpu0"):
                if base not in groups:
                    continue
                A = [s["avg_fps"] for s in groups[afr]]
                Bv = [s["avg_fps"] for s in groups[base]]
                print(f"- {afr} vs {base}: {statistics.mean(A) / statistics.mean(Bv):.2f}x "
                      f"({min(A) / max(Bv):.2f}-{max(A) / min(Bv):.2f}x)")


# ----------------------------------------------------------------- accept
def report_accept(outdir):
    """Acceptance of the snapped automatic split against fixed 2:3 (run_p1b_snap_accept.sh).

    Criteria (all must hold; values are means over the repeats):
      C1 no load, each cost: 1% low of auto >= 1% low of 2:3
      C2 GPU0 burn, window after its first second: 1% low of auto >= 1.10 x that of 2:3,
         and every auto run above the best 2:3 run ("clearly better"; earlier level 94 vs 76)
      C3 no load, each cost: avg fps of auto >= avg fps of 2:3
      C4 runts: 0 in every auto run (no-load and burn)
    Returns 0 = all pass, 1 = a criterion failed, 2 = runs missing."""
    def groups(sub):
        g = {}
        for run in runs_in(os.path.join(outdir, sub)):
            m = re.match(r"(.+)-r(\d+)$", label(run))
            if m and not label(run).endswith("-burner"):
                g.setdefault(m.group(1), []).append(run)
        return g

    rep, burn = groups("repeat"), groups("burn")
    results, missing = [], []
    mean = statistics.mean
    for cost in ("6ms", "12ms", "24ms"):
        a, f = rep.get(cost + "-afr-auto", []), rep.get(cost + "-afr-2-3", [])
        if len(a) < 3 or len(f) < 3:
            missing.append(f"{cost}: auto {len(a)} / 2:3 {len(f)} runs (need 3 each)")
            continue
        sa = [load(os.path.join(r, "summary.json")) for r in a]
        sf = [load(os.path.join(r, "summary.json")) for r in f]
        la, lf = [s["fps_1pct_low"] for s in sa], [s["fps_1pct_low"] for s in sf]
        fa, ff = [s["avg_fps"] for s in sa], [s["avg_fps"] for s in sf]
        results.append(("C1", f"{cost} 1% low", mean(la) >= mean(lf), f"auto {mean(la):.1f} (min {min(la):.1f}) vs 2:3 {mean(lf):.1f} (min {min(lf):.1f})"))
        results.append(("C3", f"{cost} avg fps", mean(fa) >= mean(ff), f"auto {mean(fa):.1f} vs 2:3 {mean(ff):.1f} ({100 * (mean(fa) / mean(ff) - 1):+.1f}%)"))
        ra = sum(s["runts"] for s in sa)
        results.append(("C4", f"{cost} runts", ra == 0, f"auto {ra} (2:3 {sum(s['runts'] for s in sf)})"))

    def burn_rest(runs):
        vals, runts = [], 0
        for r in runs:
            ws = burn_windows(r, os.path.join(outdir, "burn"))
            w = [x for x in (ws or []) if x[0] == "burn rest"]
            if not w:
                return None, None
            vals.append(w[0][2]["low1"])
            runts += load(os.path.join(r, "summary.json"))["runts"]
        return vals, runts
    a, f = burn.get("burn-12ms-afr-auto", []), burn.get("burn-12ms-afr-2-3", [])
    if len(a) < 3 or len(f) < 3:
        missing.append(f"burn: auto {len(a)} / 2:3 {len(f)} runs (need 3 each)")
    else:
        va, rua = burn_rest(a)
        vf, ruf = burn_rest(f)
        if va is None or vf is None:
            missing.append("burn: burner output missing")
        else:
            ok = mean(va) >= 1.10 * mean(vf) and min(va) > max(vf)
            results.append(("C2", "burn 1% low", ok, f"auto {mean(va):.1f} ({min(va):.1f}-{max(va):.1f}) vs 2:3 {mean(vf):.1f} ({min(vf):.1f}-{max(vf):.1f})"))
            results.append(("C4", "burn runts", rua == 0, f"auto {rua} (2:3 {ruf}, whole runs)"))

    print("## Snapped automatic split vs fixed 2:3: acceptance")
    print("| criterion | check | result | values (mean over 3 runs) |")
    print("|---|---|---|---|")
    for c, what, ok, vals in results:
        print(f"| {c} | {what} | {'PASS' if ok else 'FAIL'} | {vals} |")
    for m in missing:
        print(f"| - | missing | MISSING | {m} |")
    verdict = 2 if missing else (0 if all(ok for _, _, ok, _ in results) else 1)
    print("\nVerdict: " + {0: "PASS - all criteria hold",
                           1: "FAIL - keep fixed 2:3 as the default",
                           2: "INCOMPLETE - runs missing, no verdict"}[verdict])
    return verdict


# ----------------------------------------------------------------- pacer
REPEAT_N = ["3"]  # runs per arm in the numbers table (set while reading)


def report_pacer(outdir):
    """tick vs ema on two GPUs (run_pacer_compare.sh). Rules (GPU-PLAN.md):
      C0 check: AFR 2:3 tick hashes == GPU1-alone hashes for every common counted frame (>= 200)
      T1 tick on the grid: >= 99% of shown intervals within 0.5 ms of a whole number of ticks
      T2 tick never runts: no frame shown for less than one tick (interval < period - 0.5 ms) in
         any tick run (repeat and burn); the bench's runt count is printed for the record
      T3 tick caps at the tick rate: 6 ms runs, tick avg fps within 1.5% of the tick rate
      T4 tick keeps throughput below it: 12 and 24 ms runs, tick avg fps >= 97% of ema's
    Reported, no pass/fail: 1% low, interval cv, latency p50/p99 of tick vs ema, burn windows, and an
    advisory suggested tick rate per cost (text only; nothing reads or applies it).
    Returns 0 all pass, 1 a rule failed, 2 runs missing."""
    results, missing = [], []
    mean = statistics.mean

    def hashes(run):
        counted = set()
        p = os.path.join(run, "app", "frames.csv")
        if os.path.exists(p):
            with open(p) as f:
                counted = {int(r["frame"]) for r in csv.DictReader(f)}
        return {int(r["frame"]): r["hash"] for r in detail(run)
                if int(r["frame"]) in counted and r["hash"].strip("0")}

    chk = os.path.join(outdir, "check")
    a, b = os.path.join(chk, "check-gpu1"), os.path.join(chk, "check-afr-2-3-tick")
    if os.path.exists(os.path.join(a, "summary.json")) and os.path.exists(os.path.join(b, "summary.json")):
        ha, hb = hashes(a), hashes(b)
        common = sorted(set(ha) & set(hb))
        bad = [f for f in common if ha[f] != hb[f]]
        results.append(("C0", "AFR tick hashes = GPU1 alone", len(common) >= 200 and not bad,
                        f"{len(common)} common frames, {len(bad)} differ" + (f" (first {bad[0]})" if bad else "")))
    else:
        missing.append("check runs")

    groups = {}
    for run in runs_in(os.path.join(outdir, "repeat")):
        m = re.match(r"(\d+ms)-afr-2-3-(tick|ema)-r\d+$", label(run))
        if m:
            groups.setdefault((m.group(1), m.group(2)), []).append(run)
    burns = {p: os.path.join(outdir, "burn", f"burn-12ms-afr-2-3-{p}") for p in ("tick", "ema")}

    def tick_hz(run):  # the tick rate the run used: refresh / divisor
        cfg = load(os.path.join(run, "app", "summary.json")).get("config", {})
        div = cfg.get("tick_div")
        return float(cfg.get("tick_hz") or 0) / (float(div) if div not in (None, "null") else 1.0)

    tick_runs = [r for (c, p), rs in groups.items() if p == "tick" for r in rs]
    tick_runs += [r for p, r in burns.items() if p == "tick" and os.path.exists(os.path.join(r, "summary.json"))]
    if tick_runs:
        on, tot, runts, bench_runts = 0, 0, 0, 0
        late_runts, other_runts = 0, 0  # runts split by cause (report text only; T2 unchanged)
        for run in tick_runs:
            hz = tick_hz(run)
            if hz <= 0:
                continue
            per = 1000.0 / hz
            warm = int(load(os.path.join(run, "app", "summary.json"))["config"].get("warmup", 30))
            rows = [r for r in detail(run) if int(r["frame"]) >= warm]
            pres = [int(r["present_ns"]) for r in rows]
            for x, y in zip(pres, pres[1:]):
                iv = (y - x) / 1e6
                tot += 1
                on += abs(iv - round(iv / per) * per) <= 0.5
            bench_runts += load(os.path.join(run, "summary.json"))["runts"]
            # A tick runt: a frame shown for less than one tick (interval < period - 0.5 ms). The bench's
            # generic runt (< 0.5 x the median interval) is not used here: between refresh / 2 and the
            # refresh rate, tick shows frames for 1 or 2 ticks, and when 2 is the median every 1-tick
            # frame would count (found by the simulated rehearsal, docs/rehearsal.md).
            # A runt right after a frame whose present woke up late (sleep_late_ns > 1 ms) comes
            # from the CPU side (the thread was not running at its show time), not from the pacer.
            ivs = [(y - x) / 1e6 for x, y in zip(pres, pres[1:])]
            for i, iv in enumerate(ivs):
                if iv < per - PREREG_NUMBERS["runt_margin_ms"]:
                    runts += 1
                    late = int(rows[i].get("sleep_late_ns") or 0) > 1_000_000
                    late_runts += late
                    other_runts += not late
        results.append(("T1", "tick intervals on the grid", tot > 0 and on >= 0.99 * tot,
                        f"{on} of {tot} within 0.5 ms of whole ticks ({100.0 * on / max(1, tot):.2f}%)"))
        results.append(("T2", "tick runts (shown < 1 tick - 0.5 ms)", runts == 0, f"{runts} in {len(tick_runs)} tick runs "
                        f"({late_runts} right after a late wake-up of the present thread, {other_runts} other; "
                        f"bench runts < 0.5 x median, for the record: {bench_runts})"))
    else:
        missing.append("tick runs")

    rows = []
    for cost in ("6ms", "12ms", "24ms"):
        t, e = groups.get((cost, "tick"), []), groups.get((cost, "ema"), [])
        if len(t) < 3 or len(e) < 3:
            missing.append(f"{cost}: tick {len(t)} / ema {len(e)} runs (need 3 each)")
            continue
        REPEAT_N[0] = f"{len(t)} / {len(e)}"
        st = [load(os.path.join(r, "summary.json")) for r in t]
        se = [load(os.path.join(r, "summary.json")) for r in e]
        at = [load(os.path.join(r, "app", "summary.json")) for r in t]
        ae = [load(os.path.join(r, "app", "summary.json")) for r in e]
        ft, fe = mean(s["avg_fps"] for s in st), mean(s["avg_fps"] for s in se)
        if cost == "6ms":
            hz = tick_hz(t[0])
            results.append(("T3", "6ms tick capped at tick rate", abs(ft - hz) <= 0.015 * hz,
                            f"tick {ft:.1f} fps vs tick rate {hz:.1f} (ema {fe:.1f})"))
        else:
            results.append(("T4", f"{cost} tick throughput", ft >= 0.97 * fe, f"tick {ft:.1f} vs ema {fe:.1f} fps ({100 * (ft / fe - 1):+.1f}%)"))
        rows.append((cost, ft, fe, mean(s["fps_1pct_low"] for s in st), mean(s["fps_1pct_low"] for s in se),
                     mean(s["interval_cv"] for s in st), mean(s["interval_cv"] for s in se),
                     mean(x.get("latency_ms_p50", 0) for x in at), mean(x.get("latency_ms_p50", 0) for x in ae),
                     mean(x.get("latency_ms_p99", 0) for x in at), mean(x.get("latency_ms_p99", 0) for x in ae)))

    print("## tick vs ema: rules")
    print("| rule | check | result | values |")
    print("|---|---|---|---|")
    for c, what, ok, vals in results:
        print(f"| {c} | {what} | {'PASS' if ok else 'FAIL'} | {vals} |")
    for m in missing:
        print(f"| - | missing | MISSING | {m} |")
    print(f"\n## tick vs ema: numbers (means over {REPEAT_N[0]} runs; no pass/fail)")
    print("| cost | avg fps tick / ema | 1% low tick / ema | interval cv tick / ema | latency p50 ms tick / ema | latency p99 ms tick / ema |")
    print("|---|---|---|---|---|---|")
    for c, ft, fe, lt, le, ct, ce, pt, pe, qt, qe in rows:
        print(f"| {c} | {ft:.1f} / {fe:.1f} | {lt:.1f} / {le:.1f} | {ct:.3f} / {ce:.3f} | {pt:.1f} / {pe:.1f} | {qt:.1f} / {qe:.1f} |")
    # Advisory only: the highest refresh / N (N = 1..8) at or below the stream's 1% low fps
    # (both GPUs together, ema runs). A person may set O2G_PACER_DIV from it; no tool does.
    print("\n## suggested tick rate (advisory; report text only, never applied)")
    for c, ft, fe, lt, le, *_ in rows:
        cfg = load(os.path.join(groups[(c, "tick")][0], "app", "summary.json")).get("config", {})
        hz = float(cfg.get("tick_hz") or 0)  # the refresh rate (before any divisor)
        if hz <= 0:
            continue
        n = next((k for k in range(1, 9) if hz / k <= le), None)
        sug = f"refresh / {n} = {hz / n:.1f} Hz" if n else f"none (1% low {le:.1f} is below refresh / 8)"
        print(f"- {c}: stream avg {fe:.1f} fps, 1% low {le:.1f} fps -> {sug}")
    for p, run in burns.items():
        ws = burn_windows(run, os.path.join(outdir, "burn")) if os.path.exists(os.path.join(run, "summary.json")) else None
        w = [x for x in (ws or []) if x[0] == "burn rest"]
        if w:
            print(f"- burn (12 ms, GPU0 load, after its first second), {p}: fps {w[0][2]['fps']:.1f}, 1% low {w[0][2]['low1']:.1f}, cv {w[0][2]['cv']:.3f}, runts {w[0][2]['runts']}")
    opts = runs_in(os.path.join(outdir, "options"))
    if opts:
        print("\n## tick options (1 run each; for the record, no pass/fail)")
        print("| run | avg fps | 1% low | interval cv | latency p50 / p99 ms | dropped |")
        print("|---|---|---|---|---|---|")
        for run in opts:
            st, ap = load(os.path.join(run, "summary.json")), load(os.path.join(run, "app", "summary.json"))
            print(f"| {label(run)} | {st['avg_fps']:.1f} | {st['fps_1pct_low']:.1f} | {st['interval_cv']:.3f} | "
                  f"{ap.get('latency_ms_p50', 0):.1f} / {ap.get('latency_ms_p99', 0):.1f} | {ap.get('dropped_frames_counted', '-')} |")
    verdict = 2 if missing else (0 if all(ok for _, _, ok, _ in results) else 1)
    print("\nVerdict: " + {0: "PASS - tick behaves as designed on two GPUs",
                           1: "FAIL - see the failed rule; stop and report before more pacer runs",
                           2: "INCOMPLETE - runs missing, no verdict"}[verdict])
    return verdict


# ----------------------------------------------------------------- pre-registered claims
# docs/acceptance-criteria.md, version PREREG-1. These constants are the pre-registration; the docs
# test checks that the document states the same numbers. Change them only with a new version (and
# never after a series' data exists).
PREREG = "PREREG-1"
ALLOW_SIM = [False]  # --allow-simulated: simulated runs are not dropped as invalid (the whole output is then SIMULATED)
PAIRS = 5            # valid pairs per arm and cost: exactly the first 5 in repeat order are used
MAX_REPLACE = 2      # replacement pairs (repeat 6, 7) per cost for pairs dropped as invalid
MIN_FRAMES = 0.95    # a run with fewer counted frames than this x config frames is invalid
COSTS = ("6ms", "12ms", "24ms")
# The effect sizes and margins (docs/acceptance-criteria.md, table "Numbers"). Ratios are B / A.
PREREG_NUMBERS = {
    "alpha": 0.05,          # one-sided exact sign test
    "P1_dcv_ratio": 0.80,   # tick display interval CV <= 0.80 x ema
    "P2_dlow1_ratio": 1.05,  # tick display 1% low >= 1.05 x ema
    "T_fps_ratio": 0.97,    # rail, 12 and 24 ms: tick avg fps >= 0.97 x ema
    "T_cap_ratio": 0.985,   # rail, 6 ms: tick avg fps >= 0.985 x the tick rate
    "S1_fps_ratio": 1.03,   # 2:3 avg fps >= 1.03 x 1:1
    "S2_low1_ratio": 1.05,  # 2:3 1% low >= 1.05 x 1:1
    "S_cv_ratio": 1.10,     # rail: 2:3 interval CV <= 1.10 x 1:1
    "lat99_ticks": 1,       # rail: latency p99 B - A <= this many tick periods
    "runt_margin_ms": 0.5,  # a tick runt: shown for less than one period minus this
}
# Definitions (docs/acceptance-criteria.md, table "Definitions"; decided before any GPU data). The code
# below reads these values, so a change here changes the rule and the docs test sees the doc differ.
PREREG_RULES = {
    "low1_count": "ceil",                      # a 1% low uses the slowest ceil(1% of the intervals), at least 1
    "lat99_source": "app/frames-detail.csv",   # latency p99 from present_ns - submit_ns of the counted frames
    "config_check": "strict",                  # the arm's pacer and split plus the series' fixed settings below
    "exit_code_missing": "invalid",            # a run whose exit code is not recorded is invalid
    "exit_codes": "bench and app, any non-zero invalid",  # amendment 2: both are read, either non-zero = invalid
    "guard_rc_missing": "invalid",             # amendment 2: no readable guard.rc = invalid
    "gpu1_in_vm": "invalid",                   # amendment 2: a run folder holding GPU1_IN_VM (or run-meta gpu1_in_vm) is invalid
    "gpu1_nvml": "invalid",                    # amendment 2: run-meta.json must record gpu1_interval_ms 0 (no NVML polling of GPU1)
    "guard_noise": "invalid",                  # amendment 3: a run folder holding guard.noise is INVALID-noise (counted)
    "fixed_mode": "afr",
    "fixed_gpu_list": "gpu0,gpu1",
    "fixed_inflight": "2",
    "fixed_tick_hz": "165",                    # the tick rate (refresh / divisor); also the display model's rate
    "fixed_hash_every": "0",                   # amendment 2: no hashed (read-back) run in a claim series
    "fixed_warmup": "30",
    "fixed_ramp_s": "1.5",
    "fixed_transport": "link-*",               # the pinned host ring (link-syncfd or link-cpuwait), never cpu-memcpy
    "split_pacer": "tick",                     # the pacer both arms of the split series share
    "pair_config": "equal except the arm's keys",  # A and B of a pair: every other config key equal
    "latency_nonpositive": "no verdict",       # a counted frame with present_ns <= submit_ns
    "duplicate_frames": "no verdict",          # a frame number twice in frames.csv or frames-detail.csv
    "cost_steps_frames": "6ms 291/900, 12ms 584/600, 24ms 1169/300",
}
COST_SETTINGS = {c: tuple(int(x) for x in sf.split("/"))
                 for c, sf in (part.split() for part in PREREG_RULES["cost_steps_frames"].split(", "))}
assert tuple(COST_SETTINGS) == COSTS, "cost_steps_frames must name the costs in COSTS"
ARM_KEYS = {"pacer": ("pacer", "tick_hz", "tick_div", "tick_phase"), "split": ("split",)}  # pair_config: may differ


def sign_p(k, n):
    """One-sided exact sign test: P(X >= k) for X ~ Binomial(n, 1/2)."""
    return sum(math.comb(n, i) for i in range(k, n + 1)) / 2 ** n


NOISE_REASON = "INVALID-noise: NVIDIA flip-timeout lines in the kernel log (guard.noise)"
NOISE_LINE = "Runs excluded as NVIDIA flip-timeout noise (guard.noise, amendment 3)"


def noise_run(run):
    """True if the guard left guard.noise in the run folder (any file or link of that name, even empty)."""
    return os.path.lexists(os.path.join(run, "guard.noise"))


def run_invalid(run, want, cost=None):
    """Why a run cannot be used (decided before its metrics are read), or ''. want: the arm's config;
    cost: the series cost whose fixed settings the run must carry (PREREG_RULES, config_check strict)."""
    try:
        s = load(os.path.join(run, "summary.json"))
        a = load(os.path.join(run, "app", "summary.json"))
    except (OSError, BadInput) as e:
        return f"summary missing or unreadable ({type(e).__name__})"
    if not ALLOW_SIM[0] and simulated_reasons(run, os.path.dirname(run)):
        return "simulated"
    codes = [(who, (d.get("run") or {}).get("exit_code") if isinstance(d.get("run"), dict) else None)
             for who, d in (("bench", s), ("app", a))]
    if all(rc is None for _, rc in codes):
        if PREREG_RULES["exit_code_missing"] == "invalid":
            return "exit code not recorded"
    for who, rc in codes:   # exit_codes: both are read; either one non-zero makes the run invalid
        if rc is not None and (not isinstance(rc, (int, float)) or isinstance(rc, bool) or rc != 0):
            return f"exit code {rc}" + ("" if who == "bench" else " (app)")
    try:
        with open(os.path.join(run, "guard.rc")) as f:
            g = int(f.read().split("=")[-1])
    except (OSError, ValueError):
        g = None
        if PREREG_RULES["guard_rc_missing"] == "invalid":
            return "guard.rc missing or unreadable"
    if g is not None and g >= 2:
        return f"guard rc={g}"
    # guard_noise: the guard found NVIDIA display-engine flip-timeout lines in the kernel log (guard.noise);
    # not a GPU fault (its rc is unchanged), not a clean run
    if PREREG_RULES["guard_noise"] == "invalid" and noise_run(run):
        return NOISE_REASON
    try:
        meta = load(os.path.join(run, "run-meta.json"))
        meta_ok = isinstance(meta, dict)
    except (OSError, BadInput):
        meta_ok = False
    meta = meta if meta_ok else {}
    # gpu1_in_vm: the runner marks a run during which GPU1 was handed to a virtual machine (fail closed:
    # any run-meta value but absent or false counts too)
    if PREREG_RULES["gpu1_in_vm"] == "invalid" and (
            os.path.lexists(os.path.join(run, "GPU1_IN_VM")) or meta.get("gpu1_in_vm", False) is not False):
        return "GPU1 was in a VM (GPU1_IN_VM)"
    # gpu1_nvml: the bench records its NVML period for GPU1; only a recorded 0 (no polling) is valid
    if PREREG_RULES["gpu1_nvml"] == "invalid":
        if not meta_ok:
            return "run-meta.json missing or unreadable (GPU1 polling not recorded)"
        p = meta.get("gpu1_interval_ms")
        if not isinstance(p, int) or isinstance(p, bool) or p != 0:
            return f"GPU1 polled by NVML or not recorded (gpu1_interval_ms={p})"
    if os.path.exists(os.path.join(run, "DISTURBED")) or bool(meta.get("disturbed")):
        return "marked DISTURBED"
    cfg = a.get("config") or {}
    for k, v in want.items():
        if str(cfg.get(k)) != str(v):
            return f"config {k}={cfg.get(k)} (want {v})"
    if cost is not None and PREREG_RULES["config_check"] == "strict":
        steps, frames = COST_SETTINGS[cost]
        fixed = (("mode", PREREG_RULES["fixed_mode"]), ("gpu_list", PREREG_RULES["fixed_gpu_list"]),
                 ("inflight", PREREG_RULES["fixed_inflight"]), ("steps", steps), ("frames", frames),
                 ("hash_every", PREREG_RULES["fixed_hash_every"]), ("warmup", PREREG_RULES["fixed_warmup"]),
                 ("ramp_s", PREREG_RULES["fixed_ramp_s"]), ("transport", PREREG_RULES["fixed_transport"]))
        numeric = ("inflight", "hash_every", "warmup", "ramp_s")
        for k, v in fixed:
            have = cfg.get(k)
            try:
                if isinstance(v, int) or k in numeric:
                    same = float(have) == float(v)
                elif str(v).endswith("*"):
                    same = isinstance(have, str) and have.startswith(str(v)[:-1])
                    # o2g_simrun's model link: accepted only for a simulated run under --allow-simulated (the
                    # rehearsal's claim rows); such output is never a verdict (exit 8), and without the flag a
                    # simulated run is invalid before this check
                    if k == "transport" and have == "simulated" and ALLOW_SIM[0] and simulated_reasons(run, os.path.dirname(run)):
                        same = True
                else:
                    same = str(have) == str(v)
            except (TypeError, ValueError):
                same = False
            if not same:
                return f"config {k}={have} (the series fixes {v})"
        if cfg.get("pacer") == "tick":
            try:
                div = cfg.get("tick_div")
                thz = float(cfg.get("tick_hz")) / (float(div) if div not in (None, "null") else 1.0)
            except (TypeError, ValueError, ZeroDivisionError):
                thz = None
            if thz is None or abs(thz - float(PREREG_RULES["fixed_tick_hz"])) > 1e-9:
                return f"tick rate {thz} (the series fixes {PREREG_RULES['fixed_tick_hz']} Hz)"
    try:
        need = int(cfg.get("frames"))
        if int(s.get("frames") or a.get("frames") or 0) < MIN_FRAMES * need:
            return f"{s.get('frames')} counted frames of {need}"
    except (TypeError, ValueError):
        return "frame count unknown"
    fpg = s.get("frames_per_gpu") or {}
    if cfg.get("mode") == "afr" and isinstance(fpg, dict) and len([v for v in fpg.values() if v]) < 2:
        return "AFR run with frames from one GPU only"
    return ""


def tick_runts(run, cfg):
    """Frames of a tick run shown for less than one tick (interval < period - 0.5 ms), counted frames."""
    if cfg.get("pacer") != "tick" or cfg.get("tick_hz") in (None, "null"):
        return None
    div = cfg.get("tick_div")
    hz = float(cfg["tick_hz"]) / (float(div) if div not in (None, "null") else 1.0)
    if hz <= 0:
        return None
    p = os.path.join(run, "app", "frames.csv")
    _reading[0] = p
    with open(p, newline="", encoding="utf-8", errors="replace") as f:
        t = [int(r["present_ns"]) for r in csv.DictReader(f)]
    per = 1000.0 / hz
    return sum(1 for x, y in zip(t, t[1:]) if (y - x) / 1e6 < per - PREREG_NUMBERS["runt_margin_ms"])


def display_stats(run, hz):
    """The run as a FIFO display at hz would show it: each frame on the first refresh at or after its
    present time and after the previous frame's refresh (the pacer's own grid, phase 0 on the clock).
    For a tick run this changes nothing; for ema and off it adds the display's rounding, so both arms
    are compared on what reaches the screen. Returns (interval CV, 1% low fps) over the counted frames."""
    p = os.path.join(run, "app", "frames.csv")
    _reading[0] = p
    with open(p, newline="", encoding="utf-8", errors="replace") as f:
        t = [int(r["present_ns"]) for r in csv.DictReader(f)]
    per = 1e9 / hz
    shown, last = [], None
    for x in t:
        k = math.ceil(x / per - 1e-6)
        if last is not None and k <= last:
            k = last + 1
        shown.append(k)
        last = k
    iv = [(b - a) * per / 1e6 for a, b in zip(shown, shown[1:])]
    if len(iv) < 10:
        raise BadInput(f"{p}: fewer than 10 frames")
    mean = sum(iv) / len(iv)
    cv = math.sqrt(sum((v - mean) ** 2 for v in iv) / len(iv)) / mean
    k = max(1, math.ceil(len(iv) * 0.01) if PREREG_RULES["low1_count"] == "ceil" else int(len(iv) * 0.01))
    slow = sorted(iv)[-k:]
    return cv, 1000.0 / (sum(slow) / len(slow))


def latency_p99(run):
    """Latency p99 (ms) recomputed from app/frames-detail.csv: present_ns - submit_ns of every counted frame
    (the frames of app/frames.csv), linear-interpolated percentile. Never read from a summary."""
    p = os.path.join(run, "app", "frames.csv")
    _reading[0] = p
    with open(p, newline="", encoding="utf-8", errors="replace") as f:
        counted = [int(r["frame"]) for r in csv.DictReader(f)]
    if len(set(counted)) != len(counted) and PREREG_RULES["duplicate_frames"] == "no verdict":
        raise BadInput(f"{p}: a frame number appears twice")
    by, seen = {}, set()
    for r in detail(run):
        try:
            fr = int(r["frame"])
        except (KeyError, TypeError, ValueError):
            continue
        if fr in seen and PREREG_RULES["duplicate_frames"] == "no verdict":
            raise BadInput(f"{run}: frame {fr} appears twice in frames-detail.csv")
        seen.add(fr)
        try:
            by[fr] = (int(r["present_ns"]) - int(r["submit_ns"])) / 1e6
        except (KeyError, TypeError, ValueError):
            continue
    missing = [fr for fr in counted if fr not in by]
    if missing or not counted:
        raise BadInput(f"{run}: frames-detail.csv has no submit/present time for {len(missing) or 'any'} counted "
                       f"frame(s) (first {missing[0] if missing else '-'}); latency is never taken from a summary")
    bad = [fr for fr in counted if by[fr] <= 0]
    if bad and PREREG_RULES["latency_nonpositive"] == "no verdict":
        raise BadInput(f"{run}: {len(bad)} counted frame(s) shown at or before their submit (first {bad[0]}): "
                       f"a clock error, no verdict")
    v = sorted(by[fr] for fr in counted)
    k = (len(v) - 1) * 0.99
    lo, hi = math.floor(k), math.ceil(k)
    return v[lo] + (v[hi] - v[lo]) * (k - lo)


def metrics(run, hz):
    s = load(os.path.join(run, "summary.json"))
    a = load(os.path.join(run, "app", "summary.json"))
    tr = tick_runts(run, a.get("config") or {})
    dcv, dlow = display_stats(run, hz)
    return {"avg_fps": float(s["avg_fps"]), "low1": float(s["fps_1pct_low"]), "cv": float(s["interval_cv"]),
            "runts": int(s["runts"]) if tr is None else tr, "lat99": latency_p99(run),
            "dcv": dcv, "dlow1": dlow}


def pair_config_differs(ra, rb, kind):
    """pair_config: the first config key (not one of the arm's ARM_KEYS) on which A and B differ, or ''."""
    ca = load(os.path.join(ra, "app", "summary.json")).get("config") or {}
    cb = load(os.path.join(rb, "app", "summary.json")).get("config") or {}
    for k in sorted(set(ca) | set(cb)):
        if k not in ARM_KEYS[kind] and str(ca.get(k)) != str(cb.get(k)):
            return f"config {k} differs between the arms ({ca.get(k)} vs {cb.get(k)})"
    return ""


def pairs_for(groups, cost, arm_a, arm_b, want_a, want_b, notes, hz, same_pacer=False, kind=None, noise=None):
    """The first PAIRS valid (a, b) pairs of one cost in repeat order; invalid pairs are listed, not used.
    noise: a list that gets the labels of the INVALID-noise runs of every pair examined (used or dropped;
    pairs after the last one needed are never read, amendment 3)."""
    ra, rb = groups.get((cost, arm_a), {}), groups.get((cost, arm_b), {})
    got, dropped = [], 0
    for r in sorted(set(ra) | set(rb)):
        if len(got) == PAIRS:
            break
        if r > PAIRS + MAX_REPLACE:
            notes.append(f"{cost}: repeat {r} ignored (only {MAX_REPLACE} replacement pairs allowed)")
            continue
        if r not in ra or r not in rb:
            notes.append(f"{cost} r{r}: no pair ({arm_a if r not in ra else arm_b} missing)")
            dropped += 1
            continue
        if noise is not None:
            noise.extend(label(x) for x in (ra[r], rb[r]) if noise_run(x))
        why = run_invalid(ra[r], want_a, cost) or run_invalid(rb[r], want_b, cost)
        if not why and same_pacer and PREREG_RULES["config_check"] == "strict":
            pa = (load(os.path.join(ra[r], "app", "summary.json")).get("config") or {}).get("pacer")
            pb = (load(os.path.join(rb[r], "app", "summary.json")).get("config") or {}).get("pacer")
            if pa != pb:
                why = f"pacer differs between the arms ({pa} vs {pb})"
        if not why and kind and PREREG_RULES["config_check"] == "strict":
            why = pair_config_differs(ra[r], rb[r], kind)
        if why:
            notes.append(f"{cost} r{r}: pair dropped ({why})")
            dropped += 1
            continue
        got.append((r, metrics(ra[r], hz), metrics(rb[r], hz)))
    return got


def claim(name, pairs, key, better, effect):
    """One primary claim: B better than A on 'key' ('higher' or 'lower' is better) by the effect
    (a ratio B/A: >= effect for higher, <= effect for lower), with every pair favouring B
    (one-sided exact sign test p <= 0.05)."""
    q = [b[key] / a[key] if a[key] else (1.0 if b[key] == 0 else float("inf")) for _, a, b in pairs]
    fav = sum(1 for x in q if (x > 1.0 if better == "higher" else x < 1.0))
    med = statistics.median(q)
    p = sign_p(fav, len(q))
    ok = len(q) == PAIRS and p <= PREREG_NUMBERS["alpha"] and (med >= effect if better == "higher" else med <= effect)
    return ok, f"median ratio {med:.3f} (need {'>=' if better == 'higher' else '<='} {effect}), {fav}/{len(q)} pairs favour it, sign test p={p:.3f}"


def guard_rail(pairs, key, kind, margin):
    """Non-inferiority: kind 'ratio>=' (median B/A >= margin), 'diff<=' (median B-A <= margin)."""
    if kind == "ratio>=":
        v = statistics.median(b[key] / a[key] for _, a, b in pairs)
        return v >= margin, f"median ratio {v:.3f} (need >= {margin})"
    v = statistics.median(b[key] - a[key] for _, a, b in pairs)
    return v <= margin, f"median difference {v:+.2f} (need <= {margin:+.2f})"


CLAIM_SERIES = {  # kind: (subfolder, label pattern: cost, arm, repeat)
    "pacer": ("repeat", r"(\d+ms)-afr-2-3-(tick|ema)-r(\d+)$"),
    "split": ("split", r"(\d+ms)-afr-(1-1|2-3)-r(\d+)$"),
}
LAST_CLAIMS = {}  # the last report_claims result, for --verdict


def claim_groups(sub, rx):
    g = {}
    for run in runs_in(sub):
        m = re.match(rx, label(run))
        if m:
            g.setdefault((m.group(1), m.group(2)), {})[int(m.group(3))] = run
    return g


def report_claims(kind, outdir):
    """Pre-registered claims (docs/acceptance-criteria.md). Returns 0 complete, 2 incomplete."""
    notes, rows, incomplete, noisy = [], [], [], []
    sub, rx = CLAIM_SERIES[kind]
    groups = claim_groups(os.path.join(outdir, sub), rx)
    if kind == "pacer":
        a_arm, b_arm, title = "ema", "tick", "tick (B) vs ema (A), AFR 2:3, 2 frames in flight"
    else:
        a_arm, b_arm, title = "1-1", "2-3", "split 2:3 (B) vs 1:1 (A), same pacer"
    for cost in COSTS:
        sp = {"pacer": PREREG_RULES["split_pacer"]}   # the split series' shared pacer, pinned
        want_a = {"pacer": "ema", "split": "2:3"} if kind == "pacer" else {"split": "1:1", **sp}
        want_b = {"pacer": "tick", "split": "2:3"} if kind == "pacer" else {"split": "2:3", **sp}
        # the display rate and the latency rail's tick period: the pre-registered tick rate, never read from a run
        hz = float(PREREG_RULES["fixed_tick_hz"])
        tick_ms = PREREG_NUMBERS["lat99_ticks"] * 1000.0 / hz
        pairs = pairs_for(groups, cost, a_arm, b_arm, want_a, want_b, notes, hz, same_pacer=kind == "split", kind=kind, noise=noisy)
        if len(pairs) < PAIRS:
            incomplete.append(f"{cost}: {len(pairs)} valid pairs (need {PAIRS})")
            continue
        if kind == "pacer":
            prim = [("P1 tick is smoother (display interval CV)", "dcv", "lower", PREREG_NUMBERS["P1_dcv_ratio"]),
                    ("P2 tick has better 1% lows (display)", "dlow1", "higher", PREREG_NUMBERS["P2_dlow1_ratio"])]
            rails = [("latency p99 ms", "lat99", "diff<=", tick_ms)]
            rails.append(("avg fps", "avg_fps", "ratio>=", PREREG_NUMBERS["T_fps_ratio"]) if cost != "6ms"
                         else ("tick at its tick rate", "avg_fps", "cap", hz))
        else:
            prim = [("S1 2:3 is faster (avg fps)", "avg_fps", "higher", PREREG_NUMBERS["S1_fps_ratio"]),
                    ("S2 2:3 has better 1% lows", "low1", "higher", PREREG_NUMBERS["S2_low1_ratio"])]
            rails = [("interval CV", "cv", "ratio<=", PREREG_NUMBERS["S_cv_ratio"]), ("latency p99 ms", "lat99", "diff<=", tick_ms)]
        rail_ok = True
        for nm, key, k2, m in rails:
            if k2 == "cap":  # 6 ms: tick caps the rate at the tick rate, so no throughput rail against ema
                v = statistics.median(b[key] for _, _, b in pairs)
                c = PREREG_NUMBERS["T_cap_ratio"]
                ok, txt = v >= c * m, f"median tick avg fps {v:.1f} (need >= {c} x {m:.1f} = {c * m:.1f})"
            elif k2 == "ratio<=":
                v = statistics.median(b[key] / a[key] for _, a, b in pairs)
                ok, txt = v <= m, f"median ratio {v:.3f} (need <= {m})"
            else:
                ok, txt = guard_rail(pairs, key, k2, m)
            rail_ok = rail_ok and ok
            rows.append((cost, "rail: " + nm, ok, txt))
        runts_b = sum(b["runts"] for _, _, b in pairs)
        runts_a = sum(a["runts"] for _, a, _ in pairs)
        rok = runts_b == 0 if kind == "pacer" else runts_b <= runts_a
        rail_ok = rail_ok and rok
        rows.append((cost, "rail: runts", rok, f"B {runts_b}, A {runts_a} (need {'B = 0' if kind == 'pacer' else 'B <= A'})"))
        for nm, key, better, eff in prim:
            ok, txt = claim(nm, pairs, key, better, eff)
            rows.append((cost, nm, ok and rail_ok, txt + ("" if rail_ok else "; a guard rail failed")))
            # the opposite claim, by the same rules (reported so a loss is as visible as a win)
            inv = [(r, b, a) for r, a, b in pairs]
            ok2, txt2 = claim(nm, inv, key, better, eff)
            if ok2:
                rows.append((cost, "OPPOSITE of " + nm, True, txt2))
    print(f"## Pre-registered claims ({PREREG}): {title}")
    print(f"Method: {PAIRS} valid pairs per cost in repeat order, paired ratios, medians, one-sided exact sign test "
          f"(p <= {PREREG_NUMBERS['alpha']}), guard rails must hold; no value-based outlier removal (docs/acceptance-criteria.md).")
    print("| cost | claim or guard rail | result | values |")
    print("|---|---|---|---|")
    for cost, what, ok, txt in rows:
        res = ("HOLDS" if ok else "FAILS") if what.startswith("rail") else ("SUPPORTED" if ok else "NOT SUPPORTED")
        print(f"| {cost} | {what} | {res} | {txt} |")
    for m in incomplete:
        print(f"| - | missing | INCOMPLETE | {m} |")
    if notes:
        print("\nPairs not used (listed, never silently dropped):")
        for n in notes:
            print(f"- {n}")
    print(f"\n{NOISE_LINE}: {len(noisy)}" + (f" ({', '.join(noisy)})" if noisy else ""))
    for nm in sorted({w for _, w, _, _ in rows if not w.startswith(("rail", "OPPOSITE"))}):
        costs = [c for c, w, ok, _ in rows if w == nm and ok]
        allc = len(costs) == len(COSTS)
        print(f"\nClaim {nm}: " + ("SUPPORTED at every cost (may be stated in general)" if allc else
                                      f"supported at {', '.join(costs)} only (state with those costs)" if costs else
                                      "NOT SUPPORTED (do not state it)"))
    v = 2 if incomplete else 0
    LAST_CLAIMS.clear()
    LAST_CLAIMS.update(kind=kind, rows=rows, incomplete=incomplete, notes=notes, noise=len(noisy))
    print("\nVerdict: " + ("INCOMPLETE - not enough valid pairs, no claim may be made" if v else
                           "COMPLETE - the claims above are the result; nothing else may be claimed from this series"))
    return v


def criteria_fingerprint():
    """SHA-256 (first 16 hex digits) of the pre-registered constants: printed with every verdict, so a
    verdict names the exact criteria it used (docs/acceptance-criteria.md)."""
    import hashlib
    blob = json.dumps({"prereg": PREREG, "pairs": PAIRS, "max_replace": MAX_REPLACE, "min_frames": MIN_FRAMES,
                       "costs": list(COSTS), "numbers": PREREG_NUMBERS, "rules": PREREG_RULES}, sort_keys=True)
    return hashlib.sha256(blob.encode()).hexdigest()[:16]


def verdict_problems(outdir):
    """Why a folder cannot get a PREREG-1 verdict at all (before any metric is read): (kind, problems)."""
    if not os.path.isdir(outdir):
        return None, [f"{outdir}: not a folder"]
    kinds, problems = [], []
    for kind, (sub, rx) in CLAIM_SERIES.items():
        d = os.path.join(outdir, sub)
        if not os.path.isdir(d):
            continue
        entries = sorted(e for e in os.listdir(d) if os.path.isdir(os.path.join(d, e)))
        matched = [e for e in entries if re.match(rx, e)]
        if not matched:
            continue
        kinds.append(kind)
        for e in entries:  # every run folder in a claim series must be one of its runs
            m = re.match(rx, e)
            if not m:
                problems.append(f"{sub}/{e}: not a run of the {kind} series (label <cost>-...-r<n>)")
            elif m.group(1) not in COSTS:
                problems.append(f"{sub}/{e}: cost {m.group(1)} is not pre-registered ({', '.join(COSTS)})")
            elif int(m.group(3)) < 1:
                problems.append(f"{sub}/{e}: repeat numbers start at 1")
    if len(kinds) != 1:
        problems.insert(0, "no claim series (repeat/<cost>-afr-2-3-tick|ema-r<n> or split/<cost>-afr-1-1|2-3-r<n>)"
                        if not kinds else f"more than one claim series in one folder ({', '.join(kinds)})")
        return None, problems
    return kinds[0], problems


def report_verdict(outdir):
    """The one PREREG-1 verdict for a claim series folder. 0 all claims supported at every cost, 1 complete
    but not all supported, 2 no verdict (missing, invalid or unknown runs)."""
    print(f"Criteria: {PREREG}, fingerprint {criteria_fingerprint()} (docs/acceptance-criteria.md)")
    kind, problems = verdict_problems(outdir)
    if problems:
        print("Problems (no verdict is given from this folder):")
        for m in problems[:50]:
            print(f"- {m}")
        print(f"\nVerdict: NO VERDICT ({PREREG}) - " + problems[0])
        return 2
    report_claims(kind, outdir)
    res = dict(LAST_CLAIMS)
    if res.get("kind") != kind or res.get("incomplete"):
        why = "; ".join(res.get("incomplete") or ["the claims were not computed"])
        print(f"\nVerdict: NO VERDICT ({PREREG}, {kind} series) - not enough valid pairs ({why}); "
              f"INVALID-noise runs: {res.get('noise', 0)}")
        return 2
    names = [w for _, w, _, _ in res["rows"] if not w.startswith(("rail", "OPPOSITE"))]
    names = sorted(set(names))
    want = 2  # every series has two primary claims (P1, P2 or S1, S2)
    if len(names) != want:
        print(f"\nVerdict: NO VERDICT ({PREREG}, {kind} series) - {len(names)} primary claims computed (need {want})")
        return 2
    parts, all_ok = [], True
    for nm in names:
        costs = [c for c, w, ok, _ in res["rows"] if w == nm and ok]
        n_rows = len([1 for c, w, _, _ in res["rows"] if w == nm])
        if n_rows != len(COSTS):
            print(f"\nVerdict: NO VERDICT ({PREREG}, {kind} series) - claim {nm.split()[0]} computed at {n_rows} costs")
            return 2
        all_ok = all_ok and len(costs) == len(COSTS)
        parts.append(f"{nm.split()[0]} " + ("at every cost" if len(costs) == len(COSTS) else
                                           f"at {', '.join(costs)} only" if costs else "not supported"))
    opposite = sorted({w[len("OPPOSITE of "):].split()[0] for _, w, ok, _ in res["rows"] if w.startswith("OPPOSITE") and ok})
    tail = f"; the OPPOSITE holds for {', '.join(opposite)} at some cost" if opposite else ""
    print(f"\nVerdict: {'CLAIMS SUPPORTED' if all_ok else 'NOT ALL CLAIMS SUPPORTED'} ({PREREG}, {kind} series) - "
          + "; ".join(parts) + tail + f"; INVALID-noise runs: {res['noise']}")
    return 0 if all_ok else 1


# ----------------------------------------------------------------- simulated input
def _truthy(v):
    return v is True or v == 1 or (isinstance(v, str) and v.strip().lower() in ("true", "yes", "1"))


def simulated_reasons(path, root=None, limit=50):
    """Why the tree at 'path' counts as simulated (docs/rehearsal.md): a file named SIMULATED in it,
    below it, or in a folder between it and 'root'; or "simulated": true in a summary.json, run.json
    or run-meta.json below it. [] = not simulated."""
    out = []
    root = os.path.abspath(root or path)
    d = os.path.abspath(path)
    while True:  # the path and its parents up to root
        if os.path.lexists(os.path.join(d, "SIMULATED")):
            out.append(os.path.join(d, "SIMULATED"))
        if d == root or os.path.dirname(d) == d or not d.startswith(root):
            break
        d = os.path.dirname(d)
    if os.path.isdir(path):
        for dp, dn, fn in os.walk(path):
            if "SIMULATED" in fn and os.path.join(dp, "SIMULATED") not in out:
                out.append(os.path.join(dp, "SIMULATED"))
            for name in ("summary.json", "run.json", "run-meta.json"):
                if name in fn:
                    p = os.path.join(dp, name)
                    try:
                        with open(p, encoding="utf-8", errors="replace") as f:
                            text = f.read(1 << 22)
                        try:
                            data = json.loads(text)
                            hit = isinstance(data, dict) and _truthy(data.get("simulated"))
                        except ValueError:
                            hit = re.search(r'"simulated"\s*:\s*true', text) is not None  # fail safe
                    except OSError:
                        hit = False
                    if hit:
                        out.append(p)
            if len(out) >= limit:
                break
    return out


def main():
    argv = [x for x in sys.argv[1:] if x != "--allow-simulated"]
    allow_sim = len(argv) != len(sys.argv) - 1
    modes = ("split", "lowcost", "latency", "repeat", "accept", "pacer", "claim-pacer", "claim-split", "--verdict")
    if len(argv) != 2 or argv[0] not in modes:
        print(__doc__)
        return 64
    mode, outdir = argv
    sim = simulated_reasons(outdir)
    if sim and not allow_sim:
        print(f"Verdict: REFUSED - simulated input, not a measurement ({len(sim)} marker(s), first: "
              f"{os.path.relpath(sim[0], outdir)}); no numbers, no verdict. --allow-simulated computes the "
              f"rules for a rehearsal, never a verdict (docs/rehearsal.md)")
        return 7
    if sim:
        ALLOW_SIM[0] = True
        import contextlib
        import io
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            v = _run(mode, outdir)
        text = buf.getvalue().replace("\nVerdict: ", "\nRules on SIMULATED input (not a verdict): ")
        if text.startswith("Verdict: "):
            text = "Rules on SIMULATED input (not a verdict): " + text[len("Verdict: "):]
        print("SIMULATED INPUT - a rehearsal, not a measurement; nothing below is a result.\n")
        print(text, end="")
        what = ({0: "COMPLETE", 2: "INCOMPLETE"} if mode.startswith("claim") else
                {0: "CLAIMS SUPPORTED", 1: "NOT ALL CLAIMS SUPPORTED", 2: "NO VERDICT"} if mode == "--verdict" else
                {0: "PASS", 1: "FAIL", 2: "INCOMPLETE"}).get(v, str(v))
        print(f"\nVerdict: SIMULATED (rules computed: {what}; NOT an acceptance, not a measurement)")
        return 8
    return _run(mode, outdir)


def _run(mode, outdir):
    try:
        if mode == "--verdict":
            return report_verdict(outdir)
        print(pacers_line(outdir))
        if mode == "accept":
            return report_accept(outdir)
        if mode == "pacer":
            return report_pacer(outdir)
        if mode in ("claim-pacer", "claim-split"):
            return report_claims(mode.split("-")[1], outdir)
        {"split": report_split, "lowcost": report_lowcost, "latency": report_latency,
         "repeat": report_repeat}[mode](outdir)
        return 0
    except BadInput as e:
        print(f"\nVerdict: INCOMPLETE - broken input, no verdict: {e}", file=sys.stderr)
        return 2
    except (OSError, KeyError, TypeError, ValueError, IndexError, AttributeError, ZeroDivisionError,
            OverflowError, StatisticsError, csv.Error) as e:
        # A run file with missing fields, wrong types or broken values: no verdict from it.
        print(f"\nVerdict: INCOMPLETE - broken input, no verdict: {_reading[0]}: "
              f"{type(e).__name__}: {str(e)[:200]}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
