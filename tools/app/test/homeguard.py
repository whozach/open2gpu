# SPDX-License-Identifier: MIT
"""Guard: the tests never touch the real user's app folders.

snapshot() records every file under the real ~/.config/open2gpu, ~/.local/state/open2gpu and
~/.local/share/open2gpu (path, size, modification time); changes() compares two snapshots. The real
home comes from the password database, so a test that changes $HOME or the XDG variables cannot
hide a write. On Windows the watched folders are %APPDATA%/open2gpu and %LOCALAPPDATA%/open2gpu, taken
from the shell's known folders (not the environment) for the same reason. Used by test/run.py and, for plain `python -m unittest test.<module>`, by test/__init__.py.
"""
import os
from pathlib import Path

APP_ID = "open2gpu"


def real_home():
    v = os.environ.get("O2G_HOMEGUARD_HOME")          # only for checking the guard itself
    if v:
        return Path(v)
    import pwd
    return Path(pwd.getpwuid(os.getuid()).pw_dir)


def _known_folder(guid):
    """A Windows known folder (FOLDERID_*) from the shell, whatever the environment says."""
    import ctypes
    from ctypes import wintypes
    import uuid

    class GUID(ctypes.Structure):
        _fields_ = [("data", ctypes.c_byte * 16)]
    g = GUID()
    ctypes.memmove(g.data, uuid.UUID(guid).bytes_le, 16)
    out = ctypes.c_wchar_p()
    if ctypes.windll.shell32.SHGetKnownFolderPath(ctypes.byref(g), 0, None, ctypes.byref(out)) != 0:
        raise OSError("SHGetKnownFolderPath failed")
    try:
        return Path(out.value)
    finally:
        ctypes.windll.ole32.CoTaskMemFree(out)


def watched(home=None):
    if home is None and os.name == "nt" and not os.environ.get("O2G_HOMEGUARD_HOME"):
        roaming = _known_folder("3EB685DB-65F9-4CF6-A03A-E3EF65729F3D")      # FOLDERID_RoamingAppData
        local = _known_folder("F1B32785-6FBA-4FCF-9D55-7B8E7F157091")        # FOLDERID_LocalAppData
        return [roaming / APP_ID, local / APP_ID]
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
