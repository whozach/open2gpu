# SPDX-License-Identifier: MIT
"""Run every app test with the home guard: python3 -m test.run (from tools/app). Exit 1 if a test fails or
if the real ~/.config/open2gpu, ~/.local/state/open2gpu or ~/.local/share/open2gpu changed.

The process ends with os._exit once the result is known: Qt objects a test left behind are then not torn
down by Python's last garbage collection, where PySide can free a parent before its child and crash
(seen with PySide6 6.12 and Python 3.14, after every test had passed)."""
import os
import sys
import unittest

from . import homeguard


def main(argv=None):
    names = (argv if argv else ["test.test_app", "test.test_titles", "test.test_gpu1_vm", "test.test_results", "test.test_one_gpu", "test.test_backend", "test.test_i18n", "test.test_e2e", "test.test_unlock_day", "test.test_windows_dryrun", "test.test_fuzz", "test.test_min_python"])
    before = homeguard.snapshot()
    suite = unittest.defaultTestLoader.loadTestsFromNames(names)
    result = unittest.TextTestRunner(verbosity=1).run(suite)
    ok = result.wasSuccessful()
    for test, why in result.skipped:                           # what did not run here, and why (CI logs)
        print(f"skipped: {test.id()}: {why}", file=sys.stderr)
    msg = homeguard.report(before, homeguard.snapshot())
    if msg:
        print(msg, file=sys.stderr)
        return 1
    print("home guard: the real app folders did not change", file=sys.stderr)
    return 0 if ok else 1


if __name__ == "__main__":
    code = main(sys.argv[1:])
    sys.stdout.flush()
    sys.stderr.flush()
    os._exit(code)
