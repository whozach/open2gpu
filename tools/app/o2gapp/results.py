# SPDX-License-Identifier: MIT
"""Results page: read one test series folder and the analyser's report on it. Files only, nothing started.

A series is what the single-GPU runner writes: <series>/<cost>/<stage>/<run>, for example 12ms/g3/r01
(G3 baseline), 12ms/g5/r01-a (G5 pair, arm A or B) or 12ms/c0/r01-a (correctness). The page also opens
one stage folder (g3) or one run folder (a folder with run-meta.json).

Per run it shows what the run's own files say (run-meta.json, guard.*.rc, guard.vm_running, guard.invalid,
app/summary.json) and the problems anyone can see in them. That is a first look, not a verdict: whether a
run counts, and whether a claim passes, is decided by the analyser, whose output the page reads as it is:
  - <name>-single-report.md + <name>-numbers.tsv (the independent check), and
  - <name>-report.txt + numbers.tsv (the runner's own report);
in the analyser output folder the user picks, else in the series folder. When both numbers files are
there, the first 19 columns must be equal; the page says whether they are.

SIMULATED: a file named SIMULATED in the series, a cost, stage, run or its app/ folder, or "simulated":
true in run-meta.json or in app/summary.json's config, marks the series as a rehearsal: never evidence.

Files are read only if they are regular files (no links) under a size cap; text is cut and control
characters are removed. At most MAX_RUNS runs are read.
"""
import json
import os
import re
import stat
from pathlib import Path

from . import fileio
from .strings import t

MAX_BYTES = 256 * 1024          # one metadata or report file
MAX_RUNS = 400
COST_RX = re.compile(r"^\d+(?:\.\d+)?ms$")
RUN_RX = re.compile(r"^r(\d+)(?:-([ab]))?$")
STAGES = ("g3", "g5", "c0")
STAGE_TITLES = {"g3": "res.stage_g3", "g5": "res.stage_g5", "c0": "res.stage_c0"}
# the second card during a run, as run-meta.json records it (gpu1_present gpu1_state; runbook v8): one tag per series
GPU1_TAGS = {"yes idle-unpolled": "res.gpu1_pair", "no vm-only-vfio": "res.gpu1_vm"}


def words():
    """The page's labels in one place (strings.py res.*): the test's name and the stage titles."""
    return {"test": t("res.test_name"), "runner": t("res.runner_name"),
            **{k: t(v) for k, v in STAGE_TITLES.items()}}
PERF_STAGES = ("g3", "g5")
PERF_FRAMES = 2000             # the fixed command's counted frames (single-GPU runbook)
# (who, report file name ends with, numbers file: "-numbers.tsv" after the report's prefix, or a fixed name)
REPORTS = (("check", "-single-report.md", "-numbers.tsv"),
           ("runner", "-report.txt", "numbers.tsv"))
REPORT_TITLES = {"check": "res.report_check", "runner": "res.report_runner"}
CTRL_RX = re.compile(r"[\x00-\x08\x0b-\x1f\x7f‪-‮⁦-⁩]")


def _read(path, limit=MAX_BYTES):
    """Text of a regular file (not a link) up to `limit` bytes, else None."""
    try:
        st = os.lstat(path)
    except fileio.PROBE_ERRORS:
        return None
    if not stat.S_ISREG(st.st_mode) or st.st_size > limit:
        return None
    try:
        with open(path, "rb") as f:
            return f.read(limit).decode("utf-8", "replace")
    except OSError:
        return None


def _clean(s, n=300):
    s = CTRL_RX.sub("", str(s)).strip()
    return s if len(s) <= n else s[:n - 1] + "…"


def _json(path):
    s = _read(path)
    if s is None:
        return None
    try:
        v = json.loads(s)
    except (ValueError, RecursionError):
        return None
    return v if isinstance(v, dict) else None


def _rc(path):
    """'guard rc=0' or '0' -> 0; missing or unreadable -> None."""
    s = _read(path, 4096)
    if s is None:
        return None
    m = re.findall(r"-?\d+", s)
    return int(m[-1]) if m else None


def _word(path):
    s = _read(path, 4096)
    return None if s is None else _clean(s.strip().splitlines()[0] if s.strip() else "", 40)


def _isdir(p):
    try:
        return stat.S_ISDIR(os.lstat(p).st_mode)
    except fileio.PROBE_ERRORS:
        return False


def _is_simulated_marker(d):
    return _read(Path(d) / "SIMULATED", 4096) is not None


def _num(v):
    return v if isinstance(v, (int, float)) and not isinstance(v, bool) and v == v else None


def read_run(d, stage=""):
    """One run folder: {name, arm, stage, kind, exit_code, guard_pre, guard_post, vm, vm_post, invalid, frames,
    avg_fps, p50_ms, p99_ms, low1_fps, simulated, problems: [str], state: ok|problem}."""
    d = Path(d)
    m = RUN_RX.match(d.name)
    meta = _json(d / "run-meta.json")
    summ = _json(d / "app" / "summary.json")
    cfg = (summ or {}).get("config") if isinstance((summ or {}).get("config"), dict) else {}
    stage = stage or str((meta or {}).get("stage") or "")
    kind = str((meta or {}).get("kind") or ("perf" if stage in PERF_STAGES else ""))
    r = {
        "name": d.name, "arm": (m.group(2) or "") if m else str((meta or {}).get("arm") or ""), "stage": stage,
        "kind": kind,
        "exit_code": _num((meta or {}).get("exit_code")),
        "guard_pre": _rc(d / "guard.pre.rc"), "guard_post": _rc(d / "guard.post.rc"),
        "vm": _word(d / "guard.vm_running"), "vm_post": _word(d / "guard.vm_running.post"),
        "invalid": "",
        "gpu1": " ".join(_clean((meta or {}).get(k) if (meta or {}).get(k) is not None else "-", 30)
                         for k in ("gpu1_present", "gpu1_state")) if meta is not None else "",
        "frames": _num((summ or {}).get("frames")),
        "avg_fps": _num((summ or {}).get("avg_fps")), "p50_ms": _num((summ or {}).get("p50_ms")),
        "p99_ms": _num((summ or {}).get("p99_ms")), "low1_fps": _num((summ or {}).get("fps_1pct_low")),
        "simulated": bool(_is_simulated_marker(d) or _is_simulated_marker(d / "app")
                          or (meta or {}).get("simulated") is True or cfg.get("simulated") is True),
    }
    inv = _read(d / "guard.invalid", 4096)
    if inv is not None:
        r["invalid"] = _clean(inv.strip().splitlines()[0] if inv.strip() else t("res.invalid_empty"), 160)
    p = []
    if meta is None:
        p.append(t("res.no_meta"))
    elif r["exit_code"] is None:
        p.append(t("res.no_exit"))
    elif r["exit_code"] != 0:
        p.append(t("res.exit", code=r["exit_code"]))
    if r["guard_pre"] is None:
        p.append(t("res.no_guard_pre"))
    elif r["guard_pre"] != 0:
        p.append(t("res.guard_pre", rc=r["guard_pre"]))
    if r["guard_post"] is None:
        p.append(t("res.no_guard_post"))
    elif r["guard_post"] not in (0, 2):
        p.append(t("res.guard_post", rc=r["guard_post"]))
    if r["invalid"]:
        p.append(t("res.invalid", why=r["invalid"]))
    if r["vm"] is None:
        p.append(t("res.no_vm"))
    elif kind == "perf" and (r["vm"] != "no" or (r["vm_post"] not in (None, "no"))):
        p.append(t("res.vm_perf", pre=r["vm"], post=r["vm_post"] or "-"))
    if summ is None:
        p.append(t("res.no_summary"))
    elif kind == "perf" and r["frames"] != PERF_FRAMES:
        p.append(t("res.frames", n=r["frames"] if r["frames"] is not None else "-", want=PERF_FRAMES))
    r["problems"] = p
    r["state"] = "problem" if p else "ok"
    return r


def _runs_in(stage_dir, stage, budget):
    """(runs read, runs left out by the cap)."""
    try:
        names = sorted(n for n in os.listdir(stage_dir) if RUN_RX.match(n) and _isdir(Path(stage_dir) / n))
    except fileio.PROBE_ERRORS:
        return [], 0
    keep = names[:max(0, budget)]
    return [read_run(Path(stage_dir) / n, stage) for n in keep], len(names) - len(keep)


def _stage(stage_dir, stage, budget):
    runs, left = _runs_in(stage_dir, stage, budget)
    return {"stage": stage, "title": t(STAGE_TITLES[stage]) if stage in STAGE_TITLES else stage, "runs": runs,
            "count": len(runs), "left_out": left, "problems": sum(1 for r in runs if r["problems"]),
            "simulated": _is_simulated_marker(stage_dir) or any(r["simulated"] for r in runs)}


def _numbers(path):
    """Positional first 19 columns (the runner's layout): cost metric d1..d10 d2 d9 spread_g3 spread_g5a n0 margin
    decision -> rows of {cost, metric, d2, d9, margin, n0, decision}, plus the raw 19-column tuples."""
    s = _read(path)
    if s is None:
        return None, None
    lines = [ln.split("\t") for ln in s.splitlines() if ln.strip()]
    if not lines or lines[0][:2] != ["cost", "metric"]:
        return None, None
    rows, raw = [], []
    for c in lines[1:]:
        if len(c) < 19:
            continue
        raw.append(tuple(c[:19]))
        rows.append({"cost": _clean(c[0], 12), "metric": _clean(c[1], 12), "d2": _clean(c[12], 16),
                     "d9": _clean(c[13], 16), "margin": _clean(c[17], 16), "n0": _clean(c[16], 12),
                     "decision": _clean(c[18], 60)})
    return rows, raw


def _names(d, suffix, avoid=""):
    """File names in `d` that end with `suffix` (and not with `avoid`), sorted; [] if unreadable."""
    try:
        return sorted(n for n in os.listdir(d) if n.endswith(suffix) and len(n) > len(suffix)
                      and not (avoid and n.endswith(avoid)))
    except fileio.PROBE_ERRORS:
        return []


def _report_files(d, text_suffix, numbers):
    """(report file name, numbers file name) of one kind in folder `d`; either may be ""."""
    texts = _names(d, text_suffix, avoid="-single-report.txt")
    text_name = texts[0] if texts else ""
    if numbers.startswith("-"):                       # <prefix>-numbers.tsv next to <prefix><text_suffix>
        if text_name:
            return text_name, text_name[:-len(text_suffix)] + numbers
        nums = _names(d, numbers)
        return "", nums[0] if nums else ""
    return text_name, numbers


def _report(dirs, who, text_suffix, numbers):
    for d in dirs:
        if not d:
            continue
        text_name, numbers_name = _report_files(d, text_suffix, numbers)
        txt = _read(Path(d) / text_name) if text_name else None
        rows, raw = _numbers(Path(d) / numbers_name) if numbers_name else (None, None)
        if txt is None and rows is None:
            continue
        lines = (txt or "").splitlines()
        verdict = next((_clean(ln) for ln in lines if ln.startswith("Verdict:")), "")
        costs = []
        for ln in lines:
            m = re.match(r"^(\d+(?:\.\d+)?ms(?: C0')?): (PASS|FAIL|INCONCLUSIVE|NO VERDICT|INCOMPLETE)\b(.*)$", ln)
            if m:
                costs.append({"cost": m.group(1), "result": m.group(2), "rest": _clean(m.group(3), 120)})
        return {"who": who, "title": t(REPORT_TITLES[who]), "folder": str(d), "text_file": text_name if txt is not None else "",
                "numbers_file": numbers_name if rows is not None else "", "verdict": verdict, "costs": costs,
                "numbers": rows or [], "_raw": raw or [],
                "simulated": "SIMULATED" in verdict or any("SIMULATED INPUT" in ln for ln in lines[:12])}
    return None


def _gpu1_line(runs):
    """{gpu1, gpu1_text, gpu1_state: ok|info|problem}: what the runs say about the second card. A series has one
    tag; a series without one (older runs) says so, and mixed or unknown tags are a problem (the runner never
    mixes them). The tag is what the runner recorded, not something the app read from the card."""
    tags = sorted({r["gpu1"] for r in runs if r.get("gpu1") and r["gpu1"] != "- -"})
    untagged = sum(1 for r in runs if not r.get("gpu1") or r["gpu1"] == "- -")
    if not tags:
        return {"gpu1": "", "gpu1_text": t("res.gpu1_none") if runs else "", "gpu1_state": "info"}
    if len(tags) > 1 or untagged:
        return {"gpu1": "mixed", "gpu1_text": t("res.gpu1_mixed", tags=", ".join(tags + (["-"] if untagged else []))),
                "gpu1_state": "problem"}
    if tags[0] not in GPU1_TAGS:
        return {"gpu1": tags[0], "gpu1_text": t("res.gpu1_unknown", tag=tags[0]), "gpu1_state": "problem"}
    return {"gpu1": tags[0], "gpu1_text": t(GPU1_TAGS[tags[0]]), "gpu1_state": "ok"}


def read_series(series, report_dir=""):
    """{ok, error, path, kind: series|stage|run, simulated, simulated_why, costs: [{cost, stages: [...]}], runs,
    problems, reports: [...], agree: None|True|False, truncated}."""
    out = {"ok": False, "error": "", "path": str(series or ""), "kind": "", "simulated": False, "simulated_why": "",
           "gpu1": "", "gpu1_text": "", "gpu1_state": "info",
           "costs": [], "runs": 0, "problems": 0, "reports": [], "agree": None, "truncated": False}
    p = Path(series) if series else None
    if p is None or not _isdir(p):
        out["error"] = t("res.no_folder", path=series or "-")
        return out
    budget = MAX_RUNS
    if fileio.exists(p / "run-meta.json") or fileio.exists(p / "app" / "summary.json"):
        r = read_run(p)
        st = {"stage": r["stage"], "title": t(STAGE_TITLES[r["stage"]]) if r["stage"] in STAGE_TITLES else t("res.stage_run"),
              "runs": [r], "count": 1, "problems": 1 if r["problems"] else 0, "simulated": r["simulated"]}
        out["kind"], out["costs"] = "run", [{"cost": "", "stages": [st]}]
    elif p.name in STAGES:
        out["kind"], out["costs"] = "stage", [{"cost": p.parent.name if COST_RX.match(p.parent.name) else "",
                                               "stages": [_stage(p, p.name, budget)]}]
    else:
        out["kind"] = "series"
        try:
            costs = sorted((n for n in os.listdir(p) if COST_RX.match(n) and _isdir(p / n)),
                           key=lambda n: float(n[:-2]))
        except fileio.PROBE_ERRORS:
            costs = []
        for c in costs:
            stages = []
            for sname in STAGES:
                if _isdir(p / c / sname):
                    st = _stage(p / c / sname, sname, budget)
                    budget -= st["count"]
                    st["simulated"] = st["simulated"] or _is_simulated_marker(p / c)
                    stages.append(st)
            if stages:
                out["costs"].append({"cost": c, "stages": stages})
        if not out["costs"]:
            out["error"] = t("res.no_runs")
    allst = [s for c in out["costs"] for s in c["stages"]]
    out["truncated"] = any(s.get("left_out") for s in allst)
    out["runs"] = sum(s["count"] for s in allst)
    out["problems"] = sum(s["problems"] for s in allst)
    out.update(_gpu1_line([r for s in allst for r in s["runs"]]))
    why = _read(p / "SIMULATED", 4096)
    out["simulated"] = why is not None or any(s["simulated"] for s in allst)
    if why is not None:
        out["simulated_why"] = _clean(why.strip().splitlines()[0] if why.strip() else "", 200)
    dirs = [report_dir, str(p)] if report_dir and Path(report_dir) != p else [str(p)]
    for who, txt, num in REPORTS:
        rep = _report(dirs, who, txt, num)
        if rep:
            out["reports"].append(rep)
    if any(r["simulated"] for r in out["reports"]):
        out["simulated"] = True
    raws = [r["_raw"] for r in out["reports"] if r["_raw"]]
    if len(raws) == 2:
        out["agree"] = raws[0] == raws[1]
    for r in out["reports"]:
        r.pop("_raw")
    if not out["error"] or out["reports"]:
        out["ok"] = not out["error"]
    return out
