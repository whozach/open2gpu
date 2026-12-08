#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""CPU-only test that the single-GPU runner (tools/afrtest/run_single_gpu.sh) of a repo checkout plans exactly the runs that the single-GPU report (single_report.py, runbook v7/v8 G3-G5) reads.
Nothing runs: the runner is started with --dry-run (it prints every command and environment and starts nothing: no slot, no guard, no afrtest) in a temporary folder with stand-in tools.
For every cost (6, 12, 24 ms) and stage (g3, g5, c0) the planned afrtest command of every run must be: --gpu gpu0 --pacer off --steps <cost> --frames 2000 (c0: 300 and --hash-every 1) --warmup 60
--inflight 2 --ramp-s 1.5, no other afrtest flag; arm A and arm B differ in OPEN2GPU_AFR=1 (arm B only) and nothing else; GPU_SAMPLING=none; the layer path is set in both arms; the number of runs
(g3 10, g5 20 in ABBA order, c0 2) and the guard calls (GUARD_NVML=0) match. A moved environment (GPU_SAMPLING=5, GUARD_NVML=1, O2G_PACER=ema, OPEN2GPU_AFR=1 in the runner's environment) must be refused.
usage: test_single_runner_pins.py      (the repo is this checkout)   exit 0 = all pins hold, 1 = a mismatch (listed), 2 = could not run."""
import os, re, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))


class S:      # the series' fixed settings (runbook G3-G5; single_report.py)
    COSTS = {"6ms": 291, "12ms": 584, "24ms": 1169}
    CFG_TIMING = {"frames": 2000, "warmup": 60, "inflight": 2, "ramp_s": 1.5, "hash_every": 0}
    CFG_HASH = dict(CFG_TIMING, frames=300)

ALLOWED = {"gpu", "pacer", "steps", "frames", "warmup", "inflight", "ramp-s", "hash-every", "out"}
RUNS = {"g3": 10, "g5": 20, "c0": 2}


def parse_flags(cmdline):
    toks = cmdline.split()
    d, i = {}, 0
    while i < len(toks):
        if toks[i].startswith("--"):
            if i + 1 < len(toks) and not toks[i + 1].startswith("--"):
                d[toks[i][2:]] = toks[i + 1]
                i += 2
                continue
            d[toks[i][2:]] = True
        i += 1
    return d


def plan(repo, tmp, cost, stage, env_extra=None, tag=""):
    t = os.path.join(tmp, "testing" + tag)
    os.makedirs(os.path.join(t, "tools"), exist_ok=True)
    for n in ("single-gpu-refuse.sh", "gpu-guard.sh", "gpu-slot.sh", "idle-flag.sh"):
        p = os.path.join(t, "tools", n)
        with open(p, "w") as f:
            f.write("#!/bin/sh\nexit 0\n")
        os.chmod(p, 0o755)
    boot = os.path.join(t, "boot_id.fake")
    with open(boot, "w") as f:
        f.write("00000000-0000-4000-8000-00000000a11a\n")
    with open(os.path.join(t, "GPU1_TOUCH_OK"), "w") as f:
        f.write("boot_id=00000000-0000-4000-8000-00000000a11a\n")
    env = {"PATH": os.environ["PATH"], "HOME": os.environ.get("HOME", "/"), "O2G_TESTING": t, "O2G_SLOT_OWNER": "gauge", "O2G_LAYER_PATH": os.path.join(tmp, "layer"), "O2G_PRERUN": "true",
           "O2G_AFRTEST": "/bin/true", "O2G_STOP_FILE": os.path.join(t, "GPU_STOP"), "O2G_BOOT_ID_FILE": boot}
    env.update(env_extra or {})
    out = os.path.join(tmp, f"out-{cost}-{stage}{tag}")
    r = subprocess.run(["bash", os.path.join(repo, "tools", "afrtest", "run_single_gpu.sh"), "--cost", cost, "--stage", stage, "--out", out, "--dry-run"], capture_output=True, text=True, env=env, timeout=120, cwd=repo)
    return r


def runs_of(text):
    """[(run label, arm, env dict, afrtest flags dict, guard env list)] from the dry-run text"""
    res, cur = [], None
    for l in text.splitlines():
        m = re.match(r"--- (\S+) \(arm ([ab])\)", l)
        if m:
            cur = {"label": m.group(1), "arm": m.group(2), "env": {}, "flags": None, "guard": []}
            res.append(cur)
            continue
        if cur is None or not l.startswith("  env "):
            continue
        body = l[6:]
        e = {}
        toks = body.split()
        k = 0
        while k < len(toks) and re.match(r"^[A-Z0-9_]+=", toks[k]):
            a, b = toks[k].split("=", 1)
            e[a] = b
            k += 1
        rest = " ".join(toks[k:])
        if "gpu-guard.sh" in rest:
            cur["guard"].append(e)
        elif "single-gpu-refuse.sh" in rest:
            continue
        elif "--gpu" in rest:
            cur["env"] = e
            cur["flags"] = parse_flags(rest.split(">")[0])
    return res


def why(cost, stage, runs):
    w = []
    want_n = RUNS[stage]
    if len(runs) != want_n:
        w.append(f"{len(runs)} runs planned (the analyser expects {want_n})")
    steps = S.COSTS[cost]
    cfg = S.CFG_HASH if stage == "c0" else S.CFG_TIMING
    for r in runs:
        f = r["flags"]
        if f is None:
            w.append(f"{r['label']}: no afrtest command planned")
            continue
        extra = sorted(set(f) - ALLOWED)
        if extra:
            w.append(f"{r['label']}: unlisted afrtest flag(s) {', '.join('--' + x for x in extra)}")
        if f.get("gpu") != "gpu0":
            w.append(f"{r['label']}: --gpu {f.get('gpu')} (want gpu0)")
        if f.get("pacer") != "off":
            w.append(f"{r['label']}: --pacer {f.get('pacer')} (want off)")
        for flag, key in (("steps", None), ("frames", "frames"), ("warmup", "warmup"), ("inflight", "inflight"), ("ramp-s", "ramp_s")):
            want = steps if key is None else cfg[key]
            try:
                ok = float(f.get(flag, "x")) == float(want)
            except ValueError:
                ok = False
            if not ok:
                w.append(f"{r['label']}: --{flag} {f.get(flag)} (want {want})")
        he = f.get("hash-every", "0")
        if str(he) != str(cfg["hash_every"] if stage != "c0" else 1):
            w.append(f"{r['label']}: --hash-every {he} (want {1 if stage == 'c0' else 0})")
        e = r["env"]
        if e.get("GPU_SAMPLING") != "none":
            w.append(f"{r['label']}: GPU_SAMPLING {e.get('GPU_SAMPLING')} (want none)")
        want_afr = "1" if r["arm"] == "b" else None
        if e.get("OPEN2GPU_AFR") != want_afr:
            w.append(f"{r['label']}: OPEN2GPU_AFR {e.get('OPEN2GPU_AFR')} (arm {r['arm']}: want {want_afr})")
        if not e.get("VK_ADD_IMPLICIT_LAYER_PATH"):
            w.append(f"{r['label']}: the layer path is not set (it must be, in both arms)")
        if not r["guard"] or any(g.get("GUARD_NVML") != "0" for g in r["guard"]):
            w.append(f"{r['label']}: a guard call without GUARD_NVML=0")
        want_kind = "correctness" if stage == "c0" else "perf"
        if e.get("RUN_KIND") != want_kind:
            w.append(f"{r['label']}: RUN_KIND {e.get('RUN_KIND')} (want {want_kind})")
    # arm A and arm B differ in OPEN2GPU_AFR only
    a = [r for r in runs if r["arm"] == "a" and r["flags"]]
    b = [r for r in runs if r["arm"] == "b" and r["flags"]]
    if a and b:
        fa = {k: v for k, v in a[0]["flags"].items() if k != "out"}
        for r in a + b:
            if {k: v for k, v in r["flags"].items() if k != "out"} != fa:
                w.append(f"{r['label']}: its afrtest flags differ from the other runs' (arm A and B must differ in the environment only)")
                break
        ea = {k: v for k, v in a[0]["env"].items() if k != "OPEN2GPU_AFR"}
        for r in b:
            if {k: v for k, v in r["env"].items() if k != "OPEN2GPU_AFR"} != ea:
                w.append(f"{r['label']}: environment differs from arm A beyond OPEN2GPU_AFR")
                break
    if stage == "g5" and len(runs) == 20:
        order = "".join(r["arm"] for r in runs)
        want = "".join(("ab" if i % 2 == 0 else "ba") for i in range(10))
        if order != want:
            w.append(f"ABBA order {order} (want {want})")
    return w


def main(argv):
    if argv and argv[0] in ("-h", "--help"):
        print(__doc__)
        return 2
    repo = ROOT
    if not os.path.isfile(os.path.join(repo, "tools", "afrtest", "run_single_gpu.sh")):
        print("no run_single_gpu.sh in", repo)
        return 2
    tmp = tempfile.mkdtemp(prefix="gauge-sgpins-")
    bad = 0
    lines = ["| cost | stage | runs planned | result |", "|---|---|---|---|"]
    try:
        for cost in S.COSTS:
            for stage in ("g3", "g5", "c0"):
                r = plan(repo, tmp, cost, stage)
                if r.returncode != 0 or "WOULD REFUSE" in r.stdout:
                    lines.append(f"| {cost} | {stage} | - | dry run refused or failed (exit {r.returncode}): {(r.stdout + r.stderr).strip()[-200:]} |")
                    bad += 1
                    continue
                runs = runs_of(r.stdout)
                w = why(cost, stage, runs)
                lines.append(f"| {cost} | {stage} | {len(runs)} | {'; '.join(w[:4]) + (' ...' if len(w) > 4 else '') if w else 'ok'} |")
                bad += bool(w)
        # the runner's own refusals of a moved environment (the dry run reports 'WOULD REFUSE' or exits 2)
        for env in ({"GPU_SAMPLING": "5"}, {"GUARD_NVML": "1"}, {"O2G_PACER": "ema"}, {"OPEN2GPU_AFR": "1"}, {"VK_INSTANCE_LAYERS": "x"}, {"O2G_GPU0_PCI": "0000:07:00.0"}):
            r = plan(repo, tmp, "12ms", "g5", env, tag="-env")
            refused = r.returncode != 0 or "WOULD REFUSE" in r.stdout
            lines.append(f"| 12ms | g5 env {env} | - | {'REFUSED' if refused else 'NOT refused: the moved environment is planned'} |")
            bad += not refused
        print("\n".join(lines))
        print(f"\nmismatches: {bad}")
        return 1 if bad else 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
