# SPDX-License-Identifier: MIT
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

from . import brand, fileio, launcher, live
from .strings import t

RUN_FOLDER = launcher.RUN_FOLDER
NOT_MEASURED = t("common.not_measured")
PATH_RX = re.compile(r"(?<![\w<>])(?:~|/)[^\s'\"<>|;,=()\[\]`]*")
# GPU readings the app shows live but does not keep per run (the bench runner logs them)
GPU_FIELDS = tuple(t(k) for k in ("rpt.gpu_load", "rpt.vram_used", "rpt.power", "rpt.temperature", "rpt.pcie_traffic",
                                   "rpt.pcie_link"))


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
        for line in (Path(run_dir) / "env.txt").read_text(encoding="utf-8", errors="replace").splitlines():
            if "=" in line:
                k, v = line.split("=", 1)
                out.append((k, v))
    except OSError:
        pass
    return out


def _fmt_time(when):
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(when)) if when else NOT_MEASURED


def _fmt_dur(rec):
    a, b = rec.get("started"), rec.get("ended")
    if not a or not b:
        return NOT_MEASURED
    s = int(max(0, b - a))
    return t("rpt.duration", minutes=s // 60, seconds=f"{s % 60:02d}")


def _rc(v):
    return NOT_MEASURED if v is None else str(v)


def _guard_text(rec):
    if not rec.get("guard"):
        return t("rpt.no_guard")
    pre, post = rec.get("guard_pre_rc"), rec.get("guard_rc")
    key = "rpt.guard_stop" if post is not None and post >= 3 else "rpt.guard_pcie" if post == 2 else "rpt.guard"
    return t(key, pre=_rc(pre), post=_rc(post))


def _simulated(rec, run_dir):
    """A simulated run (docs/rehearsal.md): "simulated": true in run.json, or a SIMULATED file in the
    run folder (o2g_simrun writes one next to its frame files)."""
    return rec.get("simulated") is True or (Path(run_dir) / "SIMULATED").exists()


def build(run_dir, scrub=None):
    """The Markdown report for one run folder (str). Raises FileNotFoundError without run.json."""
    run_dir = Path(run_dir)
    rec = launcher.read_record(run_dir)
    if rec is None:
        raise FileNotFoundError(t("rpt.no_record", run=run_dir.name))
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

    def row(key, value):
        return f"| {t(key)} | {value} |"

    sim = _simulated(rec, run_dir)
    L = ["# " + t("rpt.title", app=brand.NAME), ""]
    if sim:
        L += [t("rpt.simulated"), ""]
    L += [t("rpt.intro_run", run=rec.get("id", run_dir.name), profile=sc.text(rec.get("profile_name", "?"))),
          t("rpt.intro_made", app=brand.NAME, version=brand.VERSION), ""]

    L += ["## " + t("rpt.h_result"), "", "| | |", "|---|---|"]
    state = rec.get("state", "?")
    if sim:
        L.append(row("rpt.simulated_row", t("rpt.simulated_value")))
    L.append(row("rpt.state", t("rpt.state_by_user", state=state) if rec.get("stopped_by_user") else state))
    if rec.get("refused"):
        L.append(row("rpt.refused", sc.text(rec["refused"])))
    L.append(row("rpt.exit_code", _rc(rec.get("exit_code"))))
    L.append(row("rpt.started", _fmt_time(rec.get("started"))))
    L.append(row("rpt.duration_label", _fmt_dur(rec)))
    L.append(row("rpt.guard_label", _guard_text(rec)))
    L.append("")

    L += ["## " + t("rpt.h_settings"), "", "| | |", "|---|---|"]
    kind = rec.get("kind", "?")
    L.append(row("rpt.kind", t("rpt.kind_hidden", kind=kind) if rec.get("hidden") else kind))
    L.append(row("rpt.two_gpu", t("rpt.on") if rec.get("enabled") else t("rpt.off")))
    if rec.get("enabled"):
        L.append(row("rpt.split", envd.get("O2G_SPLIT", rec.get("split", NOT_MEASURED))))
        L.append(row("rpt.cross", envd.get("O2G_CROSS", NOT_MEASURED)))
        hz, pacer = envd.get("O2G_PACER_HZ"), envd.get("O2G_PACER", t("rpt.not_sent"))
        L.append(row("rpt.pacer", t("rpt.pacer_at", pacer=pacer, hz=hz) if hz else pacer))
        cfg = envd.get("DXVK_CONFIG", "")
        L.append(row("rpt.dxvk_config", sc.text(cfg) if cfg else t("rpt.none")))
    L.append("")
    if env:
        L += [t("rpt.variables"), "", "```"]
        L += [f"{k}=<removed>" if SECRET_VAR_RX.match(f"{k}=x") else f"{k}={sc.value(v)}" for k, v in env]
        L += ["```", ""]

    L += ["## " + t("rpt.h_pacer"), ""]
    L.append(t("rpt.pacer_said", line=sc.text(pacer_line)) if pacer_line else t("rpt.pacer_none"))
    L.append("")

    L += ["## " + t("rpt.h_frames"), ""]
    if fs.get("avg_fps") is not None:
        L += ["| | |", "|---|---|",
              row("rpt.frames", fs["frames"]),
              row("rpt.avg_fps", f"{fs['avg_fps']:.1f}"),
              row("rpt.low1", t("rpt.low1_value", fps=f"{fs['low1_fps']:.1f}")),
              row("rpt.worst", t("rpt.worst_value", ms=f"{fs['max_ms']:.1f}"))]
        share = fs.get("share") or []
        if share:
            L.append(row("rpt.share", " / ".join(t("rpt.share_part", gpu=x["gpu"], pct=f"{x['pct']:.0f}")
                                                for x in share)))
        else:
            L.append(row("rpt.share", t("rpt.share_none")))
        L.append("")
        L.append(t("rpt.frames_note"))
    elif fs.get("frames"):
        L.append(t("rpt.one_frame", frames=fs["frames"]))
    else:
        why = (t("rpt.why_off") if not rec.get("enabled") and rec.get("kind") != "test" else t("rpt.why_no_log"))
        L.append(t("rpt.frames_none", why=why))
    L.append("")

    L += ["## " + t("rpt.h_not_kept"), ""]
    L.append(t("rpt.not_kept", fields=", ".join(GPU_FIELDS)))
    L.append("")

    files = sorted(p.name for p in run_dir.iterdir() if p.is_file() and p.name != "report.md")
    guard_files = [f for f in files if f.startswith("guard")]
    L += ["## " + t("rpt.h_files"), ""]
    L.append(", ".join(f"`{f}`" for f in files) if files else t("rpt.none"))
    if guard_files:
        L.append("")
        L.append(t("rpt.guard_files", files=", ".join(f"`{f}`" for f in guard_files)))
    L.append("")
    return "\n".join(L)


def export(run_dir):
    """Write report.md into the run folder; returns its path."""
    text = build(run_dir)
    out = Path(run_dir) / "report.md"
    fileio.atomic_write(out, text)
    return out


def find_run(ref):
    """A run folder from a run id or a path; None if there is no such run."""
    p = Path(ref).expanduser()
    if (p / "run.json").is_file():
        return p
    from . import paths
    q = paths.runs_dir() / ref
    return q if re.match(r"^[\w.-]+$", ref) and (q / "run.json").is_file() else None
