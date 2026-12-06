"""Export one run folder as a Markdown report that can be shared.

The report holds what the run used and what it measured, and says "not measured" where the app has
no number. It never contains a personal path: paths inside the run folder are shown relative to it,
every other path as its last part plus a short hash (`DemoGame.exe #1a2b3c4d`), and the user name
and host name are replaced. Reads files only; nothing is started.
"""
import getpass
import hashlib
import os
import re
import socket
import time
from pathlib import Path

from . import brand, launcher, live

RUN_FOLDER = launcher.RUN_FOLDER
NOT_MEASURED = "not measured"
PATH_RX = re.compile(r"(?<![\w<>])(?:~|/)[^\s'\"<>|;,=()\[\]`]*")
# GPU readings the app shows live but does not keep per run (the bench runner logs them)
GPU_FIELDS = ("GPU load", "VRAM used", "Power", "Temperature", "PCIe traffic", "PCIe link during the run")


def short_hash(text):
    return hashlib.sha256(text.encode("utf-8", "replace")).hexdigest()[:8]


EMAIL_RX = re.compile(r"[A-Za-z0-9._%+-]+@[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*\.[A-Za-z]{2,}")
STEAMID_RX = re.compile(r"\b7656119\d{10}\b")                     # SteamID64
# NAME=value where the name smells of an account or a secret: the value is dropped
SECRET_VAR_RX = re.compile(r"\b([A-Za-z0-9_]*?(?:STEAM|TOKEN|PASS|SECRET|LOGIN|ACCOUNT|AUTH|COOKIE|"
                           r"SESSION|APIKEY|API_KEY)[A-Za-z0-9_]*)=(\S+)", re.IGNORECASE)
SYSTEM_PREFIXES = ("/usr/", "/bin/", "/sbin/", "/lib/", "/lib64/", "/etc/", "/sys/", "/proc/", "/dev/")


class Scrubber:
    """Replaces personal details in text: run folder -> <run folder>, other paths -> name #hash,
    e-mail addresses, Steam IDs and account-like variable values -> placeholders.
    run_dir may be None (no run folder); keep_system keeps system paths such as /usr/bin/x as they are."""

    def __init__(self, run_dir, home=None, user=None, host=None, keep_system=False):
        self.keep_system = keep_system
        self.run_dir = str(Path(run_dir)) if run_dir is not None else None
        self.home = str(home if home is not None else Path.home())
        try:
            self.user = user if user is not None else getpass.getuser()
        except (OSError, KeyError):
            self.user = ""
        self.host = host if host is not None else socket.gethostname()

    def path(self, p):
        p = str(p)
        if not p:
            return p
        if self.run_dir and (p == self.run_dir or p.startswith(self.run_dir + "/")):
            return RUN_FOLDER + p[len(self.run_dir):]
        full = os.path.expanduser(p) if p.startswith("~") else p
        if self.keep_system and full.startswith(SYSTEM_PREFIXES) and not self._personal(full):
            return full
        name = Path(full.rstrip("/")).name or "/"
        return f"{name} #{short_hash(full)}"

    def _personal(self, s):
        return any(w and len(w) > 2 and re.search(rf"\b{re.escape(w)}\b", s) for w in (self.user, self.host))

    def text(self, s):
        s = str(s)
        s = SECRET_VAR_RX.sub(lambda m: f"{m.group(1)}=<removed>", s)
        s = EMAIL_RX.sub("<e-mail>", s)
        s = STEAMID_RX.sub("<steam id>", s)
        if self.run_dir:
            s = s.replace(self.run_dir, RUN_FOLDER)
        s = PATH_RX.sub(lambda m: self.path(m.group(0)) if len(m.group(0)) > 1 else m.group(0), s)
        for word, repl in ((self.user, "<user>"), (self.host, "<host>")):
            if word and len(word) > 2:
                s = re.sub(rf"\b{re.escape(word)}\b", repl, s)
        return s

    def value(self, v):
        """An env value: a whole path is hashed as one (paths may contain spaces)."""
        v = str(v)
        if EMAIL_RX.search(v) or STEAMID_RX.search(v):
            return self.text(v)
        if v.startswith(("/", "~")) and "\n" not in v:
            return self.path(v)
        return self.text(v)


def _read_env(run_dir):
    out = []
    try:
        for line in (Path(run_dir) / "env.txt").read_text().splitlines():
            if "=" in line:
                k, v = line.split("=", 1)
                out.append((k, v))
    except OSError:
        pass
    return out


def _fmt_time(t):
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(t)) if t else NOT_MEASURED


def _fmt_dur(rec):
    a, b = rec.get("started"), rec.get("ended")
    if not a or not b:
        return NOT_MEASURED
    s = int(max(0, b - a))
    return f"{s // 60}:{s % 60:02d} (m:ss)"


def _rc(v):
    return NOT_MEASURED if v is None else str(v)


def _guard_text(rec):
    if not rec.get("guard"):
        return "no GPU guard was set for this run"
    pre, post = rec.get("guard_pre_rc"), rec.get("guard_rc")
    out = f"pre rc {_rc(pre)}, post rc {_rc(post)}"
    if post is not None and post >= 3:
        out += " (STOP: all GPU work stops until the cause is found)"
    elif post == 2:
        out += " (correctable PCIe errors were logged)"
    return out


def build(run_dir, scrub=None):
    """The Markdown report for one run folder (str). Raises FileNotFoundError without run.json."""
    run_dir = Path(run_dir)
    rec = launcher.read_record(run_dir)
    if rec is None:
        raise FileNotFoundError(f"no run.json in {run_dir.name}")
    sc = scrub or Scrubber(run_dir)
    env = _read_env(run_dir)
    envd = dict(env)
    fs = rec.get("frame_summary")
    if fs is None and rec.get("frames_csv") and os.path.exists(rec["frames_csv"]):
        fs = live.frame_summary(rec["frames_csv"])
    fs = fs or {}
    pacer_line = rec.get("pacer_result")
    if pacer_line is None:
        pacer_line = launcher.pacer_from_logs(run_dir)

    L = [f"# {brand.NAME} run report", ""]
    L += [f"Run `{rec.get('id', run_dir.name)}` of profile **{sc.text(rec.get('profile_name', '?'))}**.",
          f"Made by the {brand.NAME} app {brand.VERSION}. Paths are shown relative to the run folder or as "
          "a name with a short hash; no personal paths.", ""]

    L += ["## Result", "", "| | |", "|---|---|"]
    L.append(f"| State | {rec.get('state', '?')}{' (stopped by the user)' if rec.get('stopped_by_user') else ''} |")
    if rec.get("refused"):
        L.append(f"| Refused | {sc.text(rec['refused'])} |")
    L.append(f"| Exit code | {_rc(rec.get('exit_code'))} |")
    L.append(f"| Started | {_fmt_time(rec.get('started'))} |")
    L.append(f"| Duration | {_fmt_dur(rec)} |")
    L.append(f"| GPU guard | {_guard_text(rec)} |")
    L.append("")

    L += ["## Settings used", "", "| | |", "|---|---|"]
    L.append(f"| Kind | {rec.get('kind', '?')}{', hidden (headless gamescope)' if rec.get('hidden') else ''} |")
    L.append(f"| Two-GPU rendering | {'on' if rec.get('enabled') else 'off'} |")
    if rec.get("enabled"):
        L.append(f"| Split (GPU0 : GPU1) | {envd.get('O2G_SPLIT', rec.get('split', NOT_MEASURED))} |")
        L.append(f"| Frame copy | {envd.get('O2G_CROSS', NOT_MEASURED)} |")
        hz = envd.get("O2G_PACER_HZ")
        L.append(f"| Pacer | {envd.get('O2G_PACER', 'not sent')}{f' at {hz} Hz' if hz else ''} |")
        cfg = envd.get("DXVK_CONFIG", "")
        L.append(f"| DXVK config | {sc.text(cfg) if cfg else 'none'} |")
    L.append("")
    if env:
        L += ["Variables the app set:", "", "```"]
        L += [f"{k}=<removed>" if SECRET_VAR_RX.match(f"{k}=x") else f"{k}={sc.value(v)}" for k, v in env]
        L += ["```", ""]

    L += ["## Pacer", ""]
    L.append(f"Render build said: `{sc.text(pacer_line)}`" if pacer_line else
             f"Pacer result: {NOT_MEASURED} (the render build wrote no pacer line).")
    L.append("")

    L += ["## Frames", ""]
    if fs.get("avg_fps") is not None:
        L += ["| | |", "|---|---|",
              f"| Frames | {fs['frames']} |",
              f"| Average FPS | {fs['avg_fps']:.1f} |",
              f"| 1 % low FPS | {fs['low1_fps']:.1f} (from the 99th-percentile frame time) |",
              f"| Worst frame time | {fs['max_ms']:.1f} ms |"]
        share = fs.get("share") or []
        if share:
            L.append("| GPU share | " + " / ".join(f"GPU{x['gpu']} {x['pct']:.0f} %" for x in share) + " |")
        else:
            L.append(f"| GPU share | {NOT_MEASURED} (the frame log has no GPU column) |")
        L.append("")
        L.append("Frame times are present-to-present times from the run's frame log (frames.csv), written "
                 "by the render build. They are not display scan-out times.")
    elif fs.get("frames"):
        L.append(f"Only {fs['frames']} frame logged: frame rate {NOT_MEASURED}.")
    else:
        why = ("Open2GPU was off for this run" if not rec.get("enabled") and rec.get("kind") != "test"
               else "the render build wrote no frame log")
        L.append(f"Frame rate, 1 % low, worst frame time and GPU share: {NOT_MEASURED} ({why}).")
    L.append("")

    L += ["## Not measured by the app", ""]
    L.append(", ".join(GPU_FIELDS) + f": {NOT_MEASURED}. The app shows GPU readings live but does not keep "
             "them per run; use the bench runner (`tools/bench`) for logged GPU data.")
    L.append("")

    files = sorted(p.name for p in run_dir.iterdir() if p.is_file() and p.name != "report.md")
    guard_files = [f for f in files if f.startswith("guard")]
    L += ["## Files in the run folder", ""]
    L.append(", ".join(f"`{f}`" for f in files) if files else "none")
    if guard_files:
        L.append("")
        L.append("GPU guard files (kept for review, not copied here): " + ", ".join(f"`{f}`" for f in guard_files))
    L.append("")
    return "\n".join(L)


def export(run_dir):
    """Write report.md into the run folder; returns its path."""
    text = build(run_dir)
    out = Path(run_dir) / "report.md"
    tmp = out.with_suffix(".md.tmp")
    tmp.write_text(text)
    os.replace(tmp, out)
    return out


def find_run(ref):
    """A run folder from a run id or a path; None if there is no such run."""
    p = Path(ref).expanduser()
    if (p / "run.json").is_file():
        return p
    from . import paths
    q = paths.runs_dir() / ref
    return q if re.match(r"^[\w.-]+$", ref) and (q / "run.json").is_file() else None
