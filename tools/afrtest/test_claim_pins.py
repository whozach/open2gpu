#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""CPU-only test: the two-GPU claim runners (run_pacer_compare.sh repeat, run_split_claim.sh) put every value that PREREG-1 amendment 2 pins into the afrtest command line, and refuse
(exit 2, before any run) when RAMP_S, TICK_HZ or O2G_PACER_DIV would move a pin; PACER / O2G_PACER_HZ in the environment cannot move the split runner's pins.
Nothing runs on a GPU: the runner scripts are started with a FAKE bench (records its command line, runs `afrtest ... --print-config`, which parses arguments and exits before any Vulkan
call), a fake guard and a stop file in a temporary folder. The real afrtest binary is used only for `--print-config` (pacer, tick_hz, tick_div as the runner's environment resolves them).
usage: test_claim_pins.py [--afrtest PATH] [--no-others]      (the repo is this checkout; the real afrtest is used only for --print-config when it is built, else the command line alone is read)
Exit 0 = every claim run of both runners carries every pin, 1 = a mismatch (listed with the script line), 2 = could not run."""
import json, os, re, shutil, subprocess, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pair_gate_fakes  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def num(x):
    try:
        return float(x)
    except (TypeError, ValueError):
        return None


class R:      # the pins of docs/acceptance-criteria.md (amendment 2), as the report's PREREG_RULES names them
    COSTS = {"6ms": {"steps": 291, "frames": 900}, "12ms": {"steps": 584, "frames": 600}, "24ms": {"steps": 1169, "frames": 300}}
    FIXED_EXTRA = {"hash_every": 0, "warmup": 30, "ramp_s": 1.5}
    ARM_KEYS = {"pacer": ("pacer", "tick_hz", "tick_div", "tick_phase"), "split": ("split",)}
    class P:
        num = staticmethod(num)

FAKE_BENCH = r'''#!/usr/bin/env python3
import json, os, subprocess, sys
a = sys.argv[1:]
if "--help" in a:
    print("usage: bench run [--no-nvml] [--gpu1-interval-ms MS] [--nvml-min-ms MS] [--no-guard] ...")
    sys.exit(0)
i = a.index("--")
cmd = a[i + 1:]
pc = subprocess.run(cmd + ["--print-config"], capture_output=True, text=True) if os.environ.get("PINS_AFRTEST_OK") == "1" else None
label = a[a.index("--label") + 1]
with open(os.environ["PINS_LOG"], "a") as f:
    f.write(json.dumps({"label": label, "cmd": cmd, "print_config": pc.stdout.strip() if pc else None, "pc_rc": pc.returncode if pc else None}) + "\n")
'''
FAKE_GUARD = "#!/bin/sh\nexit 0\n"


def parse(cmd):
    """afrtest command line -> {flag: value} with defaults of tools/afrtest/src/args.h that matter for the pins."""
    d = {"warmup": "60", "inflight": "3", "hash-every": "0", "transport": "link", "ramp-s": "0"}
    mode = None
    toks = cmd[1:]
    i = 0
    while i < len(toks):
        t = toks[i]
        if t.startswith("--"):
            if i + 1 < len(toks) and not toks[i + 1].startswith("--"):
                d[t[2:]] = toks[i + 1]
                i += 2
                continue
            d[t[2:]] = True
        i += 1
    return d


def effective(rec):
    d = parse(rec["cmd"])
    cfg = {"warmup": d["warmup"], "inflight": d["inflight"], "hash_every": d["hash-every"], "ramp_s": d["ramp-s"], "transport": "link-" + d["transport"] if d["transport"] == "link" else d["transport"],
           "steps": d.get("steps"), "frames": d.get("frames"), "gpu_list": d.get("gpus"), "split": d.get("split"), "mode": "afr" if "gpus" in d else "single"}
    pc = rec.get("print_config")
    if pc:
        kv = dict(zip(pc.split()[0::2], pc.split()[1::2]))
        cfg.update({"pacer": kv.get("pacer"), "tick_hz": kv.get("tick_hz"), "tick_div": kv.get("tick_div"), "tick_phase": kv.get("tick_phase"),
                    "unshown": kv.get("unshown"), "latest_ready": kv.get("latest_ready"), "fixed_start": kv.get("fixed_start"), "trace_submit": kv.get("trace_submit")})
    else:
        cfg.update({"pacer": d.get("pacer"), "tick_hz": d.get("tick-hz"), "tick_div": d.get("tick-div", "1")})
    cfg["cmdflags"] = sorted({t[2:] for t in rec["cmd"][1:] if t.startswith("--")})
    return cfg


# every afrtest flag a claim run may carry: the series' own settings. Anything else (--unshown, --latest-ready, --fixed-start, --max-fps, --spin-us, --submit-thread, --trace-submit,
# --tick-phase, --snap, --headroom, --size, --target-ms, --vram-cap-mib, --validation, --dump-frame, --feed) changes how a run is paced or measured and the page does not list it:
# a runner that adds one is reported, never silently accepted. The same keys of afrtest --print-config must be at their defaults (0).
ALLOWED_FLAGS = {"gpus", "split", "pacer", "tick-hz", "tick-div", "inflight", "steps", "frames", "warmup", "ramp-s", "hash-every", "out", "transport", "link-sync"}
UNPINNED_DEFAULT_ZERO = ("unshown", "latest_ready", "fixed_start", "trace_submit")


def arm_of(label, kind):
    """(cost, arm) of a claim run label: pacer series arm = tick|ema, split series arm = 1-1|2-3; None for check/burn runs."""
    m = re.match(r"(\d+ms)-afr-(.+)-r(\d+)$", label)
    if not m or label.startswith(("check", "burn")):
        return None
    return m.group(1), (m.group(2).split("-")[-1] if kind == "pacer" else m.group(2))


def pins_why(cfg, cost, kind, arm):
    why = []
    extra = [f for f in cfg.get("cmdflags", []) if f not in ALLOWED_FLAGS]
    if extra:
        why.append("unlisted afrtest flag(s) " + ", ".join("--" + f for f in extra) + " (the page lists none of them)")
    for k in UNPINNED_DEFAULT_ZERO:
        v = cfg.get(k)
        if v is not None and str(v) not in ("0", "false"):
            why.append(f"{k} {v} (want the default 0: it changes the pacing and the page does not list it)")
    if cfg["mode"] != "afr" or cfg["gpu_list"] != "gpu0,gpu1":
        why.append(f"gpus {cfg['gpu_list']} mode {cfg['mode']} (want afr on gpu0,gpu1)")
    if R.P.num(cfg["inflight"]) != 2:
        why.append(f"inflight {cfg['inflight']} (want 2)")
    for k, v in R.FIXED_EXTRA.items():
        if R.P.num(cfg[k]) != v:
            why.append(f"{k} {cfg[k]} (want {v})")
    if not str(cfg["transport"]).startswith("link-"):
        why.append(f"transport {cfg['transport']} (want link-*)")
    st, fr = R.COSTS[cost]["steps"], R.COSTS[cost]["frames"]
    if R.P.num(cfg["steps"]) != st or R.P.num(cfg["frames"]) != fr:
        why.append(f"steps/frames {cfg['steps']}/{cfg['frames']} (want {st}/{fr})")
    want_split = arm.replace("-", ":") if kind == "split" else "2:3"      # the pacer series runs the 2:3 split, the split series the arm's own
    if cfg.get("split") != want_split:
        why.append(f"split {cfg.get('split')} (want {want_split})")
    want_pacer = "tick" if kind == "split" else arm
    if cfg["pacer"] != want_pacer:
        why.append(f"pacer {cfg['pacer']} (want {want_pacer}: {'both arms of the split series run tick' if kind == 'split' else 'the arm'})")
    if cfg["pacer"] == "tick" and (R.P.num(cfg["tick_hz"]) != 165.0 or R.P.num(cfg["tick_div"]) != 1.0):
        why.append(f"tick_hz {cfg['tick_hz']} tick_div {cfg['tick_div']} (want 165 / 1)")
    return why


_N = [0]


def run_runner(repo, script, tmp, env_extra, afrtest, break_gate=None, wait=240):
    _N[0] += 1
    tmp0 = tmp
    tmp = os.path.join(tmp0, f"call{_N[0]}")
    os.makedirs(tmp)
    log = os.path.join(tmp, script + ".log")
    out = os.path.join(tmp, "out-" + script)
    stopdir = os.path.join(tmp, "stop-" + script)
    os.makedirs(stopdir)
    bench, guard = os.path.join(tmp, "fake-bench"), os.path.join(tmp, "fake-guard")
    for p, t in ((bench, FAKE_BENCH), (guard, FAKE_GUARD)):
        with open(p, "w") as f:
            f.write(t)
        os.chmod(p, 0o755)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("O2G_", "PACER", "TICK_HZ", "RAMP_S", "GPU_SAMPLING"))}
    env.update(pair_gate_fakes.install(stopdir))  # the runners' two-GPU gate: stand-ins that allow (the pins are the point here; the gate cases below break one thing at a time)
    if break_gate:
        break_gate(stopdir, env)
    env.update(O2G_BENCH=bench, O2G_GUARD=guard, O2G_STOP_FILE=os.path.join(stopdir, "GPU_STOP"), O2G_AFRTEST=afrtest, PINS_LOG=log, PINS_AFRTEST_OK="1" if afrtest_ok(afrtest) else "0",
               IDLE_GAP="0", BENCH_IDLE_S="0", REPEATS="2", FIRST="1", PARTS="repeat", **env_extra)
    try:
        r = subprocess.run(["bash", os.path.join(repo, "tools", "afrtest", script), out], capture_output=True, text=True, env=env, timeout=wait, cwd=repo)
    except subprocess.TimeoutExpired as e:      # still running after `wait` s: it got past its gates (only the gate-only cases use a short wait)
        r = subprocess.CompletedProcess(e.args, 0, "", (e.stderr or b"").decode(errors="replace") if isinstance(e.stderr, bytes) else (e.stderr or ""))
    recs = []
    if os.path.exists(log):
        recs = [json.loads(x) for x in open(log).read().splitlines() if x.strip()]
    return recs, r


def afrtest_ok(p):
    try:
        r = subprocess.run([p, "--print-config"], capture_output=True, text=True, timeout=20)
        return r.returncode == 0 and r.stdout.startswith("pacer ")
    except (OSError, subprocess.SubprocessError):
        return False


def main(argv):
    repo = ROOT
    afr = os.path.expanduser(argv[argv.index("--afrtest") + 1]) if "--afrtest" in argv else os.path.join(ROOT, "build", "afrtest", "afrtest")
    if not os.path.isfile(os.path.join(repo, "tools", "afrtest", "run_pacer_compare.sh")):
        print("no runner scripts in", repo)
        return 2
    tmp = tempfile.mkdtemp(prefix="claim-pins-")
    bad = 0
    lines = ["| runner | run | arm | result |", "|---|---|---|---|"]
    try:
        if not os.path.isfile(afr):                      # no binary: a stub that only parses nothing; the pacer is then read from the command line alone
            afr = os.path.join(tmp, "afrtest-stub")
            with open(afr, "w") as f:
                f.write("#!/bin/sh\nexit 0\n")
            os.chmod(afr, 0o755)
        resolved = afrtest_ok(afr)
        for script, kind in (("run_pacer_compare.sh", "pacer"), ("run_split_claim.sh", "split")):
            recs, r = run_runner(repo, script, tmp, {}, afr)
            if not recs:
                print(f"{script}: no run recorded (rc {r.returncode}): {(r.stdout + r.stderr)[-400:]}")
                return 2
            seen = {}
            for rec in recs:
                m = re.match(r"(\d+ms)-afr-(.+)-r(\d+)$", rec["label"])
                if not m or rec["label"].startswith(("check", "burn")):
                    continue
                cost, armtxt, rep = m.group(1), m.group(2), m.group(3)
                arm = armtxt.split("-")[-1] if kind == "pacer" else armtxt
                cfg = effective(rec)
                why = pins_why(cfg, cost, kind, arm)
                seen[(cost, arm, rep)] = cfg
                lines.append(f"| {script} | {rec['label']} | {arm} | {'; '.join(why) if why else 'ok'} |")
                bad += bool(why)
            # a pair differs only in the arm's own keys
            for (cost, arm, rep), cfg in seen.items():
                other = next((v for (c, a, r_), v in seen.items() if c == cost and r_ == rep and a != arm), None)
                if other is None:
                    continue
                keys = R.ARM_KEYS[kind]
                diff = [k for k in sorted(set(cfg) | set(other)) if k not in keys and k != "cmdflags" and str(cfg.get(k)) != str(other.get(k))]
                if diff and arm == sorted([arm, next(a for (c, a, r_) in seen if c == cost and r_ == rep and a != arm)])[0]:
                    lines.append(f"| {script} | {cost} r{rep} | pair | keys differ beyond the arm's own: {diff} |")
                    bad += 1
        # the same runners with the environment a user might have set: a pin that moves must show (fail closed), a pin that does not move is a risk-free default
        for script, kind, env, refused in (("run_split_claim.sh", "split", {"PACER": "ema"}, False), ("run_pacer_compare.sh", "pacer", {"TICK_HZ": "144"}, True), ("run_pacer_compare.sh", "pacer", {"RAMP_S": "0.2"}, True),
                                           ("run_split_claim.sh", "split", {"RAMP_S": "0.2"}, True), ("run_split_claim.sh", "split", {"TICK_HZ": "144"}, True), ("run_split_claim.sh", "split", {"O2G_PACER_DIV": "2"}, True),
                                           ("run_pacer_compare.sh", "pacer", {"O2G_PACER_DIV": "2"}, True), ("run_split_claim.sh", "split", {"O2G_PACER_HZ": "144"}, False),
                                           ("run_split_claim.sh", "split", {"RAMP_S": "1.5.0"}, True), ("run_pacer_compare.sh", "pacer", {"RAMP_S": "1.50"}, True),
                                           ("run_split_claim.sh", "split", {"GPU_SAMPLING": "5"}, True), ("run_pacer_compare.sh", "pacer", {"GPU_SAMPLING": "1"}, True),
                                           ("run_split_claim.sh", "split", {"GPU_SAMPLING": "none", "RAMP_S": "1.5"}, False)):
            recs, r = run_runner(repo, script, tmp, env, afr)
            wrong = 0
            for rec in recs:
                m = re.match(r"(\d+ms)-afr-(.+)-r(\d+)$", rec["label"])
                if not m or rec["label"].startswith(("check", "burn")):
                    continue
                arm = m.group(2).split("-")[-1] if kind == "pacer" else m.group(2)
                if pins_why(effective(rec), m.group(1), kind, arm):
                    wrong += 1
            if refused != (not recs):
                bad += 1
                lines.append(f"| {script} | env {env} | - | WRONG: {'refused' if not recs else 'started'} (expected {'refusal' if refused else 'unchanged pins'}) |")
                continue
            if not refused and recs and any(pins_why(effective(x), arm_of(x["label"], kind)[0], kind, arm_of(x["label"], kind)[1]) for x in recs if arm_of(x["label"], kind)):
                bad += 1
                lines.append(f"| {script} | env {env} | - | WRONG: a pin moved |")
                continue
            if not recs:
                lines.append(f"| {script} | env {env} | - | {'REFUSED before any run (exit 2): ' + (r.stderr.strip()[-160:] if r.returncode == 2 else '') if r.returncode == 2 else 'no run recorded, exit ' + str(r.returncode)} |")
                continue
            lines.append(f"| {script} | env {env} | - | {'runs carry a value the amendment makes invalid: ' + str(wrong) + ' of ' + str(len(recs)) + ' (the analysis drops them, the series is spent)' if wrong else 'the runner keeps its pins'} |")
        # the two-GPU gate: each break below must stop BOTH claim runners before the first run (exit 2, nothing recorded); run_pacer_compare.sh and run_split_claim.sh ask it once, in run_p1b_common.sh
        def rm(name):
            return lambda d, e: os.remove(os.path.join(d, name))

        def edit_flag(old, new):
            def f(d, e):
                q = os.path.join(d, "IDLE_PAIR_READY")
                with open(q) as fh:
                    t = fh.read().replace(old, new)
                with open(q, "w") as fh:
                    fh.write(t)
            return f

        def fake_fail(name):
            def f(d, e):
                with open(os.path.join(d, "tools", name), "w") as fh:
                    fh.write("#!/usr/bin/env bash\necho refusing\nexit 1\n")
            return f

        def marker(name):
            def f(d, e):
                with open(os.path.join(d, name), "w") as fh:
                    fh.write("x\n")
            return f
        NOW, BOOT = pair_gate_fakes.NOW, pair_gate_fakes.BOOT
        gate_cases = [("no IDLE_PAIR_READY", rm("IDLE_PAIR_READY")), ("flag of kind=idle (single GPU), not pair-idle", edit_flag("kind=pair-idle", "kind=idle")),
                      ("flag of another boot", edit_flag("boot_id=" + BOOT, "boot_id=11111111-1111-4111-8111-111111111111")),
                      ("flag older than 3600 s", lambda d, e: e.update(O2G_NOW_EPOCH=str(NOW + 4000))),
                      ("flag older than 3600 s with its own max_age_s 999999 (the runner's cap holds)", lambda d, e: (edit_flag("max_age_s=3600", "max_age_s=999999")(d, e), e.update(O2G_NOW_EPOCH=str(NOW + 4000)))),
                      ("flag made in the future", lambda d, e: e.update(O2G_NOW_EPOCH=str(NOW - 4000))),
                      ("no O2G_PRERUN (timing series)", lambda d, e: e.pop("O2G_PRERUN", None)), ("GPU1_VM_ONLY marker", marker("GPU1_VM_ONLY")), ("GPU1_IN_VM marker", marker("GPU1_IN_VM")),
                      ("idle-flag.sh check-pair refuses", fake_fail("idle-flag.sh")), ("pair-refuse.sh refuses", fake_fail("pair-refuse.sh")),
                      ("pair-refuse.sh missing", rm(os.path.join("tools", "pair-refuse.sh"))), ("idle-flag.sh missing", rm(os.path.join("tools", "idle-flag.sh")))]
        for script in ("run_pacer_compare.sh", "run_split_claim.sh"):
            for why, brk in gate_cases:
                recs, r = run_runner(repo, script, tmp, {}, afr, brk)
                ok = (not recs) and r.returncode in (2, 3)
                lines.append(f"| {script} | gate: {why} | - | {'REFUSED before any run (exit ' + str(r.returncode) + ')' if ok else 'STARTED ' + str(len(recs)) + ' run(s), exit ' + str(r.returncode) + ': the gate does not hold'} |")
                bad += not ok
        # every other runner that sources run_p1b_common.sh uses both GPUs too: without the pair flag it must refuse before any run, and with the stand-ins it must not be refused for the gate
        others = ("run_f5.sh", "run_p1b_latency.sh", "run_p1b_lowcost.sh", "run_p1b_repeat.sh", "run_p1b_snap_accept.sh", "run_p1b_split.sh", "run_p1b_stall.sh", "run_submit_trace.sh")
        for script in (() if "--no-others" in argv else others):
            if not os.path.isfile(os.path.join(repo, "tools", "afrtest", script)):
                continue
            recs, r = run_runner(repo, script, tmp, {}, afr, rm("IDLE_PAIR_READY"))
            refused = (not recs) and r.returncode == 2 and "refused" in r.stderr
            recs2, r2 = run_runner(repo, script, tmp, {}, afr, wait=10)
            gate_ok = "these runs use both GPUs" not in r2.stderr and "these runs use the second GPU" not in r2.stderr
            lines.append(f"| {script} | gate: no IDLE_PAIR_READY | - | {'REFUSED before any run (exit 2)' if refused else 'NOT refused (exit ' + str(r.returncode) + ', ' + str(len(recs)) + ' run(s))'}; with the gate in place: {'passes the gate' if gate_ok else 'refused again (' + r2.stderr.strip()[-120:] + ')'} |")
            bad += (not refused) or (not gate_ok)
        print(f"afrtest --print-config resolved: {resolved}\n")
        print("\n".join(lines))
        print(f"\nmismatches in the default environment: {bad}")
        return 1 if bad else 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
