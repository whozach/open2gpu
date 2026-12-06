#!/usr/bin/env python3
"""Open2GPU P1b report helper (standard library only).

  p1b_report.py split   OUTDIR   auto vs fixed splits + burn windows (run_p1b_split.sh)
  p1b_report.py lowcost OUTDIR   where time goes per frame at low cost (run_p1b_lowcost.sh)
  p1b_report.py latency OUTDIR   submit -> shown latency table (run_p1b_latency.sh)
  p1b_report.py repeat  OUTDIR   mean and spread over repeats (run_p1b_repeat.sh)
  p1b_report.py accept  OUTDIR   snapped auto split vs 2:3, pass/fail (run_p1b_snap_accept.sh; exit 0/1/2)

Reads the bench runner folders (<label>/summary.json, <label>/app/...).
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


def load(path):
    with open(path) as f:
        return json.load(f)


def detail(run):
    p = os.path.join(run, "app", "frames-detail.csv")
    if not os.path.exists(p):
        p = os.path.join(run, "frames-detail.csv")
    with open(p) as f:
        return list(csv.DictReader(f))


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
        with open(burner) as f:
            bt = [int(r["present_ns"]) for r in csv.DictReader(f)]
        b0, b1 = bt[0], bt[-1]
    except (OSError, IndexError, KeyError):
        return None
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
        except (OSError, ValueError):
            continue
        name = str(cfg.get("pacer", "?"))
        if name == "tick" and cfg.get("tick_hz") not in (None, "null"):
            name += f" ({float(cfg['tick_hz']):.0f} Hz)"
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


def main():
    if len(sys.argv) != 3 or sys.argv[1] not in ("split", "lowcost", "latency", "repeat", "accept"):
        print(__doc__)
        return 64
    print(pacers_line(sys.argv[2]))
    if sys.argv[1] == "accept":
        return report_accept(sys.argv[2])
    {"split": report_split, "lowcost": report_lowcost, "latency": report_latency,
     "repeat": report_repeat}[sys.argv[1]](sys.argv[2])
    return 0


if __name__ == "__main__":
    sys.exit(main())
