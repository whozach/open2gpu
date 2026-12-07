"""Run every app test with the home guard: python3 -m test.run (from tools/app). Exit 1 if a test fails or
if the real ~/.config/open2gpu, ~/.local/state/open2gpu or ~/.local/share/open2gpu changed."""
import sys
import unittest

from . import homeguard


def main(argv=None):
    names = (argv if argv else ["test.test_app", "test.test_backend"])
    before = homeguard.snapshot()
    suite = unittest.defaultTestLoader.loadTestsFromNames(names)
    ok = unittest.TextTestRunner(verbosity=1).run(suite).wasSuccessful()
    msg = homeguard.report(before, homeguard.snapshot())
    if msg:
        print(msg, file=sys.stderr)
        return 1
    print("home guard: the real app folders did not change", file=sys.stderr)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
