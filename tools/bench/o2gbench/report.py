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
    out = [f"o2g-bench  {s.get('label', '')}  mode={cfg.get('mode', '?')}  gpus={cfg.get('gpus')}  "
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
