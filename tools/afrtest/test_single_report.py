#!/usr/bin/env python3
"""CPU tests of single_report.py (the single-GPU overhead report): the metric and interval definitions on
known answers, the decision order, C0' and the overall claim, and the report on a simulated series
(single_rehearsal.py) with every validity rule broken once.

usage: python3 -I test_single_report.py PATH/TO/o2g_simrun [--mutants | --mutants-only]
  --mutants: also break single_report.py in copies (MUTANTS) and require these tests to fail on each.
  --mutants-only: the mutation check alone (it runs the unbroken copy first); ctest runs it through
    tools/ci/if-mutants.sh (label mutants, skipped unless O2G_MUTANTS=1).
SPDX-License-Identifier: MIT
"""
import csv
import json
import os
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import single_report as sr  # noqa: E402

fails = checks = 0


def check(cond, what):
    global fails, checks
    checks += 1
    print(f"{'ok  ' if cond else 'FAIL'} {what}")
    fails += not cond
    if not cond and os.environ.get("O2G_TEST_FAIL_FAST"):  # the mutation check needs only the first failure
        sys.exit(1)


def report(series, *extra):
    p = subprocess.run([sys.executable, "-I", os.path.join(HERE, "single_report.py"), series, *extra],
                       capture_output=True, text=True, timeout=300)
    return p.returncode, p.stdout + p.stderr


def unsimulate(root):
    """The same tree with every SIMULATED mark removed: read as if it were real input."""
    for dp, dn, fn in os.walk(root):
        if "SIMULATED" in fn:
            os.remove(os.path.join(dp, "SIMULATED"))
        if os.path.basename(dp) == "app" and "summary.json" in fn:
            p = os.path.join(dp, "summary.json")
            d = json.load(open(p))
            d.pop("simulated", None)
            d.get("config", {}).pop("simulated", None)
            json.dump(d, open(p, "w"))


MUTANTS = [  # single_report.py: name, original (exactly once), replacement
    ("median of an even count: upper middle", "return s[n // 2] if n % 2 else (s[n // 2 - 1] + s[n // 2]) / 2", "return s[n // 2]"),
    ("p99 without interpolation", "return s[lo] + (s[hi] - s[lo]) * (pos - lo)", "return s[lo]"),
    ("1% low over floor(1%)", "k = max(1, math.ceil(len(v) * 0.01))", "k = max(1, int(len(v) * 0.01))"),
    ("interval [d(1), d(10)]", "lo, hi = s[1], s[N_PAIRS - 2]", "lo, hi = s[0], s[N_PAIRS - 1]"),
    ("overhead shown not checked first", "if lo > margin:", "if False:"),
    ("N0 ignored", "if not n0_ok or hi - lo > 2 * margin:", "if hi - lo > 2 * margin:"),
    ("interval width ignored", "if not n0_ok or hi - lo > 2 * margin:", "if not n0_ok:"),
    ("upper end not tested", "if hi > margin:", "if False:"),
    ("difference relative to B", '100.0 * (b[m] - a[m]) / a[m]', '100.0 * (b[m] - a[m]) / b[m]'),
    ("N0 spread over the mean", "return 100.0 * (max(vals) - min(vals)) / median(vals)",
     "return 100.0 * (max(vals) - min(vals)) / (sum(vals) / len(vals))"),
    ("N0 gate always passes", "n0_ok = s3 < N0_GATES[m] and sa < N0_GATES[m]", "n0_ok = True"),
    ("N0 on the G5 A-runs ignored", "n0_ok = s3 < N0_GATES[m] and sa < N0_GATES[m]", "n0_ok = s3 < N0_GATES[m]"),
    ("B without the layer accepted", 'if arm == "b" and not inserted:', "if False:"),
    ("an A-arm run with the layer accepted", 'if arm != "b" and named:', "if False:"),
    ("a running VM accepted", 'if vm != "no":', "if False:"),
    ("VM state at the end ignored", 'for name in ("guard.vm_running", "guard.vm_running.post") if', 'for name in ("guard.vm_running",) if'),
    ("marks ignored", 'for mark in ("GPU1_IN_VM", "guard.invalid", "DISTURBED"):', "for mark in ():"),
    # amendment v9 (= PREREG-1 amendment 3): guard.noise = INVALID-noise, counted and listed
    ("guard.noise accepted", 'if os.path.lexists(os.path.join(run, "guard.noise")):   # amendment v9', "if False:   #"),
    ("guard.noise only in timing runs", 'if os.path.lexists(os.path.join(run, "guard.noise")):   # amendment v9',
     'if kind == "perf" and os.path.lexists(os.path.join(run, "guard.noise")):   #'),
    ("an empty guard.noise accepted", 'if os.path.lexists(os.path.join(run, "guard.noise")):   # amendment v9',
     'if os.path.isfile(os.path.join(run, "guard.noise")) and os.path.getsize(os.path.join(run, "guard.noise")):   #'),
    ("noise runs not counted", 'if os.path.lexists(os.path.join(d, r, "guard.noise"))]', "if False]"),
    ("C0' noise runs not counted", 'for stage in ("g3", "g5", "c0"):', 'for stage in ("g3", "g5"):'),
    ("the claim without the noise count", '+ f"; INVALID-noise runs: {len(noisy)}")', ")"),
    ("the noise line left out when N = 0", 'print(f"{NOISE_LINE}: {len(noisy)}"', 'noisy and print(f"{NOISE_LINE}: {len(noisy)}"'),
    ("the noise line without the labels", """+ (f" ({', '.join(noisy)})" if noisy else ""))""", ")"),
    ("noise labels without the series name", '(os.path.basename(os.path.normpath(a)) + ":" if len(args) > 1 else "") + x', "x"),
    ("guard rc 3 accepted", "if g not in (0, 2):", "if g > 3:"),
    ("guard pre rc ignored", '(("guard.pre.rc", (0,)), ("guard.post.rc", (0, 2)))', '(("guard.post.rc", (0, 2)),)'),
    ("guard post rc ignored", '(("guard.pre.rc", (0,)), ("guard.post.rc", (0, 2)))', '(("guard.pre.rc", (0,)),)'),
    ("guard pre rc 1 accepted", '("guard.pre.rc", (0,))', '("guard.pre.rc", (0, 1))'),
    ("config not checked", "        if not same:\n            return f\"config", "        if False:\n            return f\"config"),
    ("a failed program accepted", "    if rc != 0:\n        return f\"exit code", "    if False:\n        return f\"exit code"),
    ("a missing exit code accepted", "    if not isinstance(rc, int) or isinstance(rc, bool):\n        return \"exit code not recorded\"",
     "    if False:\n        return \"exit code not recorded\""),
    ("run kind ignored", 'if meta.get("kind") != kind:', "if False:"),
    ("desktop tag ignored", 'if meta.get("desktop_shared") not in ("yes", "no"):', "if False:"),
    ("two builds in one series accepted", "if len(seen) > 1:\n            problems.append(f\"runs differ",
     "if False:\n            problems.append(f\"runs differ"),
    ("two builds in one C0' accepted", "if len(seen) > 1:\n            problems.append(f\"C0' runs differ",
     "if False:\n            problems.append(f\"C0' runs differ"),
    ("replacement runs accepted", "            if name not in want:", "            if False:"),
    ("6ms always a verdict scene", 'scene[c] = c in VERDICT_COSTS or (results[c] != "NO VERDICT" and n0_all)', "scene[c] = True"),
    ("6ms never a verdict scene", 'scene[c] = c in VERDICT_COSTS or (results[c] != "NO VERDICT" and n0_all)',
     "scene[c] = c in VERDICT_COSTS"),
    ("C0' ignored in the claim", "every = [c0_all] + [results[c] for c in scenes]", "every = [results[c] for c in scenes]"),
    ("a cost without C0' passes", 'else "PASS" if all(v == "PASS" for v in c0.values())',
     'else "PASS" if all(v != "FAIL" for v in c0.values())'),
    ("C0' hash differences ignored", "    if diff:\n", "    if False:\n"),
    ("C0' missing hash accepted", "    if nohash:\n", "    if False:\n"),
    ("C0' too few common frames accepted", "if len(common) < C0_MIN_COMMON:", "if False:"),
    ("C0' frame counts not compared", "if len(ha) != len(hb):", "if False:"),
    ("C0' only the first pair counts", 'out = "FAIL" if "FAIL" in results else', 'out = "FAIL" if results[:1] == ["FAIL"] else'),
    ("C0' gap in the pairs accepted", "    if nums != want:\n", "    if False:\n"),
    ("C0' with a VM refused", '("guard.vm_running", "guard.vm_running.post") if kind == "perf" else ()',
     '("guard.vm_running", "guard.vm_running.post")'),
    ("C0' read with the timing command", 'want = dict(C0_FIXED if kind == "correctness" else FIXED,', "want = dict(FIXED,"),
    ("C0' FAIL hidden by a missing part", '    elif "FAIL" in every:\n', "    elif False:\n"),
    ("a C0'-only cost read as a timing scene", "continue   # a cost with C0' runs only", "pass   #"),
    ("INCONCLUSIVE reported as no verdict", 'elif missing or "NO VERDICT" in every:', "elif True:"),
    ("simulated input not refused", "if sim and not allow_sim:", "if False:"),
    ("simulated rules give a verdict", "        rc = 8\n", "        pass\n"),
    ("timing runs may hash", '"pacer": "off", "hash_every": 0}', '"pacer": "off"}'),
    ("only run-meta's exit code read", "if brc is not None and", "if False and"),
    ("a duplicate timing detail row accepted", 'if int(r["frame"]) in pres:', "if False:"),
    ("a duplicate C0' detail row accepted", 'if int(r["frame"]) in hashes:', "if False:"),
    ("an all-zero hash counts as a hash", '"" if set(h) <= {"0"} else h', "h"),
    ("stop files ignored", 'for mark in ("timeout", "STOP"):', "for mark in ():"),
    ("run-meta timeout ignored", 'if meta.get("timeout") not in (False, None):', "if False:"),
    ("watch rc ignored", "if not isinstance(w, int) or isinstance(w, bool) or w != 0:", "if False:"),
    ("guard INVALID lines ignored", '        if bad:\n            return f"{name}:', '        if False:\n            return f"{name}:'),
    ("C0' build not compared with the timed build", "if a != b and len(a) == 1:", "if False:"),
    ("ABBA order not checked", "elif any(b <= a for a, b in zip(ts, ts[1:])):", "elif False:"),
    ("unknown G5 order accepted", 'problems.append("G5 order cannot be checked: run-meta t_start missing")', "pass"),
    ("series rule: the first series only", "for series in args:\n            states.append(judge_series(series))",
     "for series in args[:1]:\n            states.append(judge_series(series))"),
    ("series rule: a pass outvotes a fail", 'for v in ("FAIL", "INCONCLUSIVE", "PASS"):', 'for v in ("PASS", "FAIL", "INCONCLUSIVE"):'),
    ("series rule: a pass outvotes an inconclusive", 'for v in ("FAIL", "INCONCLUSIVE", "PASS"):', 'for v in ("FAIL", "PASS", "INCONCLUSIVE"):'),
    ("counted frames from frames-detail.csv", "t = [pres[x] for x in counted]", "t = [pres[x] for x in sorted(pres)]"),
    ('GPU1 tag missing not named', 'if tag[0] is None or tag[1] is None:\n        return "GPU1 tag not recorded', 'if False:\n        return "GPU1 tag not recorded'),
    ('unknown GPU1 tag accepted', 'if tag not in GPU1_TAGS:', 'if False:'),
    ('GPU1 present with the VM state accepted', 'GPU1_TAGS = {("yes", "idle-unpolled"), ("no", "vm-only-vfio")}', 'GPU1_TAGS = {(p, s) for p in ("yes", "no") for s in ("idle-unpolled", "vm-only-vfio")}'),
    ('device_pci missing not named', 'if not isinstance(dev, str) or not dev:\n        return "device_pci not recorded"', 'if False:\n        return "device_pci not recorded"'),
    ('a run on another device accepted', 'if dev != GPU0_PCI:', 'if False:'),
    ('summary.json device not compared', 'if sp != dev:', 'if False:'),
    ('mixed GPU1 tags accepted', 'if len(tags) > 1:', 'if False:'),
    ('GPU1 tag read from timing runs only', 'for sub in sorted(os.listdir(os.path.join(series, c))) if c in COSTS else []:', 'for sub in ("g3", "g5") if c in COSTS else []:'),
    ("mixed tag: C0' keeps its result", '        c0 = {c: "NO VERDICT" for c in c0}\n', ''),
    ('mixed tag: costs keep their result', '        results = {c: "NO VERDICT" for c in results}\n', ''),
    ('the claim does not name the tag', '+ rec + many + cond', '+ rec + many'),
    ("several series: the first one's tag only", '    if len(args) == 1:\n        cond = f"; GPU1 present/state: {states[0][\'tag\']}', '    if True:\n        cond = f"; GPU1 present/state: {states[0][\'tag\']}'),
]


def mutants(sim):
    src = open(os.path.join(HERE, "single_report.py")).read()
    survivors = []
    with tempfile.TemporaryDirectory() as tmp:
        for f in ("single_report.py", "single_rehearsal.py", "test_single_report.py", "run_single_gpu.sh"):
            shutil.copy(os.path.join(HERE, f), tmp)
        shutil.copytree(os.path.join(HERE, "single_fakes"), os.path.join(tmp, "single_fakes"))

        series = os.path.join(tmp, "series")
        p = subprocess.run([sys.executable, "-I", os.path.join(HERE, "single_rehearsal.py"), sim, series],
                           capture_output=True, text=True, timeout=600)
        if p.returncode != 0:
            print(f"single_rehearsal.py failed: {p.stdout[-800:]}{p.stderr[-800:]}")
            return 1
        env = dict(os.environ, O2G_TEST_SINGLE_SERIES=series)

        def run(text, show=False):
            with open(os.path.join(tmp, "single_report.py"), "w") as f:
                f.write(text)
            q = subprocess.run([sys.executable, "-I", os.path.join(tmp, "test_single_report.py"), sim],
                               capture_output=True, text=True, timeout=900,
                               env=env if show else dict(env, O2G_TEST_FAIL_FAST="1"))
            if show:
                print("\n".join(x for x in (q.stdout + q.stderr).splitlines() if not x.startswith("ok"))[-3000:])
            return q.returncode

        if run(src) != 0:
            print("the unmutated report does not pass in the copy:")
            run(src, show=True)
            return 1
        for name, old, new in MUTANTS:
            if src.count(old) != 1:
                print(f"STALE mutant '{name}': its text occurs {src.count(old)} times")
                survivors.append(name)
            elif run(src.replace(old, new, 1)) == 0:
                print(f"SURVIVED '{name}'")
                survivors.append(name)
    print(f"single report mutants: {len(MUTANTS) - len(survivors)}/{len(MUTANTS)} caught")
    return 1 if survivors else 0


def main():
    if "--mutants-only" in sys.argv:
        args = [a for a in sys.argv[1:] if a != "--mutants-only"]
        return mutants(os.path.abspath(args[0]))
    if "--mutants" in sys.argv:
        args = [a for a in sys.argv[1:] if a != "--mutants"]
        rc = subprocess.run([sys.executable, "-I", os.path.abspath(__file__), *args]).returncode
        return rc or mutants(os.path.abspath(args[0]))
    sim = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else None
    # --- definitions on known answers
    check(sr.median([3, 1, 2]) == 2 and sr.median([4, 1, 3, 2]) == 2.5 and sr.median(list(range(1, 11))) == 5.5,
          "median: middle value; mean of the two middle values for an even count")
    v = list(range(1, 102))  # 101 values: position 0.99 * 100 = 99 -> exactly the 100th value
    check(sr.p99(v) == 100, "p99: position 0.99 * (n - 1), exact order statistic")
    v = list(range(1, 11))   # position 8.91 -> 9 + 0.91 * (10 - 9)
    check(abs(sr.p99(v) - 9.91) < 1e-12, "p99: linear interpolation between order statistics")
    v = [1.0] * 1990 + [10.0] * 9  # 1999 intervals: ceil(19.99) = 20 slowest = 9 x 10 + 11 x 1
    check(abs(sr.low1_ms(v) - (9 * 10 + 11) / 20) < 1e-12, "1% low: mean of the slowest ceil(1% of n) intervals")
    check(sr.low1_ms([5.0, 7.0]) == 7.0, "1% low: at least one interval")
    # --- decision order (margin 1.0)
    d = lambda lo, hi: [lo - 1, lo] + [lo] * 6 + [hi, hi + 1]  # d(2) = lo, d(9) = hi
    cases = [((1.2, 5.0), True, "FAIL (overhead shown)"), ((1.2, 1.3), False, "FAIL (overhead shown)"),
             ((-0.5, 0.5), False, "INCONCLUSIVE"), ((-1.5, 0.9), True, "INCONCLUSIVE"),
             ((0.5, 1.5), True, "FAIL (not excluded)"), ((-0.5, 1.0), True, "PASS"), ((-0.5, 0.5), True, "PASS"),
             ((-1.0, 1.0), True, "PASS")]
    for (lo, hi), n0, want in cases:
        got = sr.decide(d(lo, hi), 1.0, n0)
        check(got == (lo, hi, want), f"decide d(2)={lo} d(9)={hi} N0 {'ok' if n0 else 'failed'}: {got[2]} (want {want})")
    check(sr.decide([5, 4, 3, 2, 1, 0, -1, -2, -3, -4], 9.0, True)[:2] == (-3, 4), "decide sorts the differences first")
    if not sim:
        print("no o2g_simrun given: the report tests on a series are skipped")
        print(f"single report: {checks} checks, {fails} failed")
        return 1
    tmp = tempfile.mkdtemp(prefix="o2g-single-")
    # The broken-copy cases (copy, change, report) run in parallel; their checks run here, in order, at the end.
    pool = ThreadPoolExecutor(max_workers=int(os.environ.get("O2G_TEST_JOBS") or min(8, os.cpu_count() or 1)))
    pending = []

    def later(job, verdict):
        pending.append((pool.submit(job), verdict))

    try:
        base = os.path.join(tmp, "base")
        pre = os.environ.get("O2G_TEST_SINGLE_SERIES")  # the mutation check builds the series once for every mutant
        if pre:
            shutil.copytree(pre, base)
            check(True, "the series built once by the mutation check")
        else:
            p = subprocess.run([sys.executable, "-I", os.path.join(HERE, "single_rehearsal.py"), sim, base],
                               capture_output=True, text=True, timeout=600)
            check(p.returncode == 0, f"single_rehearsal.py wrote a series: {p.stdout.strip()[-200:]}")
        rc, out = report(base)
        check(rc == 7 and "REFUSED - simulated input" in out and not os.path.exists(os.path.join(base, "numbers.tsv")),
              f"simulated series refused (exit {rc}), no numbers written")
        rc, out = report(base, "--allow-simulated")
        check(rc == 8 and "Verdict: SIMULATED (rules computed: PASS" in out and "\nVerdict: PASS" not in out
              and "for the record, no verdict: 6ms (FAIL)" in out and "C0' PASS" in out,
              f"--allow-simulated: rules computed, never a verdict (exit {rc})")
        for needle in ("6ms median:", "FAIL (overhead shown)", "N0 spread", "12ms p99:", "24ms low1:"):
            check(needle in out, f"the report names {needle!r}")
        rows = list(csv.reader(open(os.path.join(base, "numbers.tsv")), delimiter="\t"))
        check(len(rows) == 10 and rows[0][:2] == ["cost", "metric"] and rows[0][12:14] == ["d2", "d9"],
              "numbers.tsv: a header and 9 rows (3 costs x 3 metrics)")
        ok_rows = all(float(r[12]) == sorted(map(float, r[2:12]))[1] and float(r[13]) == sorted(map(float, r[2:12]))[8]
                      for r in rows[1:])
        check(ok_rows, "numbers.tsv: d2 and d9 are the 2nd and 9th of the sorted differences")
        # an independent recomputation from app/frames.csv (its own present_ns, statistics.median, its own p99 and 1% low)
        import math
        import statistics

        def ind_metrics(run):
            with open(os.path.join(run, "app", "frames.csv"), newline="") as f:
                t = [int(r["present_ns"]) for r in csv.DictReader(f)]
            iv = sorted((b - a) / 1e6 for a, b in zip(t, t[1:]))
            pos = 0.99 * (len(iv) - 1)
            i = int(pos)
            k = math.ceil(len(iv) / 100)
            return {"median": statistics.median(iv), "p99": iv[i] + (iv[i + 1] - iv[i]) * (pos - i),
                    "low1": sum(iv[-k:]) / k}

        agree = True
        for r in rows[1:]:
            cost, m = r[0], r[1]
            d = sorted(100 * (ind_metrics(os.path.join(base, cost, "g5", f"r{i:02d}-b"))[m]
                              - ind_metrics(os.path.join(base, cost, "g5", f"r{i:02d}-a"))[m])
                       / ind_metrics(os.path.join(base, cost, "g5", f"r{i:02d}-a"))[m] for i in range(1, 11))
            g3 = [ind_metrics(os.path.join(base, cost, "g3", f"r{i:02d}"))[m] for i in range(1, 11)]
            spread = 100 * (max(g3) - min(g3)) / statistics.median(g3)
            ga = [ind_metrics(os.path.join(base, cost, "g5", f"r{i:02d}-a"))[m] for i in range(1, 11)]
            spread_a = 100 * (max(ga) - min(ga)) / statistics.median(ga)
            same = (all(abs(float(x) - y) < 5e-7 for x, y in zip(r[2:12], d)) and abs(float(r[14]) - spread) < 5e-7
                    and abs(float(r[15]) - spread_a) < 5e-7)
            if not same:
                print(f"     {cost} {m}: report {r[2:12]} {r[14]} vs independent {[f'{x:.6f}' for x in d]} {spread:.6f}")
            agree = agree and same
        check(agree, "numbers.tsv equals an independent recomputation (all 10 differences and both N0 spreads, 6 decimals)")
        real = os.path.join(tmp, "real")
        shutil.copytree(base, real)
        unsimulate(real)
        rc, out = report(real)
        check(rc == 0 and "Verdict: PASS (single GPU, AFR off costs nothing within the margins) - C0' PASS, 12ms: PASS, "
              "24ms: PASS; for the record, no verdict: 6ms (FAIL)" in out,
              f"unmarked copy: C0', 12 and 24 ms decide; 6 ms (its N0 fails) is for the record only (exit {rc})")
        check(all(f"{c} C0' r01: PASS (" in out for c in ("6ms", "12ms", "24ms")), "C0' read for every cost")
        only = os.path.join(tmp, "only")
        shutil.copytree(real, only)
        for sub in ("g3", "g5"):
            shutil.rmtree(os.path.join(only, "6ms", sub))   # 6 ms keeps its C0' runs (C0' needs every cost)
        rc, out = report(only)
        check(rc == 0 and "Verdict: PASS (single GPU" in out and "for the record" not in out,
              f"C0' for every cost, timing at 12 ms and 24 ms only: PASS (exit {rc})")
        check(out.splitlines()[0].endswith("; GPU1 present/state: yes/idle-unpolled, device 0000:01:00.0; INVALID-noise runs: 0"),
              "the claim names the GPU1 tag and the device (runbook v8) and the INVALID-noise count (amendment v9)")
        check("\nRuns excluded as NVIDIA flip-timeout noise (guard.noise, amendment v9): 0\n" in out, "a clean series prints the noise line with 0 (amendment v9)")

        def broken(name, change, want_rc, needle):
            t = os.path.join(tmp, name.replace(" ", "-"))

            def job():
                shutil.copytree(only, t)
                change(t)
                return report(t)

            def verdict(rc, out):
                check(rc == want_rc and needle in out and "Verdict: PASS" not in out,
                      f"{name}: exit {rc} (want {want_rc}), says {needle!r}" + ("" if needle in out else f"\n{out[-600:]}"))
            later(job, verdict)

        def write(rel, text):
            def f(t):
                with open(os.path.join(t, rel), "w") as fh:
                    fh.write(text)
            return f

        def rm(rel):
            return lambda t: os.remove(os.path.join(t, rel))

        def cfg(rel, **kw):
            def f(t):
                p = os.path.join(t, rel, "app", "summary.json")
                d = json.load(open(p))
                d["config"].update(kw)
                json.dump(d, open(p, "w"))
            return f

        def cut_frames(rel, n):
            def f(t):
                p = os.path.join(t, rel, "app", "frames.csv")
                lines = open(p).readlines()
                open(p, "w").writelines(lines[:1 + n])
            return f

        def drop_detail_row(rel):
            def f(t):
                p = os.path.join(t, rel, "app", "frames-detail.csv")
                fr = open(os.path.join(t, rel, "app", "frames.csv")).readlines()[5].split(",")[0]
                lines = [ln for ln in open(p) if ln.split(",")[0] != fr]
                open(p, "w").writelines(lines)
            return f

        B, A, G = "12ms/g5/r03-b", "24ms/g5/r04-a", "12ms/g3/r07"
        broken("B without the layer inserted", write(f"{B}/loader.log", "no layer here\n"), 2,
               "layer-loaded proof: VK_LAYER_OPEN2GPU_afr not inserted in arm B")
        broken("A naming the layer", write(f"{A}/loader.log", 'LAYER: Insert instance layer "VK_LAYER_OPEN2GPU_afr"\n'), 2,
               "named in an A-arm run's loader log")
        broken("a G3 run naming the layer", write(f"{G}/loader.log", "VK_LAYER_OPEN2GPU_afr\n"), 2,
               "named in an A-arm run's loader log")
        broken("no loader log", rm(f"{B}/loader.log"), 2, "loader.log missing")
        broken("a VM running", write(f"{A}/guard.vm_running", "yes\n"), 2, "a VM was running")
        broken("VM state not recorded", rm(f"{G}/guard.vm_running"), 2, "guard.vm_running not recorded")
        broken("guard.invalid", write(f"{B}/guard.invalid", "vm appeared\n"), 2, "marked guard.invalid")
        broken("GPU1_IN_VM mark", write(f"{G}/GPU1_IN_VM", "x\n"), 2, "marked GPU1_IN_VM")
        # PREREG-1 amendment 3: the guard's guard.noise (NVIDIA flip-timeout lines) = INVALID-noise, no replacement
        broken("guard.noise in a G5 run", write(f"{B}/guard.noise", "nvidia-modeset: ERROR: GPU:0: Flip event timeout on head 0\n"),
               2, "invalid (INVALID-noise: NVIDIA flip-timeout lines in the kernel log (guard.noise))")
        broken("an empty guard.noise in a G3 run", write(f"{G}/guard.noise", ""), 2, "INVALID-noise: NVIDIA flip-timeout lines in the kernel log")
        broken("guard.noise with guard rc 0 counted in the claim", write(f"{A}/guard.noise", "Pageflip timed out\n"), 2,
               "; INVALID-noise runs: 1\n")
        broken("guard.noise listed with its label", write(f"{B}/guard.noise", "Flip event timeout\n"), 2,
               "\nRuns excluded as NVIDIA flip-timeout noise (guard.noise, amendment v9): 1 (12ms/g5/r03-b)\n")
        broken("guard rc 3", write(f"{A}/guard.rc", "guard rc=3\n"), 2, "guard rc=3")
        broken("guard rc missing", rm(f"{B}/guard.rc"), 2, "guard.rc missing")
        broken("guard pre rc 1", write(f"{A}/guard.pre.rc", "guard rc=1\n"), 2, "guard.pre.rc rc=1")
        broken("guard pre rc missing", rm(f"{G}/guard.pre.rc"), 2, "guard.pre.rc missing")
        broken("guard post rc 3", write(f"{B}/guard.post.rc", "guard rc=3\n"), 2, "guard.post.rc rc=3")
        broken("guard post rc missing", rm(f"{A}/guard.post.rc"), 2, "guard.post.rc missing")
        broken("other steps", cfg(B, steps=600), 2, "config steps=600 (the series fixes 584)")
        broken("calibrated run", cfg(A, steps=None), 2, "config steps=None")
        broken("pacer tick", cfg(G, pacer="tick"), 2, "config pacer=tick")
        broken("two GPUs", cfg(B, gpu_list="gpu0,gpu1"), 2, "config gpu_list=gpu0,gpu1")
        broken("1000 frames", cfg(A, frames=1000), 2, "config frames=1000")
        broken("frames short of 2000", cut_frames(G, 1990), 2, "1990 counted frames")
        broken("a counted frame without a detail row", drop_detail_row(B), 2, "have no row in frames-detail.csv")
        broken("a pair missing", lambda t: shutil.rmtree(os.path.join(t, "24ms/g5/r10-b")), 2, "g5/r10-b: missing")
        broken("a replacement run", lambda t: shutil.copytree(os.path.join(t, B), os.path.join(t, "12ms/g5/r11-b")), 2,
               "g5/r11-b: not a run of this series")
        broken("a cost not pre-registered", lambda t: shutil.copytree(os.path.join(t, "12ms"), os.path.join(t, "9ms")), 2,
               "not a pre-registered cost: 9ms")
        broken("one SIMULATED run among real ones", write(f"{G}/app/SIMULATED", ""), 7, "REFUSED - simulated input")
        def slower(rel, f=1.02):  # one run's present times stretched by f (frames.csv and frames-detail.csv alike)
            def g(t):
                for name in ("frames.csv", "frames-detail.csv"):
                    p = os.path.join(t, rel, "app", name)
                    rows = list(csv.DictReader(open(p, newline="")))
                    t0 = int(rows[0]["present_ns"])
                    for r in rows:
                        r["present_ns"] = str(t0 + round((int(r["present_ns"]) - t0) * f))
                    with open(p, "w", newline="") as fh:
                        w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
                        w.writeheader()
                        w.writerows(rows)
            return g

        t = os.path.join(tmp, "noisy-g3")
        shutil.copytree(only, t)
        slower("24ms/g3/r05")(t)
        rc, out = report(t)
        check(rc == 1 and "24ms median:" in out and "(FAIL < 1.0%): INCONCLUSIVE" in out
              and "Verdict: INCONCLUSIVE (single GPU, AFR off costs nothing within the margins) - C0' PASS, 12ms: PASS, "
                  "24ms: INCONCLUSIVE" in out,
              f"a noisy G3 (one run 2% slower): the 24 ms median is INCONCLUSIVE, never PASS (exit {rc})")

        def meta(rel, **kw):
            def f(t):
                p = os.path.join(t, rel, "run-meta.json")
                d = json.load(open(p))
                for k, v in kw.items():
                    if v is None:
                        d.pop(k, None)
                    else:
                        d[k] = v
                json.dump(d, open(p, "w"))
            return f

        broken("exit code 1", meta(A, exit_code=1), 2, "invalid (exit code 1)")
        broken("exit code not recorded", meta(G, exit_code=None), 2, "exit code not recorded")
        broken("a correctness run in a timing series", meta(B, kind="correctness"), 2, "run kind 'correctness'")
        broken("desktop tag missing", meta(G, desktop_shared=None), 2, "desktop-shared tag not recorded")
        broken("another commit in one run", meta(A, commit="0" * 40), 2, "(one build for the whole series)")
        broken("another layer build in one run", meta(B, layer_sha256="f" * 64), 2, "(one build for the whole series)")
        broken("a VM at the end of a run", write(f"{B}/guard.vm_running.post", "yes\n"), 2, "guard.vm_running.post 'yes'")
        broken("a verdict scene missing", lambda t: shutil.rmtree(os.path.join(t, "24ms")), 2, "24ms: verdict scene missing")
        t = os.path.join(tmp, "noisy-g5a")
        shutil.copytree(only, t)
        slower("12ms/g5/r06-a")(t)  # both runs of pair 6 2% slower: its difference stays, only the A-run spread grows
        slower("12ms/g5/r06-b")(t)
        rc, out = report(t)
        ln = [x for x in out.splitlines() if x.startswith("12ms median:")]
        check(rc == 1 and ln and "G5-A 2." in ln[0] and "(FAIL < 1.0%): INCONCLUSIVE" in ln[0] and "12ms: INCONCLUSIVE" in out,
              f"a noisy G5 A-arm (pair 6 2% slower in both arms): N0 fails on the A-runs only, INCONCLUSIVE (exit {rc})")

        def as_6ms(t, b_slower=None):  # a 6 ms scene whose N0 passes: the 12 ms runs relabelled
            for sub in ("g3", "g5"):
                shutil.copytree(os.path.join(t, "12ms", sub), os.path.join(t, "6ms", sub))
            for dp, dn, fn in os.walk(os.path.join(t, "6ms")):
                if os.path.relpath(dp, t).startswith(os.path.join("6ms", "c0")):
                    continue
                if "run-meta.json" in fn:
                    cfg(os.path.relpath(dp, t), steps=291)(t)
                    meta(os.path.relpath(dp, t), steps=291, cost="6ms")(t)
            if b_slower:
                for i in range(1, 11):
                    slower(f"6ms/g5/r{i:02d}-b", b_slower)(t)

        t = os.path.join(tmp, "six-pass")
        shutil.copytree(only, t)
        as_6ms(t)
        rc, out = report(t)
        check(rc == 0 and "C0' PASS, 6ms: PASS, 12ms: PASS, 24ms: PASS" in out,
              f"6 ms with its N0 passing is a verdict scene (exit {rc})")
        t = os.path.join(tmp, "six-fail")
        shutil.copytree(only, t)
        as_6ms(t, 1.05)
        rc, out = report(t)
        check(rc == 1 and "Verdict: FAIL (single GPU, AFR off costs nothing within the margins) - C0' PASS, 6ms: FAIL, "
              "12ms: PASS, 24ms: PASS" in out
              and "for the record" not in out, f"6 ms verdict scene with an overhead: NOT PASS (exit {rc})")

        # --- C0' (correctness): every cost, every pair counts
        CA, CB = "12ms/c0/r01-a", "12ms/c0/r01-b"

        def detail_edit(rel, fn):  # fn(rows of frames-detail.csv, counted frame numbers) changes rows in place
            def g(t):
                p = os.path.join(t, rel, "app", "frames-detail.csv")
                rows = list(csv.DictReader(open(p, newline="")))
                counted = [int(r["frame"]) for r in csv.DictReader(open(os.path.join(t, rel, "app", "frames.csv")))]
                fn(rows, counted)
                with open(p, "w", newline="") as fh:
                    w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
                    w.writeheader()
                    w.writerows(rows)
            return g

        def set_hash(frame_pick, value):
            def fn(rows, counted):
                want = frame_pick(counted)
                for r in rows:
                    if int(r["frame"]) == want:
                        r["hash"] = value
            return fn

        def common_frame(t):  # a frame counted in both runs of the 12 ms pair
            fa = {int(r["frame"]) for r in csv.DictReader(open(os.path.join(t, CA, "app", "frames.csv")))}
            fb = [int(r["frame"]) for r in csv.DictReader(open(os.path.join(t, CB, "app", "frames.csv")))]
            return sorted(fa & set(fb))[100]

        def c0_case(name, change, want_rc, needles):
            t = os.path.join(tmp, "c0-" + name.replace(" ", "-").replace("'", ""))

            def job():
                shutil.copytree(only, t)
                change(t)
                return report(t)

            def verdict(rc, out):
                ok = rc == want_rc and all(n in out for n in needles)
                check(ok, f"C0' {name}: exit {rc} (want {want_rc})" + ("" if ok else f"\n{out[:1500]}"))
            later(job, verdict)

        def one_hash_differs(t):
            fr = common_frame(t)
            detail_edit(CB, set_hash(lambda c: fr, "deadbeefdeadbeef"))(t)
        c0_case("one frame hashes differently", one_hash_differs, 1,
                ["Verdict: FAIL (single GPU", "C0' FAIL", "12ms C0' r01: FAIL (1 of ", "hash differently"])

        def one_hash_missing(t):
            fr = common_frame(t)
            detail_edit(CA, set_hash(lambda c: fr, ""))(t)
        c0_case("a common frame without a hash", one_hash_missing, 1, ["C0' FAIL", "1 common frames without a hash"])
        c0_case("counted frames differ", cut_frames(CB, 290), 1, ["C0' FAIL", "counted frames differ (300 A, 290 B)"])

        def shifted(t):  # B's counted frames moved 150 frames later: only ~150 frames in common, every hash equal
            fp = os.path.join(t, CB, "app", "frames.csv")
            rows = list(csv.DictReader(open(fp, newline="")))
            for r in rows:
                r["frame"] = str(int(r["frame"]) + 150)
            with open(fp, "w", newline="") as fh:
                w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
                w.writeheader()
                w.writerows(rows)
        c0_case("fewer than 200 common frames", shifted, 1, ["C0' FAIL", "common frames (at least 200)"])
        c0_case("no c0 runs for a cost", lambda t: shutil.rmtree(os.path.join(t, "12ms", "c0")), 2,
                ["Verdict: INCONCLUSIVE, no verdict (single GPU", "C0' NO VERDICT", "c0/: missing"])
        c0_case("arm B without the layer", write(f"{CB}/loader.log", "no layer\n"), 2,
                ["C0' NO VERDICT", "c0/r01-b: invalid (layer-loaded proof"])
        c0_case("A naming the layer", write(f"{CA}/loader.log", 'Insert instance layer "VK_LAYER_OPEN2GPU_afr"\n'), 2,
                ["C0' NO VERDICT", "c0/r01-a: invalid (layer-loaded proof"])
        c0_case("a timing kind", meta(CB, kind="perf"), 2, ["run kind 'perf' (this stage needs 'correctness')"])
        c0_case("2000 frames", cfg(CA, frames=2000), 2, ["c0/r01-a: invalid (config frames=2000 (the series fixes 300))"])
        c0_case("no hashing", cfg(CB, hash_every=0), 2, ["config hash_every=0 (the series fixes 1)"])
        c0_case("guard.invalid", write(f"{CB}/guard.invalid", "x\n"), 2, ["c0/r01-b: invalid (marked guard.invalid)"])
        c0_case("guard.noise", write(f"{CB}/guard.noise", "nv_flip\n"), 2,
                ["c0/r01-b: invalid (INVALID-noise: NVIDIA flip-timeout lines in the kernel log (guard.noise))", "; INVALID-noise runs: 1\n"])

        def two_noisy(t):
            write(f"{CA}/guard.noise", "Idling display engine\n")(t)
            write("12ms/g3/r02/guard.noise", "Flip event timeout\n")(t)
        c0_case("guard.noise in a C0' run and a G3 run", two_noisy, 2, ["; INVALID-noise runs: 2\n", "C0' NO VERDICT", "\nRuns excluded as NVIDIA flip-timeout noise (guard.noise, amendment v9): 2 (12ms/g3/r02, 12ms/c0/r01-a)\n"])

        def vm_running(t):
            for rel in (CA, CB):
                for n in ("guard.vm_running", "guard.vm_running.post"):
                    write(f"{rel}/{n}", "yes\n")(t)
            write(f"{CA}/GPU1_IN_VM", "x\n")(t)
        c0_case("with a VM running (allowed)", vm_running, 0, ["Verdict: PASS (single GPU", "12ms C0' r01: PASS"])

        def second_pair(fail):
            def f(t):
                for a in "ab":
                    shutil.copytree(os.path.join(t, f"12ms/c0/r01-{a}"), os.path.join(t, f"12ms/c0/r02-{a}"))
                if fail:
                    fr = common_frame(t)
                    detail_edit("12ms/c0/r02-b", set_hash(lambda c: fr, "deadbeefdeadbeef"))(t)
            return f
        c0_case("a second clean pair", second_pair(False), 0, ["12ms C0' r02: PASS", "Verdict: PASS (single GPU"])
        c0_case("a second pair that fails (every run counts)", second_pair(True), 1,
                ["12ms C0' r01: PASS", "12ms C0' r02: FAIL", "Verdict: FAIL (single GPU"])
        c0_case("a gap in the pairs", lambda t: [shutil.copytree(os.path.join(t, f"12ms/c0/r01-{a}"),
                                                                 os.path.join(t, f"12ms/c0/r03-{a}")) for a in "ab"], 2,
                ["c0 pairs r01, r03: they must be r01.. with no gap", "C0' NO VERDICT"])
        c0_case("half a pair", lambda t: shutil.copytree(os.path.join(t, CA), os.path.join(t, "12ms/c0/r02-a")), 2,
                ["c0/r02-b: missing"])
        c0_case("a stray name", lambda t: shutil.copytree(os.path.join(t, CA), os.path.join(t, "12ms/c0/extra")), 2,
                ["c0/extra: not a C0' run name"])
        c0_case("another build in one C0' run", meta(CB, layer_sha256="f" * 64), 2, ["C0' runs differ in layer_sha256"])

        # --- the test analyst's stricter readings (frozen runbook text, adopted fail-closed)
        broken("a hashed timing run", cfg(G, hash_every=5), 2, "config hash_every=5 (the series fixes 0)")
        broken("app exit code 137 under run-meta 0", lambda t: (lambda p: json.dump(dict(json.load(open(p)), run={"exit_code": 137}),
                                                                                    open(p + ".n", "w")) or os.replace(p + ".n", p))(
            os.path.join(t, B, "app", "summary.json")), 2, "exit code 137 in app/summary.json")

        def bench_exit(rel, code):
            def f(t):
                os.makedirs(os.path.join(t, rel, "bench"), exist_ok=True)
                json.dump({"run": {"exit_code": code}}, open(os.path.join(t, rel, "bench", "summary.json"), "w"))
            return f
        broken("bench exit code 1 under run-meta 0", bench_exit(A, 1), 2, "exit code 1 in bench/summary.json")

        def dup_detail(rel, shift=0):
            def f(t):
                p = os.path.join(t, rel, "app", "frames-detail.csv")
                lines = open(p).readlines()
                fr = open(os.path.join(t, rel, "app", "frames.csv")).readlines()[10].split(",")[0]
                row = next(ln for ln in lines if ln.split(",")[0] == fr).split(",")
                row[1] = str(int(row[1]) + shift)
                open(p, "w").writelines(lines + [",".join(row)])
            return f
        broken("a counted frame twice in frames-detail.csv", dup_detail(G, 1000), 2, "appears twice in frames-detail.csv")
        broken("a C0' frame twice in frames-detail.csv", dup_detail(CB), 2, "appears twice in frames-detail.csv")
        broken("a timeout file", write(f"{G}/timeout", "timeout after 300 s\n"), 2, "the runner stopped it (timeout file)")
        broken("a STOP file", write(f"{A}/STOP", "stuck after TERM\n"), 2, "the runner stopped it (STOP file)")
        broken("run-meta timeout true", meta(B, timeout=True), 2, "the runner stopped it (run-meta timeout True)")
        broken("run-meta watch_rc 3", meta(G, watch_rc=3), 2, "guard watch rc 3 (0 needed)")
        broken("run-meta watch_rc missing", meta(A, watch_rc=None), 2, "guard watch rc None (0 needed)")
        broken("an INVALID line in guard.post.txt", write(f"{B}/guard.post.txt", "INVALID: GPU1_IN_VM changed during a performance run\n"),
               2, "guard.post.txt: INVALID: GPU1_IN_VM changed")
        broken("an INVALID line in guard.txt", write(f"{G}/guard.txt", "ok\nINVALID: a game ran\n"), 2, "guard.txt: INVALID: a game ran")

        def all_zero(t):
            for rel in (CA, CB):
                detail_edit(rel, lambda rows, counted: [r.update(hash="0000000000000000") for r in rows])(t)
        c0_case("all-zero hashes in both arms (nothing read back)", all_zero, 1, ["C0' FAIL", "common frames without a hash"])
        c0_case("C0' built differently from the timing runs", lambda t: [meta(r, afrtest_sha256="e" * 64)(t) for r in (CA, CB)], 2,
                ["C0' runs and the timing runs differ in afrtest_sha256"])
        c0_case("C0' from another commit than the timing runs", lambda t: [meta(r, commit="1" * 40)(t) for r in (CA, CB)], 2,
                ["C0' runs and the timing runs differ in commit"])

        def swap_start(a, b):
            def f(t):
                ma = json.load(open(os.path.join(t, a, "run-meta.json")))["t_start"]
                mb = json.load(open(os.path.join(t, b, "run-meta.json")))["t_start"]
                meta(a, t_start=mb)(t)
                meta(b, t_start=ma)(t)
            return f
        broken("G5 not in ABBA order", swap_start("12ms/g5/r02-a", "12ms/g5/r02-b"), 2, "G5 runs not in the ABBA order")
        broken("G5 order unknown", meta("24ms/g5/r07-a", t_start=None), 2, "G5 order cannot be checked")

        # --- runbook v8: the GPU1 tag and the device pin
        other_tag = dict(gpu1_present="no", gpu1_state="vm-only-vfio")
        broken("GPU1 tag not recorded", meta(G, gpu1_present=None), 2, "GPU1 tag not recorded")
        broken("GPU1 state unknown", meta(G, gpu1_state="polled"), 2, "GPU1 tag unknown: gpu1_present='yes', gpu1_state='polled'")
        broken("GPU1 present with the VM state", meta(B, gpu1_state="vm-only-vfio"), 2, "GPU1 tag unknown")
        broken("one timing run with the other GPU1 tag", meta(B, **other_tag), 2,
               "runs differ in the GPU1 tag: no/vm-only-vfio, yes/idle-unpolled")
        broken("one C0' run with the other GPU1 tag", meta(CB, **other_tag), 2, "runs differ in the GPU1 tag")
        broken("a mixed GPU1 tag voids the whole series", meta(A, **other_tag), 2,
               "C0' NO VERDICT, 12ms: NO VERDICT, 24ms: NO VERDICT")
        broken("device_pci not recorded", meta(G, device_pci=None), 2, "device_pci not recorded")
        broken("a run on GPU1", meta(G, device_pci="0000:07:00.0"), 2, "device 0000:07:00.0 is not GPU0 (0000:01:00.0)")
        broken("a C0' run on GPU1", meta(CA, device_pci="0000:07:00.0"), 2, "c0/r01-a: invalid (device 0000:07:00.0")

        def summary_pci(rel, value):
            def f(t):
                p = os.path.join(t, rel, "app", "summary.json")
                d = json.load(open(p))
                d["gpus"][0]["pci"] = value
                json.dump(d, open(p, "w"))
            return f
        broken("summary.json names another device", summary_pci(A, "0000:07:00.0"), 2,
               "app/summary.json gpus[0].pci '0000:07:00.0' is not run-meta's device_pci 0000:01:00.0")

        def all_meta(**kw):
            def f(t):
                for dp, _, fn in os.walk(t):
                    if "run-meta.json" in fn:
                        meta(os.path.relpath(dp, t), **kw)(t)
            return f
        s5 = os.path.join(tmp, "series-vm")
        shutil.copytree(only, s5)
        all_meta(**other_tag)(s5)

        def two_tags():
            p = subprocess.run([sys.executable, "-I", os.path.join(HERE, "single_report.py"), only, s5],
                               capture_output=True, text=True, timeout=300)
            return p.returncode, p.stdout + p.stderr

        def two_tags_verdict(rc, out):
            check(rc == 0 and out.splitlines()[0].endswith(
                "; GPU1 present/state per series: only yes/idle-unpolled, series-vm no/vm-only-vfio, device 0000:01:00.0; "
                "INVALID-noise runs: 0"),
                f"two series with different GPU1 tags: each judged, the claim lists both tags (exit {rc})")
            check("\nRuns excluded as NVIDIA flip-timeout noise (guard.noise, amendment v9): 0\n" in out, "two clean series: the noise line with 0")
        later(two_tags, two_tags_verdict)

        s6 = os.path.join(tmp, "series-noisy")
        shutil.copytree(only, s6)
        write("24ms/g3/r05/guard.noise", "Flip event timeout\n")(s6)

        def two_series_noise():
            p = subprocess.run([sys.executable, "-I", os.path.join(HERE, "single_report.py"), only, s6],
                               capture_output=True, text=True, timeout=300)
            return p.returncode, p.stdout + p.stderr

        def two_series_noise_verdict(rc, out):
            check(rc == 0 and "\nRuns excluded as NVIDIA flip-timeout noise (guard.noise, amendment v9): 1 (series-noisy:24ms/g3/r05)\n" in out and out.splitlines()[0].endswith("; INVALID-noise runs: 1"),
                  f"two series, one noise run (that series incomplete, the complete one counts): counted once, labelled with its series (exit {rc})" + ("" if rc == 0 else f"\n{out[-600:]}"))
        later(two_series_noise, two_series_noise_verdict)

        # --- the series rule: every series counts
        def report_many(*names):
            p = subprocess.run([sys.executable, "-I", os.path.join(HERE, "single_report.py"), *names],
                               capture_output=True, text=True, timeout=300)
            return p.returncode, p.stdout + p.stderr
        s2 = os.path.join(tmp, "series-two")
        shutil.copytree(only, s2)
        rc, out = report_many(only, s2)
        check(rc == 0 and "Verdict: PASS (single GPU" in out and "2 series, every one counts" in out,
              f"two series, both pass: PASS (exit {rc})")
        s3 = os.path.join(tmp, "series-fail")
        shutil.copytree(only, s3)
        for i in range(1, 11):
            slower(f"12ms/g5/r{i:02d}-b", 1.05)(s3)
        rc, out = report_many(only, s3)
        check(rc == 1 and "Verdict: FAIL (single GPU" in out and "12ms: FAIL" in out,
              f"two series, the second fails at 12 ms: FAIL (no series shopping) (exit {rc})")
        rc, out = report_many(s3, only)
        check(rc == 1 and "12ms: FAIL" in out, f"the order of the series does not matter (exit {rc})")
        s4 = os.path.join(tmp, "series-incomplete")
        shutil.copytree(only, s4)
        shutil.rmtree(os.path.join(s4, "24ms", "g5", "r10-b"))
        rc, out = report_many(only, s4)
        check(rc == 0 and "Verdict: PASS (single GPU" in out, f"an incomplete second series neither helps nor hurts (exit {rc})")
        rc, out = report_many(os.path.join(tmp, "noisy-g3"), only)
        check(rc == 1 and "Verdict: INCONCLUSIVE (single GPU" in out and "24ms: INCONCLUSIVE" in out,
              f"an inconclusive series is not outvoted by a passing one (exit {rc})")

        def sim_summary(t):
            p = os.path.join(t, G, "app", "summary.json")
            d = json.load(open(p))
            d["simulated"] = "yes"
            json.dump(d, open(p, "w"))
        broken("app summary says simulated", sim_summary, 7, "REFUSED - simulated input")
        for fut, verdict in pending:
            verdict(*fut.result())
    finally:
        pool.shutdown(wait=True, cancel_futures=True)
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"single report: {checks} checks, {fails} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
