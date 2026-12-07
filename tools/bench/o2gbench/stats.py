# SPDX-License-Identifier: MIT
"""Statistics for frame intervals and GPU samples (definitions in tools/bench/README.md).

Definitions match the baseline harness where both exist (linear-interpolated percentiles; "1% low" =
FPS from the mean of the slowest 1% of intervals), so both tools give the same numbers for the same data.
"""
import math
import statistics
from collections import Counter


def pct(sorted_vals, p):
    """Linear-interpolated percentile, p in 0..100, of an already sorted list."""
    if not sorted_vals:
        return float("nan")
    k = (len(sorted_vals) - 1) * p / 100.0
    lo, hi = math.floor(k), math.ceil(k)
    return sorted_vals[lo] + (sorted_vals[hi] - sorted_vals[lo]) * (k - lo)


def low_fps(sorted_ms, frac):
    """FPS from the mean of the slowest `frac` of intervals (at least one interval)."""
    k = max(1, int(math.ceil(len(sorted_ms) * frac)))
    worst = sorted_ms[-k:]
    return 1000.0 / (sum(worst) / k)


def frame_stats(intervals_ms, gpus=None):
    """intervals_ms: time between consecutive frames. gpus: GPU index per frame (len = intervals + 1) or None."""
    n = len(intervals_ms)
    if n < 2:
        return {"frames": n + 1 if n else 0, "error": "too few frames"}
    s = sorted(intervals_ms)
    total = sum(intervals_ms)
    med = pct(s, 50)
    mean = total / n
    runts = sum(1 for v in intervals_ms if v < 0.5 * med)
    slow = sum(1 for v in intervals_ms if v > 1.5 * med)
    out = {
        "frames": n + 1,
        "duration_s": round(total / 1000.0, 4),
        "avg_fps": n / (total / 1000.0),
        "p50_ms": med,
        "p95_ms": pct(s, 95),
        "p99_ms": pct(s, 99),
        "max_ms": s[-1],
        "fps_1pct_low": low_fps(s, 0.01),
        "fps_0p1pct_low": low_fps(s, 0.001),
        "interval_cv": statistics.pstdev(intervals_ms) / mean if mean > 0 else float("nan"),
        "stutter_ratio": (runts + slow) / n,
        "runts": runts,
        "slow_frames": slow,
    }
    if gpus is not None:
        c = Counter(gpus)
        out["frames_per_gpu"] = {str(k): v for k, v in sorted(c.items())}
        # AFR sanity: how often two consecutive frames came from the same GPU (0 for perfect alternation)
        known = [g for g in gpus if g >= 0]
        if len(set(known)) > 1:
            out["same_gpu_repeats"] = sum(1 for i in range(1, len(known)) if known[i] == known[i - 1])
    return out


def _vals(rows, col):
    out = []
    for r in rows:
        v = r.get(col)
        if v is None or v == "":
            continue
        try:
            out.append(float(v))
        except ValueError:
            pass
    return out


def _mean(v):
    return sum(v) / len(v) if v else None


def gpu_stats(rows, t0_ns=None, t1_ns=None):
    """Per-GPU summary of METRICS GPU sample rows (dicts) inside [t0, t1]."""
    by = {}
    for r in rows:
        t = int(float(r["t_ns"]))
        if (t0_ns is not None and t < t0_ns) or (t1_ns is not None and t > t1_ns):
            continue
        by.setdefault(int(r["gpu"]), []).append(r)
    out = {}
    for g, rs in sorted(by.items()):
        ts = sorted(int(float(r["t_ns"])) for r in rs)
        span = (ts[-1] - ts[0]) / 1e9 if len(ts) > 1 else 0
        links = Counter((r.get("pcie_gen"), r.get("pcie_width")) for r in rs)
        util = _vals(rs, "util_pct")
        tx, rx = _vals(rs, "pcie_tx_kbs"), _vals(rs, "pcie_rx_kbs")
        mem = _vals(rs, "mem_used_mib")
        pw = _vals(rs, "power_w")
        out[str(g)] = {
            "samples": len(rs),
            "sample_hz": round((len(ts) - 1) / span, 2) if span > 0 else None,
            "util_avg": _mean(util),
            "util_max": max(util) if util else None,
            "mem_used_avg_mib": _mean(mem),
            "mem_used_max_mib": max(mem) if mem else None,
            "pcie_tx_avg_mbs": _mean(tx) / 1024.0 if tx else None,
            "pcie_rx_avg_mbs": _mean(rx) / 1024.0 if rx else None,
            "pcie_tx_max_mbs": max(tx) / 1024.0 if tx else None,
            "pcie_rx_max_mbs": max(rx) / 1024.0 if rx else None,
            "pcie_link_modal": "Gen%s x%s" % links.most_common(1)[0][0],
            "pcie_link_seen": {"Gen%s x%s" % k: v for k, v in sorted(links.items(), key=lambda kv: str(kv[0]))},
            "power_avg_w": _mean(pw),
        }
    return out


def compare(base, other, noise_pct=3.0):
    """Compare two summary dicts. Returns rows (metric, base, other, change %, better?) and a verdict."""
    def g(s, k):
        return s.get(k)
    metrics = [("avg_fps", True), ("fps_1pct_low", True), ("fps_0p1pct_low", True),
               ("p50_ms", False), ("p95_ms", False), ("p99_ms", False),
               ("interval_cv", False), ("stutter_ratio", False)]
    rows = []
    for k, higher_better in metrics:
        a, b = g(base, k), g(other, k)
        ch = None
        if isinstance(a, (int, float)) and isinstance(b, (int, float)) and a not in (0, None):
            ch = (b - a) / a * 100.0
        rows.append({"metric": k, "base": a, "other": b, "change_pct": ch, "higher_is_better": higher_better})
    a, b = g(base, "avg_fps"), g(other, "avg_fps")
    speedup = (b / a) if a and b else None
    if speedup is None:
        verdict = "no data"
    elif abs(speedup - 1) * 100 < noise_pct:
        verdict = f"within noise (< {noise_pct:g}%)"
    elif speedup > 1:
        verdict = "faster"
    else:
        verdict = "slower"
    warnings = []
    ca, cb = base.get("config") or {}, other.get("config") or {}
    for k in ("resolution", "scene"):
        if ca.get(k) and cb.get(k) and ca.get(k) != cb.get(k):
            warnings.append(f"{k} differs: {ca.get(k)} vs {cb.get(k)}")
    if (base.get("driver") or "") != (other.get("driver") or ""):
        warnings.append(f"driver differs: {base.get('driver')} vs {other.get('driver')}")
    return {"speedup": speedup, "verdict": verdict, "noise_pct": noise_pct, "rows": rows, "warnings": warnings}
