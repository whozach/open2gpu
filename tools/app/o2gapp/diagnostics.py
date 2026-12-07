"""Diagnostics bundle (Help -> Save diagnostics, `open2gpu diagnostics`): one folder and a zip of it
that a user can attach to an issue.

What goes in: versions (app, Python, Qt, kernel, OS, NVIDIA driver from /sys/module), the settings and
their checks, the health check, a summary of each profile (never its command line, arguments or paths),
the report of the newest run, its GPU guard files listed (small text ones copied), the GPU_STOP state,
and the end of the app's error log (errors.txt). Each part is made on its own: when one fails (the app
may be saving this after an error), the bundle says so for that part and keeps the others.

What never goes in: home paths, the user name, the host name, e-mail addresses, Steam IDs, values of
variables whose names look like accounts or secrets, Steam or game account files (none are read), and the
run's log. Every file is redacted with report.Scrubber, then the whole bundle is checked once more; if
anything personal is still found, the bundle is deleted and an error is raised (fail closed).

Read-only for the machine: file and sysfs reads only (the same as the health check). No program is
started, no NVML is loaded and no GPU or driver call is made.
"""
import os
import platform
import re
import shutil
import socket
import sys
import time
import zipfile
from pathlib import Path

from . import brand, checks, doctor, errors, launcher, paths, profiles, report

NOT_MEASURED = "not measured"
GUARD_COPY_MAX = 32 * 1024          # guard files at most this big are copied (redacted); others are listed
STOP_LINES = 20                     # lines of the GPU_STOP reason that are kept
ERROR_LINES = 400                   # lines of the error log that are kept
PROFILE_FIELDS = ("kind", "enabled", "split", "pacer", "pacer_hz", "frames_in_flight", "cross", "hidden")


class Leak(RuntimeError):
    """The final check found something personal; the bundle was not kept."""


def _rd(path, limit=4096):
    try:
        with open(path, "rb") as f:
            return f.read(limit).decode("utf-8", "replace").strip()
    except OSError:
        return ""


def _os_name():
    for line in _rd("/etc/os-release", 16384).splitlines():
        if line.startswith("PRETTY_NAME="):
            return line.split("=", 1)[1].strip().strip('"')
    return NOT_MEASURED


def _qt_versions():
    try:
        import PySide6
        from PySide6 import QtCore
        return PySide6.__version__, QtCore.qVersion()
    except Exception:
        return "not installed", "not installed"


def versions(sys_module=None):
    sys_module = sys_module or doctor.sys_module()
    pyside, qt = _qt_versions()
    nv = _rd(Path(sys_module, "nvidia", "version")) or "not loaded (or not an NVIDIA system)"
    return [
        ("Open2GPU app", brand.VERSION),
        ("Python", platform.python_version()),
        ("PySide6", pyside),
        ("Qt", qt),
        ("Kernel", platform.release()),
        ("Operating system", _os_name()),
        ("NVIDIA driver (kernel module)", nv),
        ("Render build (DXVK fork)", f"{NOT_MEASURED}: the DLLs carry no version file; see settings below"),
        ("Wine or Proton", f"{NOT_MEASURED}: the app does not start Wine to ask"),
    ]


class Bundle:
    def __init__(self, out_dir, scrub, sys_pci, sys_module, free_bytes):
        self.dir = out_dir
        self.sc = scrub
        self.sys_pci = sys_pci
        self.sys_module = sys_module
        self.free_bytes = free_bytes
        self.files = []

    def write(self, name, text):
        f = self.dir / name
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_text(self.sc.text(text) if not name.endswith(".md") else self._md(text))
        self.files.append(name)

    def _md(self, text):
        # a run report is already redacted against its run folder; scrub again for this machine
        return "\n".join(self.sc.text(line) for line in text.splitlines()) + "\n"

    def build(self):
        s = profiles.load_settings()
        for name, part in (("versions.txt", self._versions), ("settings.txt", self._settings),
                           ("health-check.txt", self._health), ("profiles.txt", self._profiles),
                           ("last-run.txt", self._last_run), ("gpu-stop.txt", self._stop),
                           ("errors.txt", self._errors)):
            try:
                part(s)
            except Exception as e:                 # one broken part never loses the others
                self.write(name, f"{name[:-4]}: not made ({e.__class__.__name__})\n")
        self.write("README.txt", README.format(app=brand.NAME, version=brand.VERSION,
                                               made=time.strftime("%Y-%m-%d %H:%M"),
                                               files="\n".join(f"  {f}" for f in sorted(set(self.files) | {"README.txt"}))))

    def _versions(self, s):
        self.write("versions.txt", "\n".join(f"{k}: {v}" for k, v in versions(self.sys_module)) + "\n")

    def _settings(self, s):
        sc = checks.check_settings(s, sys_pci=self.sys_pci)
        lines = []
        for k, v in s.to_dict().items():
            shown = self.sc.value(v) if v else "(empty)"
            c = sc.get(k)
            lines.append(f"{k} = {shown}" + (f"    [{c['state']}] {c['text']}" if c else ""))
        self.write("settings.txt", "\n".join(lines) + "\n")

    def _health(self, s):
        rows = doctor.run(s, sys_pci=self.sys_pci, free_bytes=self.free_bytes)
        self.write("health-check.txt", doctor.text(rows))

    def _profiles(self, s):
        out = []
        for i, p in enumerate(profiles.load_profiles(), 1):
            vals = ", ".join(f"{k}={getattr(p, k)}" for k in PROFILE_FIELDS)
            out.append(f"profile {i}: {p.name}\n  {vals}\n  command line, arguments and paths: not included")
        self.write("profiles.txt", ("\n".join(out) if out else "no profiles") + "\n")

    def _last_run(self, s):
        runs = launcher.list_runs(limit=1)
        if runs:
            rd = Path(runs[0]["dir"])
            try:
                self.write("last-run-report.md", report.build(rd))
            except (OSError, FileNotFoundError) as e:
                self.write("last-run.txt", f"newest run: report not made ({e.__class__.__name__})\n")
            self._guard_files(rd)
        else:
            self.write("last-run.txt", "no runs yet\n")

    def _stop(self, s):
        st = checks.stop_file_state(s)
        if st["set"]:
            reason = _rd(st["path"], 8192).splitlines()[:STOP_LINES]
            txt = "GPU_STOP: set (no GPU run starts)\nreason given in the file:\n" + \
                  ("\n".join("  " + r for r in reason) if reason else "  (empty)")
        else:
            txt = "GPU_STOP: " + ("not set" if st["path"] else "unknown (no GPU guard set)")
        self.write("gpu-stop.txt", txt + "\n")

    def _errors(self, s):
        t = errors.tail(ERROR_LINES)
        self.write("errors.txt", ("The end of the app's error log (newest last):\n" + t + "\n") if t.strip()
                   else "no errors logged\n")

    def _guard_files(self, rd):
        lines = []
        for f in sorted(rd.iterdir()):
            if not (f.is_file() and f.name.startswith("guard")):
                continue
            size = f.stat().st_size
            copied = False
            if size <= GUARD_COPY_MAX:
                try:
                    text = f.read_bytes().decode("utf-8")
                    self.write(f"guard/{f.name}", text)
                    copied = True
                except (OSError, UnicodeDecodeError):
                    pass
            lines.append(f"{f.name}  {size} bytes  " + ("copied (redacted) into guard/" if copied
                                                        else "not copied (large or not text)"))
        self.write("guard-files.txt", ("GPU guard files of the newest run:\n" + "\n".join(lines)) if lines
                   else "the newest run has no GPU guard files\n")


README = """{app} diagnostics ({version}), made {made}

Attach the zip to an issue. Personal details are replaced: home paths and other paths become a
name and a short hash, the user and host names become <user> and <host>, e-mail addresses,
Steam IDs and account-like variable values are removed. Profiles are summarised without their
command lines or paths. No Steam or game account file is read. The run log is not included.
errors.txt is the end of the app's own error log (Python and QML errors), redacted the same way.

Files:
{files}
"""


def leaks(folder, home=None, user=None, host=None):
    """[(file, what)] for anything personal still in the bundle's text files."""
    home = str(home if home is not None else Path.home())
    words = [("home path", re.compile(re.escape(home.rstrip("/")) + r"(?:/|\b)"))] if len(home) > 1 else []
    for label, w in (("user name", user), ("host name", host)):
        if w and len(w) > 2:
            words.append((label, re.compile(rf"\b{re.escape(w)}\b")))
    words += [("e-mail address", report.EMAIL_RX), ("Steam ID", report.STEAMID_RX)]
    out = []
    for f in sorted(Path(folder).rglob("*")):
        if not f.is_file():
            continue
        t = f.read_text(errors="replace")
        for label, rx in words:
            if rx.search(t):
                out.append((str(f.relative_to(folder)), label))
    return out


def make(out_root=None, zip_it=True, home=None, user=None, host=None,
         sys_pci=None, sys_module=None, free_bytes=None):
    """Write the bundle; returns the zip path (or the folder when zip_it is False). Raises Leak."""
    root = Path(out_root) if out_root else paths.state_dir() / "diagnostics"
    stamp = time.strftime("%Y%m%d-%H%M%S")
    folder = root / f"{brand.APP_ID}-diagnostics-{stamp}"
    n = 2
    while folder.exists() or folder.with_suffix(".zip").exists():
        folder = root / f"{brand.APP_ID}-diagnostics-{stamp}-{n}"
        n += 1
    folder.mkdir(parents=True)
    home = str(home if home is not None else Path.home())
    if user is None:
        try:
            import getpass
            user = getpass.getuser()
        except (OSError, KeyError):
            user = ""
    host = host if host is not None else socket.gethostname()
    sc = report.Scrubber(None, home=home, user=user, host=host, keep_system=True)
    sys_pci, sys_module = sys_pci or doctor.sys_pci(), sys_module or doctor.sys_module()
    try:
        Bundle(folder, sc, sys_pci, sys_module, free_bytes).build()
        found = leaks(folder, home, user, host)
        if found:
            raise Leak("personal details left in " + ", ".join(f"{f} ({w})" for f, w in found[:5]))
    except BaseException:
        shutil.rmtree(folder, ignore_errors=True)
        raise
    if not zip_it:
        return folder
    z = folder.with_suffix(".zip")
    with zipfile.ZipFile(z, "w", zipfile.ZIP_DEFLATED) as zf:
        for f in sorted(folder.rglob("*")):
            if f.is_file():
                zf.write(f, f"{folder.name}/{f.relative_to(folder)}")
    return z


if __name__ == "__main__":      # pragma: no cover
    print(make())
    sys.exit(0)
