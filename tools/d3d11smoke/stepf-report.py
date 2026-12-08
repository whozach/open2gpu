#!/usr/bin/env python3
"""Step F v1 detection report from stored run folders (no GPU needed).

Reads what the DXVK fork wrote with O2G_DETECT=1:
  - the DXVK log (*_d3d11.log): one `O2G: step F: GPU<g> reads <resource> (<n> KiB) via <how>
    in frame <f>; last written on GPU<w> in frame <wf>` line per resource (first time only)
    and the `O2G: step F detection summary: ...` line;
  - optionally a verify CSV with the per-frame columns cross_count, cross_bytes (and, from forks with
    the work counters, draws, draws_indirect, dispatches, dispatches_indirect, first_cross_at);
  - the work per frame and first cross position lines, and the logical-owner markers
    (O2G_AFR=logical: one GPU, no second device; docs/logical-owner-mode.md). A logical run is
    labelled as such: its counts are for diagnosis only.

usage: stepf-report.py [--json] RUN [RUN ...]
  RUN = a run folder (searched for *_d3d11.log and verify.csv) or a log file.
Prints one Markdown section per run: summary, the resources that crossed between GPUs
(kind, size, format, bind flags, how they were read, frame distance to the write) and a
short reading. Exit 0 if every run had a detection log, 1 if one had none.
SPDX-License-Identifier: MIT
"""
import csv
import glob
import json
import os
import re
import sys

CROSS_RE = re.compile(
    r"O2G: step F: GPU(?P<gpu>\d) reads (?P<desc>.+?) \((?P<kib>\d+) KiB\) via (?P<via>.+?) "
    r"in frame (?P<frame>\d+); last written on GPU(?P<writer>\d) in frame (?P<wframe>\d+)")
SUMMARY_RE = re.compile(
    r"O2G: step F detection summary: (?P<resources>\d+) resources read on a GPU without their current "
    r"contents; (?P<frames_with>\d+) of (?P<frames>\d+) frames had such reads; per frame avg "
    r"(?P<avg>[0-9.eE+-]+) reads \(max (?P<max>\d+)\), (?P<mib>[0-9.eE+-]+) MiB")
ON_RE = re.compile(r"O2G: step F detection on")
LOGICAL_RE = re.compile(r"O2G: step F detection on \(.*logical owners|O2G: step F owners: logical")
NUM = r"[0-9]+(?:\.[0-9]+)?"
WORK_RE = re.compile(rf"O2G: step F work per frame: draws (?P<draws>{NUM}) \(indirect (?P<draws_indirect>{NUM})\), "
                     rf"dispatches (?P<dispatches>{NUM}) \(indirect (?P<dispatches_indirect>{NUM})\); (?P<frames>\d+) frames$")
POS_RE = re.compile(rf"O2G: step F first cross position: (?:(?P<none>0) frames, none|(?P<frames>\d+) frames, "
                    rf"min (?P<min>{NUM}), median (?P<median>{NUM}), p90 (?P<p90>{NUM}))$")
TEX_RE = re.compile(r"texture(?P<dim>[123])d (?P<size>[0-9x]+)(?: x(?P<array>\d+))? format (?P<fmt>\d+)")
BUF_RE = re.compile(r"buffer (?P<bytes>\d+) bytes")
BIND_RE = re.compile(r"bind 0x(?P<bind>[0-9a-fA-F]+)")

# D3D11_BIND_* flags
BIND_FLAGS = [(0x1, "VB"), (0x2, "IB"), (0x4, "CB"), (0x8, "SRV"), (0x10, "SO"),
              (0x20, "RTV"), (0x40, "DSV"), (0x80, "UAV")]
# Common DXGI_FORMAT values (others are shown as their number)
FORMATS = {2: "R32G32B32A32_FLOAT", 10: "R16G16B16A16_FLOAT", 24: "R10G10B10A2_UNORM",
           26: "R11G11B10_FLOAT", 28: "R8G8B8A8_UNORM", 29: "R8G8B8A8_UNORM_SRGB",
           34: "R16G16_FLOAT", 39: "R32_TYPELESS", 40: "D32_FLOAT", 41: "R32_FLOAT",
           44: "R24G8_TYPELESS", 45: "D24_UNORM_S8_UINT", 49: "R8G8_UNORM", 54: "R16_FLOAT",
           61: "R8_UNORM", 87: "B8G8R8A8_UNORM", 91: "B8G8R8A8_UNORM_SRGB"}


def bind_names(value):
    names = [n for bit, n in BIND_FLAGS if value & bit]
    return "+".join(names) if names else "none"


def parse_cross(m):
    d = m.groupdict()
    c = {"gpu": int(d["gpu"]), "writer": int(d["writer"]), "frame": int(d["frame"]),
         "written_frame": int(d["wframe"]), "kib": int(d["kib"]), "via": d["via"], "desc": d["desc"]}
    c["frame_distance"] = c["frame"] - c["written_frame"]
    t, b, bind = TEX_RE.search(d["desc"]), BUF_RE.search(d["desc"]), BIND_RE.search(d["desc"])
    if t:
        c["kind"] = f"texture{t['dim']}d"
        c["size"] = t["size"] + (f" x{t['array']}" if t["array"] and t["array"] != "1" else "")
        fmt = int(t["fmt"])
        c["format"] = FORMATS.get(fmt, f"format {fmt}")
    elif b:
        c["kind"], c["size"], c["format"] = "buffer", f"{b['bytes']} bytes", "-"
    else:
        c["kind"], c["size"], c["format"] = "resource", "-", "-"
    c["bind"] = bind_names(int(bind["bind"], 16)) if bind else "-"
    return c


def parse_log(text):
    out = {"detect_on": bool(ON_RE.search(text)), "logical": bool(LOGICAL_RE.search(text)), "crosses": [],
           "summary": None, "work": None, "cross_position": None}
    for line in text.splitlines():
        line = line.rstrip("\r")
        w = WORK_RE.search(line)
        if w:
            out["work"] = {k: (int(v) if k == "frames" else float(v)) for k, v in w.groupdict().items()}
            continue
        p = POS_RE.search(line)
        if p:
            d = p.groupdict()
            out["cross_position"] = ({"frames": 0} if d["none"] is not None else
                                     {"frames": int(d["frames"]), "min": float(d["min"]),
                                      "median": float(d["median"]), "p90": float(d["p90"])})
            continue
        m = CROSS_RE.search(line)
        if m:
            out["crosses"].append(parse_cross(m))
            continue
        s = SUMMARY_RE.search(line)
        if s:
            d = s.groupdict()
            out["summary"] = {"resources": int(d["resources"]), "frames_with": int(d["frames_with"]),
                              "frames": int(d["frames"]), "avg_reads": float(d["avg"]),
                              "max_reads": int(d["max"]), "mib_per_frame": float(d["mib"])}
    return out


def parse_verify(path):
    """Per-frame cross columns of a verify CSV (None if the file has none)."""
    with open(path, newline="") as f:
        rows = list(csv.DictReader(f))
    if not rows or "cross_count" not in rows[0]:
        return None
    counts = [int(r["cross_count"]) for r in rows]
    nbytes = [int(r["cross_bytes"]) for r in rows]
    with_cross = [i for i, c in enumerate(counts) if c]
    first = None
    if "first_cross_at" in rows[0]:
        first = [float(r["first_cross_at"]) for r in rows if (r.get("first_cross_at") or "").strip()]
    return {"frames": len(rows), "frames_with": len(with_cross),
            "first_cross_frames": None if first is None else len(first),
            "first_cross_median": None if not first else sorted(first)[(len(first) - 1) // 2],
            "first_frame_with": int(rows[with_cross[0]]["frame"]) if with_cross else None,
            "max_count": max(counts), "max_mib": max(nbytes) / 1048576.0,
            "mib_total": sum(nbytes) / 1048576.0}


def reading(log, verify):
    """A short plain reading of the result (facts from the log, no guesses)."""
    s, crosses = log["summary"], log["crosses"]
    if not log["detect_on"] and not s:
        return "no step F output: the run did not have O2G_DETECT=1 (or not in afr mode)"
    if s is None:
        return "detection was on but there is no summary line: the run did not end normally"
    if s["resources"] == 0:
        return "no cross-GPU reads: nothing this run read was last written by the other GPU (AFR-safe as far as step F v1 sees)"
    prev = sum(1 for c in crosses if c["frame_distance"] == 1)
    parts = [f"{s['resources']} resource(s) read on a GPU that did not write their current contents, "
             f"in {s['frames_with']} of {s['frames']} frames, {s['mib_per_frame']:.2f} MiB per frame on average"]
    if prev:
        parts.append(f"{prev} of them were written in the frame just before (history-style dependency: "
                     "plain AFR shows stale data there unless the contents are copied across)")
    if log.get("logical"):
        parts.append("logical owners on one GPU (O2G_AFR=logical): what AFR would have to copy, for diagnosis "
                     "only, not a two-GPU result")
    if verify and verify["frames_with"] != s["frames_with"]:
        parts.append(f"note: verify CSV counts {verify['frames_with']} frames with reads, the summary {s['frames_with']}")
    return "; ".join(parts)


def find_inputs(arg):
    if os.path.isfile(arg):
        return [arg], None
    logs = sorted(glob.glob(os.path.join(arg, "**", "*_d3d11.log"), recursive=True))
    ver = sorted(glob.glob(os.path.join(arg, "**", "verify.csv"), recursive=True))
    return logs, (ver[0] if ver else None)


def report(arg):
    logs, verify_path = find_inputs(arg)
    text = ""
    for p in logs:
        with open(p, errors="replace") as f:
            text += f.read() + "\n"
    log = parse_log(text)
    verify = parse_verify(verify_path) if verify_path else None
    return {"run": arg, "logs": logs, "verify_csv": verify_path, **log, "verify": verify,
            "reading": reading(log, verify), "has_output": bool(log["detect_on"] or log["summary"])}


def markdown(r):
    out = [f"## {r['run']}" + (" (logical owners, one GPU: diagnosis only)" if r.get("logical") else ""), ""]
    s = r["summary"]
    if s:
        out.append(f"- summary: {s['resources']} resources; {s['frames_with']} of {s['frames']} frames with "
                   f"cross-GPU reads; avg {s['avg_reads']:.3g} reads per frame (max {s['max_reads']}), "
                   f"{s['mib_per_frame']:.3g} MiB per frame")
    v = r["verify"]
    if v:
        out.append(f"- verify CSV: {v['frames_with']} of {v['frames']} frames with reads (first frame "
                   f"{v['first_frame_with']}), max {v['max_count']} reads / {v['max_mib']:.2f} MiB in a frame, "
                   f"{v['mib_total']:.1f} MiB in total")
    w = r.get("work")
    if w:
        out.append(f"- work per frame: {w['draws']:.3f} draws ({w['draws_indirect']:.3f} indirect), "
                   f"{w['dispatches']:.3f} dispatches ({w['dispatches_indirect']:.3f} indirect), {w['frames']} frames")
    pos = r.get("cross_position")
    if pos:
        out.append("- first cross position: no frame had a stale read" if pos["frames"] == 0 else
                   f"- first cross position (0 = first draw or dispatch, 1 = last): {pos['frames']} frames, "
                   f"min {pos['min']:.3f}, median {pos['median']:.3f}, p90 {pos['p90']:.3f}")
    out.append(f"- reading: {r['reading']}")
    if r["crosses"]:
        out += ["", "| GPU reads | written on GPU | frame (written) | kind | size | format | bind | KiB | via |",
                "|---|---|---|---|---|---|---|---|---|"]
        for c in r["crosses"]:
            out.append(f"| {c['gpu']} | {c['writer']} | {c['frame']} ({c['written_frame']}) | {c['kind']} | "
                       f"{c['size']} | {c['format']} | {c['bind']} | {c['kib']} | {c['via']} |")
    out.append("")
    return "\n".join(out)


def main(argv):
    as_json = "--json" in argv
    args = [a for a in argv if a != "--json"]
    if not args:
        print(__doc__.strip().split("\n\n")[1] if "\n\n" in __doc__ else __doc__)
        return 2
    results = [report(a) for a in args]
    if as_json:
        print(json.dumps(results, indent=1))
    else:
        print("\n".join(markdown(r) for r in results))
    return 0 if all(r["has_output"] for r in results) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
