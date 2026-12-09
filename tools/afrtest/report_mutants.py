#!/usr/bin/env python3
"""Mutation check of p1b_report.py's pre-registered rules and --verdict: each mutant breaks one
rule in a copy of the report; test_report.py (run on that copy) must fail for every one.

usage: python3 -I report_mutants.py
SPDX-License-Identifier: MIT
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))

MUTANTS = [  # name, original (must occur exactly once), replacement
    ("verdict ignores missing pairs", 'if res.get("kind") != kind or res.get("incomplete"):', 'if res.get("kind") != kind:'),
    ("verdict accepts stray run folders", "            if not m:\n                problems.append(",
     "            if False:\n                problems.append("),
    ("verdict accepts costs not pre-registered", "elif m.group(1) not in COSTS:", "elif False:"),
    ("verdict accepts two series in one folder", "if len(kinds) != 1:", "if len(kinds) < 1:"),
    ("verdict passes a claim held at some costs", "all_ok = all_ok and len(costs) == len(COSTS)",
     "all_ok = all_ok and len(costs) > 0"),
    ("verdict exit code always 0", "return 0 if all_ok else 1", "return 0"),
    ("verdict names no criteria", 'print(f"Criteria: {PREREG}, fingerprint {criteria_fingerprint()} (docs/acceptance-criteria.md)")',
     "pass"),
    ("simulated input not refused", "if sim and not allow_sim:", "if False:"),
    ("simulated rules give a verdict", "        return 8\n", "        return v\n"),
    ("pairs per cost", "PAIRS = 5 ", "PAIRS = 4 "),
    ("sign test level", 'p <= PREREG_NUMBERS["alpha"] and', "p <= 0.2 and"),
    ("one replacement too many", "if r > PAIRS + MAX_REPLACE:", "if r > PAIRS + MAX_REPLACE + 1:"),
    ("guard rc 2 accepted", "if g is not None and g >= 2:", "if g is not None and g >= 3:"),
    ("config mismatch accepted", "if str(cfg.get(k)) != str(v):", "if False:"),
    ("a failed guard rail does not stop the claim", "rows.append((cost, nm, ok and rail_ok,", "rows.append((cost, nm, ok,"),
    ("a missing run is not a missing pair", "if r not in ra or r not in rb:", "if False:"),
    ("display model without FIFO order", "if last is not None and k <= last:", "if False:"),
    ("display 1% low over floor(1%)", '"low1_count": "ceil",', '"low1_count": "floor",'),
    ("latency p99 read from the summary", '"lat99": latency_p99(run),', '"lat99": float(a["latency_ms_p99"]),'),
    ("a missing exit code accepted", 'return "exit code not recorded"', "pass"),
    ("lenient config check", '"config_check": "strict",', '"config_check": "lenient",'),
    ("tick rate not checked", 'if thz is None or abs(thz - float(PREREG_RULES["fixed_tick_hz"])) > 1e-9:', "if False:"),
    # amendment 2 (L1-L4); the old "split arms may differ in pacer" is now also caught by the pinned split_pacer
    # and by pair_config, so that check is kept but has no mutant of its own
    ("display rate read from the first run", 'hz = float(PREREG_RULES["fixed_tick_hz"])\n',
     'hz = 165.0\n        for run in list(groups.get((cost, b_arm), {}).values())[:1]:\n'
     '            cfg = load(os.path.join(run, "app", "summary.json")).get("config", {})\n'
     '            if cfg.get("pacer") == "tick" and cfg.get("tick_hz") not in (None, "null"):\n'
     '                hz = float(cfg["tick_hz"])\n'),
    ("a missing guard.rc accepted", 'return "guard.rc missing or unreadable"', "pass"),
    ("app exit code ignored", "for who, rc in codes:", "for who, rc in codes[:1]:"),
    ("hash_every not pinned", '("hash_every", PREREG_RULES["fixed_hash_every"]), ', ""),
    ("warmup not pinned", '("warmup", PREREG_RULES["fixed_warmup"]),', ""),
    ("ramp not pinned", '("ramp_s", PREREG_RULES["fixed_ramp_s"]), ', ""),
    ("transport not pinned", ', ("transport", PREREG_RULES["fixed_transport"])', ""),
    ("pair config not compared", "why = pair_config_differs(ra[r], rb[r], kind)", 'why = ""'),
    ("split pacer not pinned", 'sp = {"pacer": PREREG_RULES["split_pacer"]}', "sp = {}"),
    ("latency at or before submit accepted", "bad = [fr for fr in counted if by[fr] <= 0]", "bad = []"),
    ("latency of exactly 0 accepted", "bad = [fr for fr in counted if by[fr] <= 0]", "bad = [fr for fr in counted if by[fr] < 0]"),
    ("duplicate counted frames accepted", "if len(set(counted)) != len(counted) and", "if False and"),
    ("duplicate detail rows accepted", "if fr in seen and PREREG_RULES", "if False and PREREG_RULES"),
    ("counted frames without latency tolerated", "if missing or not counted:", "if not counted:"),
    ("tick runt margin", '(y - x) / 1e6 < per - PREREG_NUMBERS["runt_margin_ms"]', "(y - x) / 1e6 < per"),
    ("a GPU1_IN_VM run accepted", '"gpu1_in_vm": "invalid",', '"gpu1_in_vm": "ignored",'),
    ("the GPU1_IN_VM mark ignored", 'os.path.lexists(os.path.join(run, "GPU1_IN_VM"))', "False"),
    ("run-meta gpu1_in_vm ignored", 'meta.get("gpu1_in_vm", False) is not False', "False"),
    ("run-meta gpu1_in_vm read as truthy", 'meta.get("gpu1_in_vm", False) is not False', 'bool(meta.get("gpu1_in_vm"))'),
    ("GPU1 polling accepted", '"gpu1_nvml": "invalid",', '"gpu1_nvml": "ignored",'),
    ("missing run-meta accepted", '            return "run-meta.json missing or unreadable (GPU1 polling not recorded)"', '            pass'),
    ("gpu1_interval_ms read as falsy", "if not isinstance(p, int) or isinstance(p, bool) or p != 0:", "if p:"),
    ("gpu1_interval_ms false taken as 0", "if not isinstance(p, int) or isinstance(p, bool) or p != 0:", "if not isinstance(p, int) or p != 0:"),
    # amendment 3: guard.noise (NVIDIA flip-timeout noise) makes a run INVALID-noise, counted
    ("guard.noise accepted", '"guard_noise": "invalid",', '"guard_noise": "ignored",'),
    ("the guard.noise mark ignored", 'return os.path.lexists(os.path.join(run, "guard.noise"))', "return False"),
    ("an empty guard.noise accepted", 'return os.path.lexists(os.path.join(run, "guard.noise"))',
     'return os.path.isfile(os.path.join(run, "guard.noise")) and os.path.getsize(os.path.join(run, "guard.noise")) > 0'),
    ("noise runs not counted", "noise.extend(label(x) for x in (ra[r], rb[r]) if noise_run(x))", "pass"),
    ("only arm B's noise counted", "noise.extend(label(x) for x in (ra[r], rb[r]) if noise_run(x))",
     "noise.extend(label(x) for x in (rb[r],) if noise_run(x))"),
    ("noise counted in pairs never read", "        if len(got) == PAIRS:\n            break\n        if r > PAIRS + MAX_REPLACE:",
     "        if len(got) == PAIRS:\n            noise.extend(label(x) for x in (ra.get(r), rb.get(r)) if x and noise_run(x)); continue\n        if r > PAIRS + MAX_REPLACE:"),
    ("the noise line left out when N = 0", """    print(f"\\n{NOISE_LINE}: {len(noisy)}" """, """    noisy and print(f"\\n{NOISE_LINE}: {len(noisy)}" """),
    ("the noise line without the labels", """+ (f" ({', '.join(noisy)})" if noisy else ""))""", ")"),
    ("the verdict line without the noise count", """+ tail + f"; INVALID-noise runs: {res['noise']}")""", "+ tail)"),
    ("the simulated transport accepted in any run", 'if k == "transport" and have == "simulated" and ALLOW_SIM[0] and simulated_reasons(run, os.path.dirname(run)):',
     'if k == "transport" and have == "simulated":'),
]


def main():
    src = open(os.path.join(HERE, "p1b_report.py")).read()
    with tempfile.TemporaryDirectory() as tmp:
        for f in ("p1b_report.py", "test_report.py"):
            shutil.copy(os.path.join(HERE, f), tmp)

        def run(text):
            with open(os.path.join(tmp, "p1b_report.py"), "w") as f:
                f.write(text)
            p = subprocess.run([sys.executable, "-I", os.path.join(tmp, "test_report.py")], capture_output=True,
                               text=True, timeout=600)
            return p.returncode

        if run(src) != 0:
            print("the unmutated report does not pass test_report.py")
            return 1
        caught, survivors = 0, []
        for name, old, new in MUTANTS:
            if src.count(old) != 1:
                print(f"STALE mutant '{name}': its text occurs {src.count(old)} times")
                survivors.append(name)
                continue
            if run(src.replace(old, new)) == 0:
                print(f"SURVIVED '{name}'")
                survivors.append(name)
            else:
                caught += 1
        print(f"report mutants: {caught}/{len(MUTANTS)} caught")
        return 1 if survivors else 0


if __name__ == "__main__":
    sys.exit(main())
