#!/usr/bin/env python3
"""Open2GPU: p1b_report.py 'pacer' mode on synthetic run folders (CPU only).

Builds run folders the way the bench runner and afrtest lay them out, with
made-up numbers, and checks the verdict and exit code:
  good data -> PASS (0); one hash differs -> C0 FAIL (1); a tick run off the
  grid -> T1 FAIL (1); tick throughput 5% under ema -> T4 FAIL (1); a cost
  group missing -> INCOMPLETE (2); one present woken 4 ms late -> T2 FAIL
  with the runt counted as after a late wake-up; tick runs shown mostly for 2
  ticks and sometimes 1 -> T2 PASS (a 1-tick frame is not a runt); the advisory
  line names refresh / N and never says it is applied.
Then the pre-registered claims (claim-pacer, claim-split; docs/acceptance-criteria.md) on
synthetic pairs: supported at every cost; one pair against -> not supported at that cost
(sign test); an invalid pair dropped and listed, a replacement pair used, never more than
2; repeats after the first 5 valid pairs never read; a guard rail failing; the opposite
claim reported; config mismatch; the split claims.
Usage: tools/afrtest/test_report.py   SPDX-License-Identifier: MIT
"""
import json
import os
import random
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPORT = os.path.join(HERE, "p1b_report.py")


def mk(run, pacer, fps, low, cv, hz=165.0, frames=300, grid=True, hashes=False, bad_hash_at=None, seed=1,
       late_at=None, ticks=None):
    rng = random.Random(seed)
    os.makedirs(os.path.join(run, "app"), exist_ok=True)
    with open(os.path.join(run, "summary.json"), "w") as f:
        json.dump({"avg_fps": fps, "fps_1pct_low": low, "interval_cv": cv, "runts": 1 if late_at is not None else 0}, f)
    cfg = {"pacer": pacer, "tick_hz": str(hz) if pacer == "tick" else "null",
           "tick_div": "1" if pacer == "tick" else "null", "warmup": "30"}
    with open(os.path.join(run, "app", "summary.json"), "w") as f:
        json.dump({"config": cfg, "latency_ms_p50": 18.0, "latency_ms_p99": 20.0}, f)
    per, t = 1e9 / hz, 1e9
    with open(os.path.join(run, "app", "frames-detail.csv"), "w") as d, open(os.path.join(run, "app", "frames.csv"), "w") as c:
        d.write("frame,present_ns,gpu,hash,share0,cost_ns,sleep_late_ns\n")
        c.write("frame,present_ns,gpu\n")
        for i in range(frames):
            if pacer == "tick" and ticks:
                t += per * ticks[i % len(ticks)]
            elif pacer == "tick":
                t += per * (1 if fps >= hz * 0.98 else rng.choice([1, 1, 2]))
                if not grid:
                    t += rng.uniform(0.6e6, 2.5e6)
            else:
                t += 1e9 / fps
            h = f"{(i * 2654435761) & 0xffffffff:016x}" if hashes else "0"
            if bad_hash_at is not None and i == bad_hash_at:
                h = "deadbeefdeadbeef"
            late = 4_000_000 if late_at is not None and i == late_at else 0  # woke 4 ms after its tick
            d.write(f"{i},{int(t) + late},{i % 2},{h},0.4,6000000,{late}\n")
            c.write(f"{i},{int(t) + late},{i % 2}\n")


def build(root, *, bad_hash=False, off_grid=False, slow_tick=False, drop_24=False, late_wake=False, two_tick=False):
    mk(f"{root}/check/check-gpu1", "off", 80, 70, 0.02, hashes=True)
    mk(f"{root}/check/check-afr-2-3-tick", "tick", 130, 82, 0.3, hashes=True, bad_hash_at=150 if bad_hash else None)
    for r in (1, 2, 3):
        for c, fe, le in (("6ms", 290, 270), ("12ms", 135, 121), ("24ms", 68, 63)):
            if drop_24 and c == "24ms":
                continue
            ft = min(165, fe) * (0.95 if slow_tick and c != "6ms" else 1.0)
            mk(f"{root}/repeat/{c}-afr-2-3-tick-r{r}", "tick", ft, min(165, le) * 0.7, 0.3,
               grid=not (off_grid and c == "12ms" and r == 1), seed=r,
               late_at=200 if late_wake and c == "6ms" and r == 2 else None,
               ticks=[2, 2, 1, 2, 2, 2] if two_tick and c == "12ms" else None)
            mk(f"{root}/repeat/{c}-afr-2-3-ema-r{r}", "ema", fe, le, 0.024)


def report(root):
    p = subprocess.run([sys.executable, REPORT, "pacer", root], capture_output=True, text=True)
    return p.returncode, p.stdout


cases = [
    ("good data", {}, 0, ["| C0 |", "PASS", "Verdict: PASS"]),
    ("one hash differs", {"bad_hash": True}, 1, ["| C0 | AFR tick hashes = GPU1 alone | FAIL", "1 differ (first 150)"]),
    ("tick run off the grid", {"off_grid": True}, 1, ["| T1 | tick intervals on the grid | FAIL"]),
    ("tick 5% slower than ema", {"slow_tick": True}, 1, ["| T4 | 12ms tick throughput | FAIL", "-5.0%"]),
    ("24 ms runs missing", {"drop_24": True}, 2, ["MISSING", "24ms: tick 0 / ema 0", "Verdict: INCOMPLETE"]),
    ("one late wake-up in a tick run", {"late_wake": True}, 1,
     ["| T2 | tick runts (shown < 1 tick - 0.5 ms) | FAIL | 1 in 9 tick runs (1 right after a late wake-up of the "
      "present thread, 0 other; bench runts < 0.5 x median, for the record: 1)",
      "| T1 | tick intervals on the grid | PASS"]),
    ("tick shows frames for 2 ticks, sometimes 1", {"two_tick": True}, 0,
     ["| T2 | tick runts (shown < 1 tick - 0.5 ms) | PASS | 0 in 9 tick runs", "Verdict: PASS"]),
]
fails = 0
for name, kw, want_rc, needles in cases:
    root = tempfile.mkdtemp(prefix="o2g-report-")
    try:
        build(root, **kw)
        rc, out = report(root)
        missing = [n for n in needles if n not in out]
        ok = rc == want_rc and not missing
        if name == "good data":
            adv = [l for l in out.splitlines() if l.startswith("- 12ms: stream avg")]
            ok = ok and adv and "refresh / 2 = 82.5 Hz" in adv[0] and "never applied" in out
        print(f"{'ok  ' if ok else 'FAIL'} {name}: rc {rc} (want {want_rc})" + (f", missing {missing}" if missing else ""))
        fails += not ok
    finally:
        shutil.rmtree(root)


# ----------------------------------------------------------------- pre-registered claims
CLAIM_COSTS = {"6ms": (291, 900), "12ms": (584, 600), "24ms": (1169, 300)}  # steps, frames (the series' fixed settings)


def mkc(run, pacer, split, fps, low, cv, lat99, ticks=None, jitter=0.0, seed=1, frames=None, hz=165.0, guard=0,
        exit_code=0, inflight=2, steps=None, detail=True, meta=None):
    """One run of a claim series: bench summary numbers as given, frames.csv on the tick grid
    (ticks = the pattern of whole ticks between frames) or free-running at fps with +-jitter, and
    frames-detail.csv with every frame submitted lat99 ms before it is shown."""
    rng = random.Random(seed)
    cost = os.path.basename(run).split("-")[0]
    steps_d, frames_d = CLAIM_COSTS.get(cost, (100, 300))
    frames = frames if frames is not None else frames_d
    steps = steps if steps is not None else steps_d
    os.makedirs(os.path.join(run, "app"), exist_ok=True)
    with open(os.path.join(run, "summary.json"), "w") as f:
        json.dump({"avg_fps": fps, "fps_1pct_low": low, "interval_cv": cv, "runts": 0, "frames": frames,
                   "frames_per_gpu": {"0": frames // 2, "1": frames - frames // 2},
                   **({"run": {"exit_code": exit_code}} if exit_code is not None else {})}, f)
    tick = pacer == "tick"
    cfg = {"pacer": pacer, "tick_hz": str(hz) if tick else "null", "tick_div": "1" if tick else "null",
           "warmup": "30", "frames": str(frames), "mode": "afr", "split": split, "gpu_list": "gpu0,gpu1",
           "inflight": inflight, "steps": steps, "hash_every": "0", "ramp_s": "1.500000", "transport": "link-syncfd",
           "resolution": "2560x1440"}
    with open(os.path.join(run, "app", "summary.json"), "w") as f:
        json.dump({"config": cfg, "latency_ms_p50": lat99 - 2, "latency_ms_p99": lat99}, f)
    if guard is not None:
        with open(os.path.join(run, "guard.rc"), "w") as f:
            f.write(f"guard rc={guard}\n")
    with open(os.path.join(run, "run-meta.json"), "w") as f:  # the bench's record: --no-nvml (GPU_SAMPLING=none)
        json.dump(meta if meta is not None else {"gpu_data": "sysfs", "gpu1_interval_ms": 0, "exit_code": exit_code}, f)
    per = 1e9 / hz
    t = per * 1000
    with open(os.path.join(run, "app", "frames.csv"), "w") as c, open(os.path.join(run, "app", "frames-detail.csv"), "w") as dc:
        c.write("frame,present_ns,gpu\n")
        dc.write("frame,present_ns,gpu,submit_ns\n")
        for i in range(30):  # warmup frames: in the detail log only
            dc.write(f"{i},{i},0,0\n")
        for i in range(frames):
            t += per * ticks[i % len(ticks)] if ticks else 1e9 / fps * (1 + rng.uniform(-jitter, jitter))
            c.write(f"{30 + i},{int(round(t))},{i % 2}\n")
            if detail and not (detail == "short" and i == frames - 1):
                dc.write(f"{30 + i},{int(round(t))},{i % 2},{int(round(t - lat99 * 1e6))}\n")


# per cost: tick pattern (whole ticks) and fps, and the ema arm's free-running fps
PACER_COSTS = {"6ms": ([1], 165.0, 150.0), "12ms": ([2], 82.5, 82.0), "24ms": ([4], 41.25, 41.0)}


def build_pacer_claims(root, repeats=5, against=None, guard=None, rail_fail=None, opposite=False, mismatch=None,
                       late_bad=False):
    for cost, (ticks, ftick, fema) in PACER_COSTS.items():
        for r in range(1, repeats + 1):
            tk = [1, 3] if (against == (cost, r) or opposite or (late_bad and r > 5)) else ticks
            if opposite:
                tk = [x * ticks[0] for x in (1, 3)]
            mkc(f"{root}/repeat/{cost}-afr-2-3-tick-r{r}", "tick", "1:1" if mismatch == (cost, r) else "2:3",
                ftick, ftick * 0.9, 0.0, 30.0 if rail_fail == cost else 20.0, ticks=tk, seed=r,
                guard=(guard or {}).get((cost, r), 0))
            if opposite:  # ema exactly on the grid (2 ticks... as steady as it gets): the opposite claim holds
                mkc(f"{root}/repeat/{cost}-afr-2-3-ema-r{r}", "ema", "2:3", ftick, ftick * 0.9, 0.0, 20.0,
                    ticks=ticks, seed=100 + r)
            else:
                mkc(f"{root}/repeat/{cost}-afr-2-3-ema-r{r}", "ema", "2:3", fema, fema * 0.7, 0.2, 20.0,
                    jitter=0.3, seed=100 + r)


def build_split_claims(root, repeats=5, slower_at=None):
    for cost, (ticks, ftick, _) in PACER_COSTS.items():
        for r in range(1, repeats + 1):
            base = 100.0 / int(cost[:-2]) * 6
            fb = base * (0.95 if slower_at == cost else 1.06)
            mkc(f"{root}/split/{cost}-afr-1-1-r{r}", "tick", "1:1", base, base * 0.7, 0.10, 20.0, ticks=ticks, seed=r)
            mkc(f"{root}/split/{cost}-afr-2-3-r{r}", "tick", "2:3", fb, base * 0.7 * (0.95 if slower_at == cost else 1.08),
                0.10, 20.0, ticks=ticks, seed=r)


def claims(mode, root):
    p = subprocess.run([sys.executable, REPORT, mode, root], capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


P1 = "P1 tick is smoother (display interval CV)"
P2 = "P2 tick has better 1% lows (display)"
claim_cases = [
    ("claims: tick better at every cost", "claim-pacer", build_pacer_claims, {}, 0,
     [f"Claim {P1}: SUPPORTED at every cost", f"Claim {P2}: SUPPORTED at every cost",
      "5/5 pairs favour it, sign test p=0.031", "| 6ms | rail: tick at its tick rate | HOLDS",
      "| 12ms | rail: avg fps | HOLDS", "| 24ms | rail: runts | HOLDS | B 0, A 0", "Verdict: COMPLETE"], ["OPPOSITE"]),
    ("claims: one pair against at 12 ms", "claim-pacer", build_pacer_claims, {"against": ("12ms", 3)}, 0,
     [f"| 12ms | {P1} | NOT SUPPORTED |", "4/5 pairs favour it, sign test p=0.188",
      f"Claim {P1}: supported at 6ms, 24ms only (state with those costs)"], []),
    ("claims: an invalid pair, no replacement", "claim-pacer", build_pacer_claims, {"guard": {("12ms", 2): 2}}, 2,
     ["- 12ms r2: pair dropped (guard rc=2)", "| - | missing | INCOMPLETE | 12ms: 4 valid pairs (need 5)",
      "Verdict: INCOMPLETE"], ["Verdict: COMPLETE"]),
    ("claims: an invalid pair, replaced by repeat 6", "claim-pacer", build_pacer_claims,
     {"guard": {("12ms", 2): 2}, "repeats": 6}, 0,
     ["- 12ms r2: pair dropped (guard rc=2)", f"Claim {P1}: SUPPORTED at every cost", "Verdict: COMPLETE"], ["INCOMPLETE"]),
    ("claims: never more than 2 replacements", "claim-pacer", build_pacer_claims,
     {"guard": {("12ms", 1): 2, ("12ms", 2): 3, ("12ms", 3): 2}, "repeats": 8}, 2,
     ["- 12ms r3: pair dropped (guard rc=2)", "- 12ms: repeat 8 ignored (only 2 replacement pairs allowed)",
      "12ms: 4 valid pairs (need 5)"], []),
    ("claims: repeats after the first 5 valid pairs are never read", "claim-pacer", build_pacer_claims,
     {"repeats": 7, "late_bad": True}, 0, [f"Claim {P1}: SUPPORTED at every cost", "5/5 pairs favour it"], ["6/7", "r6"]),
    ("claims: a guard rail fails at 24 ms", "claim-pacer", build_pacer_claims, {"rail_fail": "24ms"}, 0,
     ["| 24ms | rail: latency p99 ms | FAILS | median difference +10.00 (need <= +6.06)",
      f"| 24ms | {P1} | NOT SUPPORTED |", "; a guard rail failed",
      f"Claim {P1}: supported at 6ms, 12ms only"], []),
    ("claims: the opposite holds", "claim-pacer", build_pacer_claims, {"opposite": True}, 0,
     [f"| 12ms | OPPOSITE of {P1} | SUPPORTED |", f"Claim {P1}: NOT SUPPORTED (do not state it)"], []),
    ("claims: a config mismatch drops the pair", "claim-pacer", build_pacer_claims,
     {"mismatch": ("6ms", 4), "repeats": 6}, 0, ["- 6ms r4: pair dropped (config split=1:1 (want 2:3))"], []),
    ("claims: split 2:3 better at every cost", "claim-split", build_split_claims, {}, 0,
     ["Claim S1 2:3 is faster (avg fps): SUPPORTED at every cost", "Claim S2 2:3 has better 1% lows: SUPPORTED at every cost",
      "| 12ms | rail: interval CV | HOLDS | median ratio 1.000", "Verdict: COMPLETE"], ["OPPOSITE"]),
    ("claims: split 2:3 slower at 24 ms", "claim-split", build_split_claims, {"slower_at": "24ms"}, 0,
     ["| 24ms | S1 2:3 is faster (avg fps) | NOT SUPPORTED |", "| 24ms | OPPOSITE of S1 2:3 is faster (avg fps) | SUPPORTED |",
      "Claim S1 2:3 is faster (avg fps): supported at 6ms, 12ms only"], []),
]
for name, mode, fn, kw, want_rc, needles, absent in claim_cases:
    root = tempfile.mkdtemp(prefix="o2g-claims-")
    try:
        fn(root, **kw)
        rc, out = claims(mode, root)
        missing = [n for n in needles if n not in out]
        present = [n for n in absent if n in out]
        ok = rc == want_rc and not missing and not present
        print(f"{'ok  ' if ok else 'FAIL'} {name}: rc {rc} (want {want_rc})" + (f", missing {missing}" if missing else "")
              + (f", should not say {present}" if present else ""))
        if not ok:
            print(out)
        fails += not ok
    finally:
        shutil.rmtree(root)
# --verdict: the one PREREG-1 verdict for a series folder; fails closed on anything it cannot judge


def with_extra(fn, extra):
    def build(root, **kw):
        fn(root, **kw)
        extra(root)
    return build


def stray_run(root):
    mkc(f"{root}/repeat/12ms-afr-2-3-tick-extra", "tick", "2:3", 82.5, 70.0, 0.0, 20.0, ticks=[2])


def other_cost(root):
    mkc(f"{root}/repeat/3ms-afr-2-3-tick-r1", "tick", "2:3", 165.0, 150.0, 0.0, 20.0, ticks=[1])


def broken_frames(root):
    with open(f"{root}/repeat/24ms-afr-2-3-ema-r3/app/frames.csv", "w") as f:
        f.write("frame,present_ns,gpu\n1,x,0\n")


def simulated(root):
    open(f"{root}/repeat/6ms-afr-2-3-ema-r2/SIMULATED", "w").close()


def no_summary(root):
    os.unlink(f"{root}/repeat/12ms-afr-2-3-ema-r4/summary.json")


def sim_transport(root):  # a run that is not marked simulated but names o2g_simrun's model link
    patch_json(f"{root}/split/12ms-afr-2-3-r3/app/summary.json", lambda d: d["config"].update(transport="simulated"))


def patch_json(path, fn):
    with open(path) as f:
        d = json.load(f)
    fn(d)
    with open(path, "w") as f:
        json.dump(d, f)


def set_cfg(rel, **kv):
    return lambda root: patch_json(f"{root}/{rel}/app/summary.json", lambda d: d["config"].update(kv))


def no_exit_code(root):
    patch_json(f"{root}/repeat/12ms-afr-2-3-ema-r2/summary.json", lambda d: d.pop("run"))


def gpu1_vm_marker(run_rel):  # the runner's mark: GPU1_IN_VM appeared while this run went
    def f(root):
        with open(f"{root}/{run_rel}/GPU1_IN_VM", "w") as fh:
            fh.write("GPU1_IN_VM appeared during this run\n")
    return f


def noise_marker(run_rel, text="[  812.4] nvidia-modeset: ERROR: GPU:0: Flip event timeout on head 0\n"):
    # the guard's file (amendment 3): NVIDIA display-engine flip-timeout lines from the run's kernel log
    def f(root):
        with open(f"{root}/{run_rel}/guard.noise", "w") as fh:
            fh.write(text)
    return f


def patch_meta(run_rel, **kv):  # change (None = remove) keys of the bench's run-meta.json
    def f(root):
        p = f"{root}/{run_rel}/run-meta.json"
        d = json.load(open(p))
        for k, v in kv.items():
            if v is None:
                d.pop(k, None)
            else:
                d[k] = v
        with open(p, "w") as fh:
            json.dump(d, fh)
    return f


def remove_meta(run_rel):
    def f(root):
        os.unlink(f"{root}/{run_rel}/run-meta.json")
    return f


def broken_meta(run_rel):
    def f(root):
        with open(f"{root}/{run_rel}/run-meta.json", "w") as fh:
            fh.write("{not json")
    return f


def summary_latency_ignored(root):  # summaries claim a huge latency for tick; the raw frames say 20 ms
    for r in range(1, 6):
        patch_json(f"{root}/repeat/24ms-afr-2-3-tick-r{r}/app/summary.json", lambda d: d.update(latency_ms_p99=99.0))


def detail_short(root):
    p = f"{root}/repeat/6ms-afr-2-3-tick-r1/app/frames-detail.csv"
    with open(p) as f:
        lines = f.readlines()
    with open(p, "w") as f:
        f.writelines(lines[:-1])


def tick_hz_first_run(root):  # the first tick run of 24 ms at 144 Hz: invalid; the display rate stays 165 Hz
    set_cfg("repeat/24ms-afr-2-3-tick-r1", tick_hz="144.0")(root)


def no_guard_rc(root):
    os.unlink(f"{root}/repeat/12ms-afr-2-3-ema-r2/guard.rc")


def bad_guard_rc(root):
    with open(f"{root}/repeat/6ms-afr-2-3-tick-r3/guard.rc", "w") as f:
        f.write("guard rc=\n")


def app_exit(code, rel="repeat/12ms-afr-2-3-tick-r4"):
    return lambda root: patch_json(f"{root}/{rel}/app/summary.json", lambda d: d.update(run={"exit_code": code}))


def bench_exit_missing_app_ok(root):
    patch_json(f"{root}/repeat/12ms-afr-2-3-ema-r2/summary.json", lambda d: d.pop("run"))
    app_exit(0, "repeat/12ms-afr-2-3-ema-r2")(root)


def edit_csv(rel, name, fn):
    def go(root):
        p = f"{root}/{rel}/app/{name}"
        with open(p) as f:
            lines = f.readlines()
        with open(p, "w") as f:
            f.writelines(fn(lines))
    return go


def submit_after_present(lines):  # counted frame 100: submitted 1 ms after it was shown
    out = []
    for ln in lines:
        c = ln.rstrip("\n").split(",")
        if c[0] == "130":
            c[3] = str(int(c[1]) + 1_000_000)
        out.append(",".join(c) + "\n")
    return out


def submit_equals_present(lines):  # counted frame 100: latency exactly 0
    out = []
    for ln in lines:
        c = ln.rstrip("\n").split(",")
        if c[0] == "130":
            c[3] = c[1]
        out.append(",".join(c) + "\n")
    return out


def split_pacers_differ(root):
    set_cfg("split/12ms-afr-1-1-r3", pacer="ema", tick_hz="null", tick_div="null")(root)


def both(root, **kw):
    build_pacer_claims(root)
    build_split_claims(root)


VERDICT_OK = "Verdict: CLAIMS SUPPORTED"
verdict_cases = [  # name, builder, kwargs, extra args, want rc, needles, absent
    ("verdict: tick claims hold at every cost", build_pacer_claims, {}, [], 0,
     ["Criteria: PREREG-1, fingerprint ", VERDICT_OK + " (PREREG-1, pacer series) - P1 at every cost; P2 at every cost"], []),
    ("verdict: split claims hold at every cost", build_split_claims, {}, [], 0,
     [VERDICT_OK + " (PREREG-1, split series) - S1 at every cost; S2 at every cost"], []),
    ("verdict: one claim only at some costs", build_pacer_claims, {"against": ("12ms", 3)}, [], 1,
     ["Verdict: NOT ALL CLAIMS SUPPORTED (PREREG-1, pacer series) - P1 at 6ms, 24ms only"], [VERDICT_OK]),
    ("verdict: the opposite is named", build_pacer_claims, {"opposite": True}, [], 1,
     ["P1 not supported", "the OPPOSITE holds for P1"], [VERDICT_OK]),
    ("verdict: split slower at 24 ms", build_split_claims, {"slower_at": "24ms"}, [], 1,
     ["S1 at 6ms, 12ms only", "the OPPOSITE holds for S1"], [VERDICT_OK]),
    ("verdict: an invalid pair, no replacement", build_pacer_claims, {"guard": {("12ms", 2): 2}}, [], 2,
     ["Verdict: NO VERDICT (PREREG-1, pacer series) - not enough valid pairs (12ms: 4 valid pairs (need 5))"], [VERDICT_OK]),
    ("verdict: an invalid pair, replaced", build_pacer_claims, {"guard": {("12ms", 2): 2}, "repeats": 6}, [], 0,
     ["- 12ms r2: pair dropped (guard rc=2)", VERDICT_OK], []),
    ("verdict: a run without summary is a missing pair", with_extra(build_pacer_claims, no_summary), {}, [], 2,
     ["12ms r4: no pair (ema missing)", "Verdict: NO VERDICT"], [VERDICT_OK]),
    ("verdict: a stray run folder in the series", with_extra(build_pacer_claims, stray_run), {}, [], 2,
     ["repeat/12ms-afr-2-3-tick-extra: not a run of the pacer series", "Verdict: NO VERDICT"], [VERDICT_OK]),
    ("verdict: a cost that is not pre-registered", with_extra(build_pacer_claims, other_cost), {}, [], 2,
     ["repeat/3ms-afr-2-3-tick-r1: cost 3ms is not pre-registered", "Verdict: NO VERDICT"], [VERDICT_OK]),
    ("verdict: two series in one folder", both, {}, [], 2,
     ["Verdict: NO VERDICT (PREREG-1) - more than one claim series in one folder (pacer, split)"], [VERDICT_OK]),
    ("verdict: an empty folder", lambda root: None, {}, [], 2, ["Verdict: NO VERDICT (PREREG-1) - no claim series"], [VERDICT_OK]),
    ("verdict: a broken frame log in a used pair", with_extra(build_pacer_claims, broken_frames), {}, [], 2,
     ["broken input"], [VERDICT_OK]),
    # the four definitions decided before any GPU data (docs/acceptance-criteria.md, Definitions)
    ("verdict: a missing exit code makes the run invalid", with_extra(build_pacer_claims, no_exit_code), {}, [], 2,
     ["- 12ms r2: pair dropped (exit code not recorded)", "Verdict: NO VERDICT"], [VERDICT_OK]),
    ("verdict: strict config, 3 frames in flight", with_extra(build_pacer_claims, set_cfg("repeat/6ms-afr-2-3-ema-r1", inflight=3)),
     {}, [], 2, ["- 6ms r1: pair dropped (config inflight=3 (the series fixes 2))"], [VERDICT_OK]),
    ("verdict: strict config, the cost's steps", with_extra(build_pacer_claims, set_cfg("repeat/24ms-afr-2-3-tick-r5", steps=1000)),
     {}, [], 2, ["- 24ms r5: pair dropped (config steps=1000 (the series fixes 1169))"], [VERDICT_OK]),
    ("verdict: strict config, the cost's frames", with_extra(build_pacer_claims, set_cfg("repeat/12ms-afr-2-3-ema-r1", frames="300")),
     {}, [], 2, ["- 12ms r1: pair dropped (config frames=300 (the series fixes 600))"], [VERDICT_OK]),
    ("verdict: strict config, one GPU listed", with_extra(build_pacer_claims, set_cfg("repeat/12ms-afr-2-3-ema-r1", gpu_list="gpu1")),
     {}, [], 2, ["- 12ms r1: pair dropped (config gpu_list=gpu1 (the series fixes gpu0,gpu1))"], [VERDICT_OK]),
    ("verdict: strict config, tick at 144 Hz", with_extra(build_pacer_claims, set_cfg("repeat/12ms-afr-2-3-tick-r4", tick_hz="144.0")),
     {}, [], 2, ["- 12ms r4: pair dropped (tick rate 144.0 (the series fixes 165 Hz))"], [VERDICT_OK]),
    ("verdict: strict config, split arms with different pacers", with_extra(build_split_claims, split_pacers_differ), {}, [], 2,
     ["- 12ms r3: pair dropped (config pacer=ema (want tick))"], [VERDICT_OK]),
    ("verdict: latency p99 from the raw frames, not the summary", with_extra(build_pacer_claims, summary_latency_ignored), {}, [], 0,
     ["| 24ms | rail: latency p99 ms | HOLDS | median difference +0.00", VERDICT_OK], []),
    ("verdict: a counted frame without a detail row", with_extra(build_pacer_claims, detail_short), {}, [], 2,
     ["latency is never taken from a summary"], [VERDICT_OK]),
    # amendment 2 (a review for loopholes): L1 to L4
    ("verdict: the display rate is the pre-registered 165 Hz, never the first run's", with_extra(build_pacer_claims, tick_hz_first_run),
     {"repeats": 6}, [], 0, ["- 24ms r1: pair dropped (tick rate 144.0 (the series fixes 165 Hz))",
                             "| 24ms | rail: latency p99 ms | HOLDS | median difference +0.00 (need <= +6.06)", VERDICT_OK], []),
    ("verdict: a missing guard.rc makes the run invalid", with_extra(build_pacer_claims, no_guard_rc), {}, [], 2,
     ["- 12ms r2: pair dropped (guard.rc missing or unreadable)", "Verdict: NO VERDICT"], [VERDICT_OK]),
    # amendment 2, GPU1 rules: a run during which GPU1 was in a VM, or GPU1 polled by NVML, is invalid
    ("verdict: a run marked GPU1_IN_VM is invalid", with_extra(build_pacer_claims, gpu1_vm_marker("repeat/12ms-afr-2-3-tick-r2")),
     {}, [], 2, ["- 12ms r2: pair dropped (GPU1 was in a VM (GPU1_IN_VM))", "Verdict: NO VERDICT"], [VERDICT_OK]),
    ("verdict: a GPU1_IN_VM run, replaced by a planned sixth pair",
     with_extra(build_pacer_claims, gpu1_vm_marker("repeat/6ms-afr-2-3-ema-r4")), {"repeats": 6}, [], 0,
     ["- 6ms r4: pair dropped (GPU1 was in a VM (GPU1_IN_VM))", VERDICT_OK], []),
    # amendment 3: a run with guard.noise (NVIDIA flip-timeout lines in its kernel log) is INVALID-noise:
    # excluded like any invalid run (uses up a replacement pair), and counted in the report and the verdict
    ("verdict: a guard.noise run is INVALID-noise", with_extra(build_pacer_claims, noise_marker("repeat/12ms-afr-2-3-tick-r2")),
     {}, [], 2, ["- 12ms r2: pair dropped (INVALID-noise: NVIDIA flip-timeout lines in the kernel log (guard.noise))",
                 "Runs excluded as NVIDIA flip-timeout noise (guard.noise, amendment 3): 1 (12ms-afr-2-3-tick-r2)", "not enough valid pairs (12ms: 4 valid pairs (need 5)); INVALID-noise runs: 1"],
     [VERDICT_OK]),
    ("verdict: an INVALID-noise run, replaced by a planned sixth pair",
     with_extra(build_split_claims, noise_marker("split/24ms-afr-1-1-r3")), {"repeats": 6}, [], 0,
     ["- 24ms r3: pair dropped (INVALID-noise: NVIDIA flip-timeout lines in the kernel log (guard.noise))", "Runs excluded as NVIDIA flip-timeout noise (guard.noise, amendment 3): 1 (24ms-afr-1-1-r3)",
      VERDICT_OK + " (PREREG-1, split series) - S1 at every cost; S2 at every cost; INVALID-noise runs: 1"], []),
    ("verdict: an empty guard.noise still makes the run INVALID-noise",
     with_extra(build_pacer_claims, noise_marker("repeat/6ms-afr-2-3-ema-r5", "")), {}, [], 2,
     ["- 6ms r5: pair dropped (INVALID-noise: NVIDIA flip-timeout lines in the kernel log (guard.noise))"], [VERDICT_OK]),
    ("verdict: noise in a pair after the fifth valid pair is never read", with_extra(build_pacer_claims, noise_marker("repeat/24ms-afr-2-3-tick-r6")),
     {"repeats": 6}, [], 0, ["Runs excluded as NVIDIA flip-timeout noise (guard.noise, amendment 3): 0", "; INVALID-noise runs: 0"], ["pair dropped", "24ms-afr-2-3-tick-r6"]),
    ("verdict: noise in a pair that replaces a dropped pair is counted", with_extra(with_extra(build_pacer_claims,
     noise_marker("repeat/24ms-afr-2-3-tick-r2")), noise_marker("repeat/24ms-afr-2-3-ema-r6")),
     {"repeats": 7}, [], 0, ["Runs excluded as NVIDIA flip-timeout noise (guard.noise, amendment 3): 2 (24ms-afr-2-3-tick-r2, 24ms-afr-2-3-ema-r6)", "- 24ms r6: pair dropped (INVALID-noise", "; INVALID-noise runs: 2"], ["24ms r7: pair dropped"]),
    ("verdict: noise in both runs of two pairs", with_extra(with_extra(with_extra(build_pacer_claims,
     noise_marker("repeat/12ms-afr-2-3-tick-r1")), noise_marker("repeat/12ms-afr-2-3-ema-r1")), noise_marker("repeat/6ms-afr-2-3-ema-r2")),
     {"repeats": 7}, [], 0, ["Runs excluded as NVIDIA flip-timeout noise (guard.noise, amendment 3): 3 (6ms-afr-2-3-ema-r2, 12ms-afr-2-3-ema-r1, 12ms-afr-2-3-tick-r1)", VERDICT_OK, "; INVALID-noise runs: 3"], []),
    ("verdict: a clean series counts no noise", build_split_claims, {}, [], 0,
     ["Runs excluded as NVIDIA flip-timeout noise (guard.noise, amendment 3): 0\n", "; INVALID-noise runs: 0"], ["INVALID-noise: NVIDIA", "Runs excluded as NVIDIA flip-timeout noise (guard.noise, amendment 3): 0 ("]),
    ("verdict: run-meta gpu1_in_vm \"false\" (a string) is not false", with_extra(build_split_claims,
     patch_meta("split/24ms-afr-1-1-r1", gpu1_in_vm="false")), {}, [], 2, ["- 24ms r1: pair dropped (GPU1 was in a VM"], [VERDICT_OK]),
    ("verdict: run-meta gpu1_in_vm 0 is not false (fail closed)", with_extra(build_pacer_claims,
     patch_meta("repeat/6ms-afr-2-3-tick-r1", gpu1_in_vm=0)), {}, [], 2, ["- 6ms r1: pair dropped (GPU1 was in a VM"], [VERDICT_OK]),
    ("verdict: run-meta gpu1_in_vm false keeps the run", with_extra(build_split_claims,
     patch_meta("split/24ms-afr-1-1-r1", gpu1_in_vm=False)), {}, [], 0, [VERDICT_OK], ["GPU1 was in a VM"]),
    ("verdict: GPU1 polled by NVML (5 s) makes the run invalid", with_extra(build_pacer_claims,
     patch_meta("repeat/24ms-afr-2-3-ema-r3", gpu1_interval_ms=5000)), {}, [], 2,
     ["- 24ms r3: pair dropped (GPU1 polled by NVML or not recorded (gpu1_interval_ms=5000))"], [VERDICT_OK]),
    ("verdict: GPU1 polling not recorded makes the run invalid", with_extra(build_split_claims,
     patch_meta("split/12ms-afr-2-3-r2", gpu1_interval_ms=None)), {}, [], 2,
     ["- 12ms r2: pair dropped (GPU1 polled by NVML or not recorded (gpu1_interval_ms=None))"], [VERDICT_OK]),
    ("verdict: gpu1_interval_ms \"0\" (a string) is not 0", with_extra(build_pacer_claims,
     patch_meta("repeat/12ms-afr-2-3-tick-r4", gpu1_interval_ms="0")), {}, [], 2,
     ["- 12ms r4: pair dropped (GPU1 polled by NVML or not recorded"], [VERDICT_OK]),
    ("verdict: gpu1_interval_ms false is not 0", with_extra(build_pacer_claims,
     patch_meta("repeat/12ms-afr-2-3-tick-r4", gpu1_interval_ms=False)), {}, [], 2,
     ["- 12ms r4: pair dropped (GPU1 polled by NVML or not recorded"], [VERDICT_OK]),
    ("verdict: a missing run-meta.json makes the run invalid", with_extra(build_pacer_claims,
     remove_meta("repeat/6ms-afr-2-3-ema-r5")), {}, [], 2,
     ["- 6ms r5: pair dropped (run-meta.json missing or unreadable (GPU1 polling not recorded))"], [VERDICT_OK]),
    ("verdict: a broken run-meta.json makes the run invalid", with_extra(build_split_claims,
     broken_meta("split/6ms-afr-1-1-r2")), {}, [], 2,
     ["- 6ms r2: pair dropped (run-meta.json missing or unreadable"], [VERDICT_OK]),
    ("verdict: transport 'simulated' in a real run is invalid", with_extra(build_split_claims, sim_transport), {}, [], 2,
     ["- 12ms r3: pair dropped (config transport=simulated (the series fixes link-*))"], [VERDICT_OK]),
    ("verdict: an unreadable guard.rc makes the run invalid", with_extra(build_pacer_claims, bad_guard_rc), {}, [], 2,
     ["- 6ms r3: pair dropped (guard.rc missing or unreadable)"], [VERDICT_OK]),
    ("verdict: bench exit 0 but app exit 137", with_extra(build_pacer_claims, app_exit(137)), {}, [], 2,
     ["- 12ms r4: pair dropped (exit code 137 (app))"], [VERDICT_OK]),
    ("verdict: app exit 0 recorded with bench exit 0", with_extra(build_pacer_claims, app_exit(0)), {}, [], 0, [VERDICT_OK], []),
    ("verdict: bench exit code missing, app exit 0", with_extra(build_pacer_claims, bench_exit_missing_app_ok), {}, [], 0,
     [VERDICT_OK], ["dropped"]),
    ("verdict: strict config, a hashed run", with_extra(build_pacer_claims, set_cfg("repeat/12ms-afr-2-3-ema-r3", hash_every="1")),
     {}, [], 2, ["- 12ms r3: pair dropped (config hash_every=1 (the series fixes 0))"], [VERDICT_OK]),
    ("verdict: strict config, warmup", with_extra(build_pacer_claims, set_cfg("repeat/6ms-afr-2-3-tick-r2", warmup="60")),
     {}, [], 2, ["- 6ms r2: pair dropped (config warmup=60 (the series fixes 30))"], [VERDICT_OK]),
    ("verdict: strict config, no ramp", with_extra(build_pacer_claims, set_cfg("repeat/24ms-afr-2-3-ema-r4", ramp_s="0.000000")),
     {}, [], 2, ["- 24ms r4: pair dropped (config ramp_s=0.000000 (the series fixes 1.5))"], [VERDICT_OK]),
    ("verdict: strict config, CPU transport", with_extra(build_pacer_claims, set_cfg("repeat/12ms-afr-2-3-tick-r5", transport="cpu-memcpy")),
     {}, [], 2, ["- 12ms r5: pair dropped (config transport=cpu-memcpy (the series fixes link-*))"], [VERDICT_OK]),
    ("verdict: a pair whose arms use different link sync", with_extra(build_pacer_claims,
                                                                       set_cfg("repeat/12ms-afr-2-3-ema-r1", transport="link-cpuwait")),
     {}, [], 2, ["- 12ms r1: pair dropped (config transport differs between the arms (link-cpuwait vs link-syncfd))"], [VERDICT_OK]),
    ("verdict: a pair that differs in another config key", with_extra(build_pacer_claims,
                                                                       set_cfg("repeat/6ms-afr-2-3-tick-r5", resolution="1920x1080")),
     {}, [], 2, ["- 6ms r5: pair dropped (config resolution differs between the arms (2560x1440 vs 1920x1080))"], [VERDICT_OK]),
    ("verdict: split series on ema in both arms (the shared pacer is pinned)", with_extra(build_split_claims, lambda root: [
        set_cfg(f"split/24ms-afr-{a}-r2", pacer="ema", tick_hz="null", tick_div="null")(root) for a in ("1-1", "2-3")]),
     {}, [], 2, ["- 24ms r2: pair dropped (config pacer=ema (want tick))"], [VERDICT_OK]),
    ("verdict: a counted frame shown before its submit", with_extra(build_pacer_claims, edit_csv(
        "repeat/12ms-afr-2-3-tick-r2", "frames-detail.csv", submit_after_present)), {}, [], 2,
     ["shown at or before their submit (first 130)", "broken input, no verdict"], [VERDICT_OK]),
    ("verdict: a counted frame with a latency of exactly 0", with_extra(build_pacer_claims, edit_csv(
        "repeat/24ms-afr-2-3-ema-r5", "frames-detail.csv", submit_equals_present)), {}, [], 2,
     ["shown at or before their submit (first 130)", "broken input, no verdict"], [VERDICT_OK]),
    ("verdict: a counted frame twice in frames.csv", with_extra(build_pacer_claims, edit_csv(
        "repeat/24ms-afr-2-3-ema-r3", "frames.csv", lambda ls: ls[:50] + [ls[49]] + ls[50:])), {}, [], 2,
     ["a frame number appears twice", "broken input, no verdict"], [VERDICT_OK]),
    ("verdict: a frame twice in frames-detail.csv", with_extra(build_pacer_claims, edit_csv(
        "repeat/6ms-afr-2-3-ema-r1", "frames-detail.csv", lambda ls: ls[:80] + [ls[79]] + ls[80:])), {}, [], 2,
     ["appears twice in frames-detail.csv", "broken input, no verdict"], [VERDICT_OK]),
    ("verdict: simulated input is refused", with_extra(build_pacer_claims, simulated), {}, [], 7,
     ["Verdict: REFUSED - simulated input"], [VERDICT_OK]),
    ("verdict: simulated with --allow-simulated is never a verdict", with_extra(build_pacer_claims, simulated), {},
     ["--allow-simulated"], 8, ["Rules on SIMULATED input (not a verdict): CLAIMS SUPPORTED",
                                "Verdict: SIMULATED (rules computed: CLAIMS SUPPORTED; NOT an acceptance"],
     ["\nVerdict: CLAIMS SUPPORTED"]),
]
for name, fn, kw, extra, want_rc, needles, absent in verdict_cases:
    root = tempfile.mkdtemp(prefix="o2g-verdict-")
    try:
        fn(root, **kw)
        p = subprocess.run([sys.executable, REPORT, "--verdict", root, *extra], capture_output=True, text=True)
        rc, out = p.returncode, p.stdout + p.stderr
        missing = [n for n in needles if n not in out]
        present = [n for n in absent if n in out]
        ok = rc == want_rc and not missing and not present
        print(f"{'ok  ' if ok else 'FAIL'} {name}: rc {rc} (want {want_rc})" + (f", missing {missing}" if missing else "")
              + (f", should not say {present}" if present else ""))
        if not ok:
            print(out)
        fails += not ok
    finally:
        shutil.rmtree(root)
for name, args, want_rc in (("verdict: a folder that does not exist", ["--verdict", "/nonexistent/o2g-verdict"], 2),
                            ("verdict: a file, not a folder", ["--verdict", REPORT], 2),
                            ("verdict: no folder given", ["--verdict"], 64)):
    p = subprocess.run([sys.executable, REPORT, *args], capture_output=True, text=True)
    ok = p.returncode == want_rc and (want_rc == 64 or "Verdict: NO VERDICT" in p.stdout)
    print(f"{'ok  ' if ok else 'FAIL'} {name}: rc {p.returncode} (want {want_rc})")
    fails += not ok
sys.path.insert(0, HERE)
import p1b_report  # noqa: E402
# the display 1% low takes the slowest ceil(1%) of the intervals: 900 frames = 899 intervals -> 9, not 8
fd = tempfile.mkdtemp(prefix="o2g-low1-")
try:
    os.makedirs(os.path.join(fd, "app"))
    per = 1e9 / 165.0
    gaps = [3] * 8 + [2] + [1] * 890  # 899 intervals in ticks
    t, rows = per * 1000, []
    for i in range(900):
        rows.append(f"{i},{int(t) + 1000},{i % 2}\n")
        if i < 899:
            t += per * gaps[i]
    with open(os.path.join(fd, "app", "frames.csv"), "w") as f:
        f.write("frame,present_ns,gpu\n" + "".join(rows))
    cv, low = p1b_report.display_stats(fd, 165.0)
    want = 1000.0 / ((8 * 3 + 2) / 9 * per / 1e6)
    ok = abs(low - want) < 1e-6
    print(f"{'ok  ' if ok else 'FAIL'} display 1% low over ceil(1%) = 9 of 899 intervals: {low:.3f} fps (want {want:.3f})")
    fails += not ok
finally:
    shutil.rmtree(fd)
sp = [p1b_report.sign_p(k, 5) for k in range(6)]
ok = abs(sp[5] - 1 / 32) < 1e-12 and abs(sp[4] - 6 / 32) < 1e-12 and sp[0] == 1.0
print(f"{'ok  ' if ok else 'FAIL'} sign test: P(X>=k), n=5: {[round(x, 4) for x in sp]} (5/5 is the only result with p <= 0.05)")
fails += not ok
# the FIFO display model: frames presented twice as fast as the display each wait for the next refresh
fd = tempfile.mkdtemp(prefix="o2g-display-")
try:
    os.makedirs(os.path.join(fd, "app"))
    per = 1e9 / 165.0
    with open(os.path.join(fd, "app", "frames.csv"), "w") as f:
        f.write("frame,present_ns,gpu\n" + "".join(f"{i},{int(per * (1000 + i * 0.5) + 1000)},{i % 2}\n" for i in range(200)))
    cv, low = p1b_report.display_stats(fd, 165.0)
    ok = cv < 1e-9 and abs(low - 165.0) < 1e-6
    print(f"{'ok  ' if ok else 'FAIL'} display model: 2 frames per refresh are shown one per refresh (cv {cv:.4f}, 1% low {low:.1f})")
    fails += not ok
finally:
    shutil.rmtree(fd)
n = len(cases) + len(claim_cases) + len(verdict_cases) + 3 + 3
print(f"report test: {n - fails} passed, {fails} failed")
sys.exit(1 if fails else 0)
