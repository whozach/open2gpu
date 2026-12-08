#!/usr/bin/env python3
"""CPU tests of the o2g_profile tool (docs/title-profiles.md) on fake run folders.

usage: python3 -I test_profile_cli.py PATH/TO/o2g_profile
The step F lines are copied from a real O2G_DETECT=1 run of d3d11smoke --history.
SPDX-License-Identifier: MIT
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

TOOL = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else None
HISTORY = (
    "info:  O2G: step F detection on (O2G_DETECT=1): logging reads of data only the other GPU has\n"
    "warn:  O2G: step F: GPU0 reads texture2d 1280x720 x1 format 28 mips 1 samples 1, bind 0x8 (3840 KiB) via PS SRV "
    "in frame 2; last written on GPU1 in frame 1: AFR reads stale data here\n"
    "info:  O2G: step F detection summary: 1 resources read on a GPU without their current contents; 118 of 120 "
    "frames had such reads; per frame avg 0.983333 reads (max 1), 3.6875 MiB\n")
PLAIN = (
    "info:  O2G: step F detection on (O2G_DETECT=1): logging reads of data only the other GPU has\n"
    "info:  O2G: step F detection summary: 0 resources read on a GPU without their current contents; 0 of 120 "
    "frames had such reads; per frame avg 0 reads (max 0), 0 MiB\n")
fails = 0
checks = 0


def check(cond, what):
    global fails, checks
    checks += 1
    if not cond:
        fails += 1
        print("FAIL", what)


def run(*args, env=None):
    p = subprocess.run([TOOL, *args], capture_output=True, text=True, timeout=60,
                       env={**{k: v for k, v in os.environ.items() if k != "O2G_TITLE_PROFILES"}, **(env or {})})
    return p.returncode, p.stdout + p.stderr


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def build(root, run_rel, out, *extra, id_="smoke-history", exe="d3d11smoke.exe", budget="4"):
    return run("build", "--runs-root", root, "--run", run_rel, "--id", id_, "--name", "d3d11smoke history",
               "--exe", exe, "--api", "d3d11", "--budget-mib", budget, "--tested", "2026-12-05", "--out", out, *extra)


def main():
    if not TOOL:
        print(__doc__)
        return 64
    with tempfile.TemporaryDirectory() as tmp:
        root = os.path.join(tmp, "runs")
        log = os.path.join(root, "p2", "history", "dxvk", "game_d3d11.log")
        write(log, HISTORY)
        write(os.path.join(root, "p2", "plain", "dxvk", "game_d3d11.log"), PLAIN)
        out = os.path.join(tmp, "titles.json")

        rc, o = build(root, "p2/history", out)
        check(rc == 0 and "afr allowed" in o, f"build allowed: {rc} {o}")
        doc = json.load(open(out))
        t = doc["titles"][0]
        check(doc["format"] == "open2gpu-title-profiles" and doc["version"] == 1, "header")
        check(t["afr"] == "allowed" and t["evidence"]["run"] == "p2/history", f"entry {t}")
        check(t["evidence"]["max_copy_mib"] == 3.751 and t["evidence"]["classes_seen"] == ["texture"], "evidence")
        check(t["evidence"]["simulated"] is False and t["evidence"]["uncleared_first_reads"] is None, "evidence flags")
        rc, o = run("check", out)
        check(rc == 0 and "1 allowed" in o, f"check: {rc} {o}")
        rc, o = run("check", out, "--runs-root", root)
        check(rc == 0 and "ok smoke-history" in o, f"check evidence: {rc} {o}")
        rc, o = run("decide", out, "--exe", "D3D11SMOKE.EXE", "--api", "d3d11")
        check(rc == 0 and o.startswith("afr on"), f"decide on: {o}")
        rc, o = run("decide", out, "--exe", "d3d11smoke.exe", "--api", "d3d12")
        check(rc == 0 and o.startswith("afr off: no title profile entry"), f"decide other api: {o}")

        # the render build's path: the file named by O2G_TITLE_PROFILES, nothing else
        rc, o = run("decide", "--exe", "d3d11smoke.exe", "--api", "d3d11", env={"O2G_TITLE_PROFILES": out})
        check(rc == 0 and o.startswith("afr on"), f"decide from env: {o}")
        rc, o = run("decide", "--exe", "d3d11smoke.exe", "--api", "d3d11")
        check(rc == 0 and o.startswith("afr off: no valid title profile file"), f"decide, env unset: {o}")
        rc, o = run("decide", "--exe", "d3d11smoke.exe", "--api", "d3d11", env={"O2G_TITLE_PROFILES": os.path.join(tmp, "none.json")})
        check(rc == 0 and o.startswith("afr off: no valid title profile file"), f"decide, file missing: {o}")
        # the evidence changed after the entry was written
        write(log, HISTORY + "info: one more line\n")
        rc, o = run("check", out, "--runs-root", root)
        check(rc == 1 and "MISMATCH" in o, f"edited log: {rc} {o}")
        write(log, HISTORY)
        # the evidence folder is gone
        moved = os.path.join(tmp, "moved")
        shutil.move(os.path.join(root, "p2", "history"), moved)
        rc, o = run("check", out, "--runs-root", root)
        check(rc == 2 and "MISSING" in o, f"missing evidence: {rc} {o}")
        shutil.move(moved, os.path.join(root, "p2", "history"))

        # merge: a second title, then the first rebuilt with a smaller budget (same id: replaced)
        rc, o = build(root, "p2/plain", out, "--into", out, id_="smoke-plain", exe="d3d11smoke-plain.exe", budget="none")
        check(rc == 0 and "merged smoke-plain: afr allowed" in o, f"merge: {rc} {o}")
        rc, o = build(root, "p2/history", out, "--into", out, budget="3")
        check(rc == 0 and "afr refused" in o and "3.751 MiB" in o, f"over budget: {rc} {o}")
        doc = json.load(open(out))
        check([t["id"] for t in doc["titles"]] == ["smoke-history", "smoke-plain"], "merged ids")
        check(doc["titles"][0]["afr"] == "refused" and doc["titles"][0]["reason"], "refused entry")
        rc, o = run("decide", out, "--exe", "d3d11smoke.exe", "--api", "d3d11")
        check(o.startswith("afr off: refused: step F"), f"decide refused: {o}")
        rc, o = run("check", out, "--runs-root", root)
        check(rc == 0 and o.count("ok smoke-") == 2, f"check both: {rc} {o}")

        # SIMULATED runs are never evidence: build writes nothing, check refuses the file
        before = open(out).read()
        for marker, text in (("SIMULATED", ""), ("summary.json", '{"simulated": true, "frames": 120}'),
                             ("run.json", '{"simulated": "yes"}')):
            p = os.path.join(root, "p2", "history", "sub", marker)
            write(p, text)
            rc, o = build(root, "p2/history", out, "--into", out)
            check(rc == 7 and "SIMULATED" in o, f"build simulated ({marker}): {rc} {o}")
            check(open(out).read() == before, f"nothing written ({marker})")
            rc, o = run("check", out, "--runs-root", root)
            check(rc == 7 and "REFUSED smoke-history" in o, f"check simulated ({marker}): {rc} {o}")
            os.unlink(p)
        write(os.path.join(root, "p2", "SIMULATED"), "")  # a marker on a parent folder below the root
        rc, o = build(root, "p2/plain", os.path.join(tmp, "x.json"))
        check(rc == 7 and not os.path.exists(os.path.join(tmp, "x.json")), f"parent marker: {rc} {o}")
        os.unlink(os.path.join(root, "p2", "SIMULATED"))
        # a profile that says simulated is invalid however it was made
        doc = json.load(open(out))
        doc["titles"][1]["evidence"]["simulated"] = True
        write(os.path.join(tmp, "sim.json"), json.dumps(doc))
        rc, o = run("check", os.path.join(tmp, "sim.json"))
        check(rc == 1 and "SIMULATED" in o, f"simulated flag: {rc} {o}")
        rc, o = run("decide", os.path.join(tmp, "sim.json"), "--exe", "d3d11smoke-plain.exe", "--api", "d3d11")
        check(rc == 1 and o.startswith("afr off: the profile file is invalid"), f"decide on invalid file: {o}")

        # unusable runs
        write(os.path.join(root, "p2", "none", "dxvk", "game_d3d11.log"), "info: DXVK: v2\n")
        rc, o = build(root, "p2/none", os.path.join(tmp, "y.json"))
        check(rc == 2 and "no step F output" in o, f"no detection: {rc} {o}")
        write(os.path.join(root, "p2", "cut", "dxvk", "game_d3d11.log"), HISTORY.split("info:  O2G: step F detection summary")[0])
        rc, o = build(root, "p2/cut", os.path.join(tmp, "y.json"))
        check(rc == 2 and "no summary" in o, f"cut log: {rc} {o}")
        rc, o = build(root, "p2/absent", os.path.join(tmp, "y.json"))
        check(rc == 2, f"absent run: {rc} {o}")
        # logical owners on one GPU (O2G_AFR=logical): diagnosis only, no entry
        write(os.path.join(root, "p2", "logical", "dxvk", "game_d3d11.log"),
              HISTORY + "info:  O2G: step F owners: logical\n")
        rc, o = build(root, "p2/logical", os.path.join(tmp, "y.json"))
        check(rc == 2 and "logical owners on one GPU" in o and not os.path.exists(os.path.join(tmp, "y.json")),
              f"logical owners: {rc} {o}")
        check(not os.path.exists(os.path.join(tmp, "y.json")), "nothing written for unusable runs")
        # an invalid --into file is left as it is
        bad = os.path.join(tmp, "bad.json")
        write(bad, '{"format": "open2gpu-title-profiles", "version": 1, "titles": [], "x": 1}')
        rc, o = build(root, "p2/history", bad, "--into", bad)
        check(rc == 1 and open(bad).read().endswith('"x": 1}'), f"invalid --into: {rc} {o}")
        # usage
        for args in (("--run", "../outside"), ("--run", "/abs/path"), ("--run", ".")):
            rc, o = run("build", "--runs-root", root, *args, "--id", "a", "--name", "a", "--exe", "a.exe",
                        "--api", "d3d11", "--budget-mib", "1", "--out", os.path.join(tmp, "z.json"))
            check(rc == 64, f"usage {args}: {rc} {o}")
        rc, o = build(root, "p2/history", os.path.join(tmp, "z.json"), budget="-1")
        check(rc == 64, f"negative budget: {rc}")
        rc, o = run("build", "--runs-root", root, "--run", "p2/history")
        check(rc == 64, "missing options")
        rc, o = run("check")
        check(rc == 64, "check without a file")
        rc, o = run("nope")
        check(rc == 64, "unknown command")
    print(f"profile tool: {checks} checks, {fails} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
