# SPDX-License-Identifier: MIT
"""Readable text tables for summaries and comparisons."""


def _f(v, nd=1, unit=""):
    if v is None:
        return "-"
    if isinstance(v, float):
        return f"{v:.{nd}f}{unit}"
    return f"{v}{unit}"


def _table(header, rows):
    w = [max(len(str(x)) for x in col) for col in zip(header, *rows)]
    line = lambda r: "  ".join(str(x).rjust(w[i]) if i else str(x).ljust(w[i]) for i, x in enumerate(r))
    return "\n".join([line(header), line(["-" * n for n in w])] + [line(r) for r in rows])


def summary_text(s):
    cfg = s.get("config") or {}
    run = s.get("run") or {}
    out = ["SIMULATED - not a measurement (frames from a model, no GPU)"] if s.get("simulated") else []
    out += [f"o2g-bench  {s.get('label', '')}  mode={cfg.get('mode', '?')}  gpus={cfg.get('gpus')}  "
           f"scene={cfg.get('scene') or '-'}  res={cfg.get('resolution') or '-'}",
           f"command exit={run.get('exit_code')}  wall={_f(run.get('wall_s'), 2)} s  frames from {run.get('frame_source')}"
           f"  skip={_f(run.get('skip_s'), 1)} s  driver {s.get('driver') or '-'}", ""]
    if s.get("avg_fps") is not None:
        out.append(_table(
            ["frames", "avg FPS", "1% low", "0.1% low", "p50 ms", "p95 ms", "p99 ms", "max ms", "interval CV", "stutter", "runts"],
            [[s.get("frames"), _f(s.get("avg_fps")), _f(s.get("fps_1pct_low")), _f(s.get("fps_0p1pct_low")),
              _f(s.get("p50_ms"), 2), _f(s.get("p95_ms"), 2), _f(s.get("p99_ms"), 2), _f(s.get("max_ms"), 2),
              _f(s.get("interval_cv"), 3), _f(100 * s["stutter_ratio"], 1, "%") if s.get("stutter_ratio") is not None else "-",
              s.get("runts")]]))
        if s.get("frames_per_gpu"):
            extra = f"frames per GPU: {s['frames_per_gpu']}"
            if "same_gpu_repeats" in s:
                extra += f"  same-GPU repeats: {s['same_gpu_repeats']}"
            out.append(extra)
    else:
        out.append(f"no frame data ({s.get('frames_error') or 'frame source none'})")
    out.append("")
    rows = []
    for g, d in sorted((s.get("gpus") or {}).items()):
        rows.append([f"GPU{g}", _f(d.get("util_avg"), 0, "%"), _f(d.get("util_max"), 0, "%"),
                     _f(d.get("idle_util_avg"), 0, "%"), _f(d.get("mem_used_max_mib"), 0),
                     _f(d.get("pcie_tx_avg_mbs"), 0), _f(d.get("pcie_rx_avg_mbs"), 0),
                     d.get("pcie_link_modal") or "-", _f(d.get("power_avg_w"), 0), _f(d.get("sample_hz"), 1)])
    if rows:
        out.append(_table(["GPU", "util avg", "util max", "idle before", "VRAM max MiB", "PCIe tx MB/s",
                           "PCIe rx MB/s", "link", "power W", "samples/s"], rows))
    for n in s.get("notes") or []:
        out.append(f"note: {n}")
    return "\n".join(out)


def compare_text(base, other, cmp):
    out = [f"compare  base: {base.get('label')} ({(base.get('config') or {}).get('mode')}, gpus "
           f"{(base.get('config') or {}).get('gpus')})  vs  {other.get('label')} "
           f"({(other.get('config') or {}).get('mode')}, gpus {(other.get('config') or {}).get('gpus')})", ""]
    rows = []
    for r in cmp["rows"]:
        nd = 3 if r["metric"] in ("interval_cv", "stutter_ratio") else (2 if r["metric"].endswith("_ms") else 1)
        ch = "-" if r["change_pct"] is None else f"{r['change_pct']:+.1f}%"
        rows.append([r["metric"], _f(r["base"], nd), _f(r["other"], nd), ch,
                     "higher" if r["higher_is_better"] else "lower"])
    out.append(_table(["metric", "base", "other", "change", "better"], rows))
    sp = cmp["speedup"]
    out.append("")
    out.append(f"speedup (avg FPS): {sp:.3f}x  ->  {cmp['verdict']}" if sp else f"speedup: {cmp['verdict']}")
    for w in cmp["warnings"]:
        out.append(f"warning: {w}")
    return "\n".join(out)


def results_table(summaries, base=0, noise_pct=3.0):
    """One markdown table for several runs (e.g. GPU0, GPU1, AFR) with speedup against `base`
    and against the best single-GPU run."""
    singles = [s for s in summaries if (s.get("config") or {}).get("mode") == "single" and s.get("avg_fps")]
    best = max(singles, key=lambda s: s["avg_fps"]) if singles else None
    b = summaries[base]
    gpu_ids = sorted({g for s in summaries for g in (s.get("gpus") or {})}, key=int)
    head = (["run", "mode", "GPUs", "avg FPS", "1% low", "0.1% low", "p99 ms", "interval CV", "runts"]
            + [f"GPU{g} util" for g in gpu_ids] + [f"GPU{g} idle before" for g in gpu_ids]
            + [f"vs {b.get('label')}"] + ([f"vs best 1-GPU ({best.get('label')})"] if best else []))
    rows = []
    for s in summaries:
        cfg = s.get("config") or {}
        g = s.get("gpus") or {}

        def sp(ref):
            if not (ref and ref.get("avg_fps") and s.get("avg_fps")):
                return "-"
            x = s["avg_fps"] / ref["avg_fps"]
            return f"{x:.2f}x" + (" (noise)" if abs(x - 1) * 100 < noise_pct and s is not ref else "")
        rows.append([s.get("label") + (" (SIMULATED)" if s.get("simulated") else ""), cfg.get("mode"), ",".join(str(x) for x in cfg.get("gpus") or []),
                     _f(s.get("avg_fps")), _f(s.get("fps_1pct_low")), _f(s.get("fps_0p1pct_low")),
                     _f(s.get("p99_ms"), 2), _f(s.get("interval_cv"), 3), s.get("runts", "-")]
                    + [_f((g.get(k) or {}).get("util_avg"), 0, "%") for k in gpu_ids]
                    + [_f((g.get(k) or {}).get("idle_util_avg"), 0, "%") for k in gpu_ids]
                    + [sp(b)] + ([sp(best)] if best else []))
    md = ["| " + " | ".join(head) + " |", "|" + "---|" * len(head)]
    md += ["| " + " | ".join(str(c) for c in r) + " |" for r in rows]
    notes = [f"Speedup = avg FPS / avg FPS of the reference; under {noise_pct:g}% is marked noise."]
    drivers = {s.get("driver") for s in summaries}
    if len(drivers) > 1:
        notes.append(f"warning: driver differs between runs: {sorted(d or '-' for d in drivers)}")
    for k in ("resolution", "scene"):
        vals = {(s.get("config") or {}).get(k) for s in summaries}
        if len(vals) > 1:
            notes.append(f"warning: {k} differs between runs: {sorted(str(v) for v in vals)}")
    sim = [s.get("label") for s in summaries if s.get("simulated")]
    if sim:
        notes.insert(0, f"SIMULATED runs (frames from a model, no GPU; not a measurement): {', '.join(map(str, sim))}")
    return "\n".join(md + [""] + notes)
