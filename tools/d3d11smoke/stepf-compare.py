#!/usr/bin/env python3
"""Step F: does logical-owner detection on one GPU match what real AFR reads across two GPUs?

Compares two stored run folders of the same scene, split and frame count (no GPU needed):
  AFR_RUN      O2G_AFR=afr (two devices), O2G_DETECT=1
  LOGICAL_RUN  O2G_AFR=logical (one GPU, owners only feed the detection), O2G_DETECT=1
From each: verify.csv (per frame: owner, cross_count, cross_bytes, draws, draws_indirect, dispatches,
dispatches_indirect, first_cross_at) and the DXVK log (*_d3d11.log: the per-resource "step F: GPU<g>
reads ..." lines, the detection summary, the "step F work per frame" and "step F first cross position"
lines).

PASS = every per-frame column equal frame by frame, the same resources crossing (same GPU, writer,
frame, written frame, description, way of reading, size), the same summary numbers, and the same work
and first-cross-position lines. FAIL lists what differs (first frames per column).
NO DATA = a run lacks the log, the summary, one of those lines or a column (e.g. a fork before 7a44413e).

usage: stepf-compare.py [--json] AFR_RUN LOGICAL_RUN      exit 0 PASS, 1 FAIL, 2 NO DATA
SPDX-License-Identifier: MIT
"""
import csv
import importlib.util
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location("stepf_report", os.path.join(HERE, "stepf-report.py"))
sr = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sr)

COLUMNS = ("owner", "cross_count", "cross_bytes", "draws", "draws_indirect", "dispatches",
           "dispatches_indirect", "first_cross_at")
WORK_RE = re.compile(r"O2G: step F work per frame: .*$", re.M)
POS_RE = re.compile(r"O2G: step F first cross position: .*$", re.M)
SUMMARY_KEYS = ("resources", "frames_with", "frames", "max_reads", "avg_reads", "mib_per_frame")
CROSS_KEYS = ("gpu", "writer", "frame", "written_frame", "desc", "via", "kib")


def load(run):
    """Everything compared, from one run folder; 'missing' lists what is not there."""
    logs, verify_path = sr.find_inputs(run)
    text = ""
    for p in logs:
        with open(p, errors="replace") as f:
            text += f.read() + "\n"
    log = sr.parse_log(text)
    missing = []
    if not logs:
        missing.append("no *_d3d11.log")
    if log["summary"] is None:
        missing.append("no step F detection summary line")
    work = [m.group(0) for m in WORK_RE.finditer(text)]
    pos = [m.group(0) for m in POS_RE.finditer(text)]
    if not work:
        missing.append("no 'step F work per frame' line")
    if not pos:
        missing.append("no 'step F first cross position' line")
    rows = []
    if verify_path is None:
        missing.append("no verify.csv")
    else:
        with open(verify_path, newline="") as f:
            rows = list(csv.DictReader(f))
        if not rows:
            missing.append("verify.csv has no rows")
        else:
            gone = [c for c in ("frame",) + COLUMNS if c not in rows[0]]
            if gone:
                missing.append("verify.csv lacks " + ", ".join(gone))
    return {"run": run, "missing": missing, "rows": rows, "summary": log["summary"],
            "crosses": [{k: c[k] for k in CROSS_KEYS} for c in log["crosses"]],
            "work": work[-1] if work else None, "position": pos[-1] if pos else None}


def compare(a, b):
    """Differences between the AFR run a and the logical run b (empty list = PASS)."""
    diffs = []
    ra, rb = a["rows"], b["rows"]
    if len(ra) != len(rb):
        diffs.append(f"frames: AFR {len(ra)}, logical {len(rb)}")
    for i, (x, y) in enumerate(zip(ra, rb)):
        if x["frame"] != y["frame"]:
            diffs.append(f"row {i}: frame {x['frame']} vs {y['frame']} (the CSVs are not aligned)")
            return diffs
    for col in COLUMNS:
        bad = [x["frame"] for x, y in zip(ra, rb) if x[col] != y[col]]
        if bad:
            diffs.append(f"{col}: {len(bad)} frame(s) differ, first {', '.join(bad[:5])}")
    sa, sb = a["summary"], b["summary"]
    for k in SUMMARY_KEYS:
        va, vb = sa[k], sb[k]
        same = abs(va - vb) <= 1e-6 * max(1.0, abs(va)) if isinstance(va, float) else va == vb
        if not same:
            diffs.append(f"summary {k}: AFR {va}, logical {vb}")
    if a["crosses"] != b["crosses"]:
        diffs.append(f"crossing resources differ: AFR {len(a['crosses'])} line(s), logical {len(b['crosses'])}"
                     + (f"; first AFR {a['crosses'][0]}" if a["crosses"] else "")
                     + (f"; first logical {b['crosses'][0]}" if b["crosses"] else ""))
    for k in ("work", "position"):
        if a[k] != b[k]:
            diffs.append(f"{k} line: AFR '{a[k]}', logical '{b[k]}'")
    return diffs


def main(argv):
    args = [x for x in argv[1:] if x != "--json"]
    if len(args) != 2:
        print(__doc__.strip().splitlines()[-2])
        return 2
    a, b = load(args[0]), load(args[1])
    missing = [f"AFR: {m}" for m in a["missing"]] + [f"logical: {m}" for m in b["missing"]]
    diffs = [] if missing else compare(a, b)
    verdict = "NO DATA" if missing else ("FAIL" if diffs else "PASS")
    if "--json" in argv:
        print(json.dumps({"verdict": verdict, "missing": missing, "diffs": diffs,
                          "frames": len(a["rows"]), "afr": args[0], "logical": args[1]}, indent=1))
    else:
        print(f"stepf-compare: {verdict} ({len(a['rows'])} frames; AFR {args[0]} vs logical {args[1]})")
        for m in missing + diffs:
            print(f"  - {m}")
        if verdict == "PASS":
            s = a["summary"]
            print(f"  same per-frame owners, cross counts and bytes, work and first cross positions; "
                  f"{s['resources']} resource(s) crossing in {s['frames_with']} of {s['frames']} frames")
    return {"PASS": 0, "FAIL": 1, "NO DATA": 2}[verdict]


if __name__ == "__main__":
    sys.exit(main(sys.argv))
