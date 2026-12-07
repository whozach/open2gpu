"""Runs the app's CPU tests in Windows Python (tools/ci/app-tests-wine.sh): one line per test that did not
pass, the reasons for skips, then counts and RESULT PASS or RESULT FAIL.
SPDX-License-Identifier: MIT
"""
import collections
import os
import sys
import unittest

app = sys.argv[1]
sys.path[:0] = [app, os.path.join(app, "test")]
os.chdir(app)
suite = unittest.defaultTestLoader.loadTestsFromNames(sys.argv[2:])
with open(os.devnull, "w", encoding="utf-8") as null:
    r = unittest.TextTestRunner(verbosity=0, stream=null).run(suite)
for kind, items in (("FAIL", r.failures), ("ERROR", r.errors)):
    for test, tb in items:
        lines = [x.strip() for x in tb.strip().splitlines() if x.strip()]
        print(f"{kind} {test.id()}: {' | '.join(lines[-4:])[:400]}")
for test in r.unexpectedSuccesses:
    print(f"UNEXPECTED PASS {test.id()}: a known Windows gap passes now; remove its windows_gap mark")
for test, _ in r.expectedFailures:
    print(f"known gap {test.id()}")
for why, n in sorted(collections.Counter(why for _, why in r.skipped).items()):
    print(f"skipped {n}: {why}")
print(f"ran {r.testsRun}, failed {len(r.failures)}, errors {len(r.errors)}, skipped {len(r.skipped)}, "
      f"known gaps {len(r.expectedFailures)}, unexpected passes {len(r.unexpectedSuccesses)}")
ok = r.wasSuccessful() and not r.unexpectedSuccesses
print("RESULT " + ("PASS" if ok else "FAIL"))
sys.exit(0 if ok else 1)
