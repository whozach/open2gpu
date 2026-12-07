"""Guard: the tests never touch the real user's app folders.

snapshot() records every file under the real ~/.config/open2gpu, ~/.local/state/open2gpu and
~/.local/share/open2gpu (path, size, modification time); changes() compares two snapshots. The real
home comes from the password database, so a test that changes $HOME or the XDG variables cannot
hide a write. Used by test/run.py and, for plain `python -m unittest test.<module>`, by test/__init__.py.
"""
import os
import pwd
from pathlib import Path

APP_ID = "open2gpu"


def real_home():
    v = os.environ.get("O2G_HOMEGUARD_HOME")          # only for checking the guard itself
    return Path(v) if v else Path(pwd.getpwuid(os.getuid()).pw_dir)


def watched(home=None):
    h = Path(home) if home else real_home()
    return [h / ".config" / APP_ID, h / ".local" / "state" / APP_ID, h / ".local" / "share" / APP_ID]


def snapshot(home=None):
    out = {}
    for root in watched(home):
        if not root.exists():
            continue
        out[str(root)] = ("dir", 0, 0)
        for dirpath, dirnames, filenames in os.walk(root):
            for n in dirnames + filenames:
                p = Path(dirpath, n)
                try:
                    st = p.lstat()
                except OSError:
                    continue
                out[str(p)] = ("dir" if p.is_dir() else "file", st.st_size, st.st_mtime_ns if not p.is_dir() else 0)
    return out


def changes(before, after):
    """['added <path>', 'removed <path>', 'changed <path>'] (sorted)."""
    out = [f"added {p}" for p in after if p not in before]
    out += [f"removed {p}" for p in before if p not in after]
    out += [f"changed {p}" for p in before if p in after and before[p] != after[p]]
    return sorted(out)


def report(before, after):
    c = changes(before, after)
    if not c:
        return ""
    return ("TESTS CHANGED THE REAL APP FOLDERS (a test or script did not use a temporary home):\n  "
            + "\n  ".join(c[:40]) + ("\n  ..." if len(c) > 40 else ""))
