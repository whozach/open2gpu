# SPDX-License-Identifier: MIT
"""Per-game profiles and app settings as plain TOML files, and the profile -> environment mapping."""
import math
import os
import re
import shlex
import time
import tomllib
from dataclasses import dataclass, field, fields, asdict

from . import fileio, paths
from .strings import t

KINDS = ("wine", "native", "test")
CROSS = ("link", "staging")
PACERS = ("tick", "ema", "off")     # tick = default; ema = opt-in, chosen explicitly; off = no pacing
# message keys, read with t() where they are shown (the language can change after import: o2gapp/i18n.py)
PACER_LABEL_KEYS = {"tick": "pacer.label_tick", "ema": "pacer.label_ema", "off": "pacer.label_off"}
PACER_NOTE_KEYS = {"ema": "pacer.note_ema"}
PACER_LABELS = {k: t(v) for k, v in PACER_LABEL_KEYS.items()}
PACER_NOTES = {k: t(v) for k, v in PACER_NOTE_KEYS.items()}
SPLIT_RX = re.compile(r"^([1-9][0-9]?):([1-9][0-9]?)$")
# Variables the current render build does not read yet (shown as such in the editor).
RESERVED = ("O2G_PACING", "O2G_SPLIT_AUTO", "O2G_FRAMES_IN_FLIGHT")


@dataclass
class Profile:
    id: str = ""
    name: str = ""
    kind: str = "wine"
    exe: str = ""            # wine: path to the .exe
    command: str = ""        # native: command line
    args: str = ""           # extra arguments (shell-style quoting)
    workdir: str = ""        # default: the exe's folder
    wine: str = ""           # default: settings.wine
    prefix: str = ""         # default: an app-made prefix for this profile
    enabled: bool = True
    split: str = "2:3"
    split_auto: bool = False
    pacer: str = "tick"      # O2G_PACER: tick | ema | off
    pacer_hz: int = 0        # O2G_PACER_HZ for tick, 1..1000; 0 = auto (test: frame cap, else display refresh)
    frames_in_flight: int = 2
    cross: str = "link"
    hidden: bool = False
    hidden_size: str = "1280x720"
    test_frames: int = 600   # test: frames to render
    test_fps: int = 60       # test: frame cap (DXVK_FRAME_RATE), keeps the test light

    def to_dict(self):
        return asdict(self)


@dataclass
class Settings:
    dxvk_dlls: str = ""      # folder with our d3d11.dll and dxgi.dll (out/win64/bin)
    wine: str = ""           # default Wine binary, e.g. <proton>/files/bin/wine
    gamescope: str = "gamescope"
    smoke_exe: str = ""      # d3d11smoke.exe for the built-in test
    gpu1_pci: str = ""       # O2G_GPU1, empty = the render build picks
    gpu_guard: str = ""      # `<guard> pre|post <dir>` around every run; empty = $O2G_GPU_GUARD; "none" = off
    gpu_mode: str = "two"    # "two": GPU0 + GPU1 (Open2GPU splits frames); "one": GPU0 only (one_gpu())

    def to_dict(self):
        return asdict(self)


# ---------- TOML (flat tables only) ----------

def _toml_value(v):
    if isinstance(v, bool):
        return "true" if v else "false"
    if isinstance(v, int):
        return str(v)
    s = str(v).replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n")
    return f'"{s}"'


def dumps(d, header=None):
    out = [f"# {header}"] if header else []
    for k, v in d.items():
        out.append(f"{k} = {_toml_value(v)}")
    return "\n".join(out) + "\n"


def _coerce(cls, raw):
    """Build a dataclass from a dict, keeping only known keys with the right type. A value that cannot be one
    (an endless or not-a-number float, text with a NUL character, digits that are no number) keeps the default."""
    obj = cls()
    for f in fields(cls):
        if f.name not in raw:
            continue
        v, default = raw[f.name], getattr(obj, f.name)
        if isinstance(v, float) and not math.isfinite(v) or isinstance(v, str) and "\0" in v:
            continue
        if isinstance(default, bool):
            if isinstance(v, bool):
                setattr(obj, f.name, v)
        elif isinstance(default, int):
            if isinstance(v, (int, float)) and not isinstance(v, bool):
                setattr(obj, f.name, int(v))
            elif isinstance(v, str) and v.strip().lstrip("-").isdigit():
                try:
                    setattr(obj, f.name, int(v))
                except ValueError:          # digits int() does not take ("²"), or too many of them
                    pass
        elif isinstance(v, (str, int, float)) and not isinstance(v, bool):
            setattr(obj, f.name, str(v))
    return obj


def _atomic_write(path, text):
    fileio.atomic_write(path, text)


MAX_FILE = 256 * 1024           # a profile or settings file is a few hundred bytes


def read_toml(f):
    """The table in a profile or settings file. FileNotFoundError when there is none; fileio.Unreadable
    (with a plain .why) when it is not a readable TOML table."""
    text = fileio.read_text_safe(f, MAX_FILE)
    try:
        raw = tomllib.loads(text)
    except tomllib.TOMLDecodeError as e:
        raise fileio.Unreadable(t("file.bad_toml", error=e))
    except RecursionError:                 # nested too deep for the parser: not a profile or settings file
        raise fileio.Unreadable(t("file.bad_toml", error="nested too deep"))
    if not isinstance(raw, dict):
        raise fileio.Unreadable(t("file.not_table"))
    return raw


# ---------- profiles ----------

def slug(name):
    s = re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")
    return s[:40] or "game"


def unique_id(name, existing):
    base = slug(name)
    i, pid = 2, base
    while pid in existing:
        pid = f"{base}-{i}"
        i += 1
    return pid


def problems(p):
    """(field, message) pairs; field names the editor control that shows the message inline."""
    out = []
    if not p.name.strip():
        out.append(("name", t("field.name_empty")))
    if p.kind not in KINDS:
        out.append(("kind", t("field.kind_unknown", kind=p.kind)))
    if p.kind == "wine" and not p.exe.strip():
        out.append(("exe", t("field.choose_exe")))
    if p.kind == "native" and not p.command.strip():
        out.append(("command", t("field.enter_command")))
    if not SPLIT_RX.match(p.split):
        out.append(("split", t("field.split")))
    if not 1 <= p.frames_in_flight <= 4:
        out.append(("frames_in_flight", t("field.frames_in_flight")))
    if p.pacer not in PACERS:
        out.append(("pacer", t("field.pacer")))
    if not 0 <= p.pacer_hz <= 1000:
        out.append(("pacer_hz", t("field.pacer_hz")))
    if p.cross not in CROSS:
        out.append(("cross", t("field.cross")))
    if not re.match(r"^\d{2,5}x\d{2,5}$", p.hidden_size):
        out.append(("hidden_size", t("field.hidden_size")))
    if p.kind == "test" and not (1 <= p.test_frames <= 100000 and 1 <= p.test_fps <= 1000):
        out.append(("test_frames", t("field.test_limits")))
    for key, label, s in (("args", t("field.label_args"), p.args), ("command", t("field.label_command"), p.command)):
        try:
            shlex.split(s)
        except ValueError as e:
            out.append((key, t("field.quoting", label=label, error=e)))
    return out


def validate(p):
    """List of problems (empty = valid). Paths are checked for existence at launch, not here."""
    return [m for _, m in problems(p)]


def load_profiles():
    out = []
    d = paths.profiles_dir()
    if not fileio.is_dir(d):
        return out
    for f in fileio.glob(d, "*.toml"):
        try:
            raw = read_toml(f)
        except (OSError, ValueError):
            continue                       # broken: repair() moves it aside at start and says so
        p = _coerce(Profile, _migrate(raw))
        p.id = f.stem
        out.append(p)
    out.sort(key=lambda p: p.name.lower())
    return out


def _migrate(raw):
    """Older profiles had `pacing = true/false`: false becomes pacer "off", true the default (tick).
    An unknown pacer value falls back to the default."""
    raw = dict(raw)
    if "pacer" not in raw and raw.get("pacing") is False:
        raw["pacer"] = "off"
    raw.pop("pacing", None)
    if raw.get("pacer") not in (None,) + PACERS:
        raw.pop("pacer")
    return raw


def pacer_note(pacer):
    """The note shown next to a pacer choice ('' for none)."""
    return t(PACER_NOTE_KEYS[pacer]) if pacer in PACER_NOTE_KEYS else ""


def get_profile(pid):
    for p in load_profiles():
        if p.id == pid:
            return p
    return None


def save_profile(p):
    errs = validate(p)
    if errs:
        return errs
    if not re.match(r"^[a-z0-9][a-z0-9-]{0,47}$", p.id or ""):
        p.id = unique_id(p.name, {q.id for q in load_profiles()})
    d = p.to_dict()
    d.pop("id")
    _atomic_write(paths.profiles_dir() / f"{p.id}.toml", dumps(d, "Open2GPU game profile"))
    return []


def delete_profile(pid):
    if not re.match(r"^[a-z0-9][a-z0-9-]{0,47}$", pid):
        return False
    f = paths.profiles_dir() / f"{pid}.toml"
    if fileio.is_file(f):
        f.unlink()
        return True
    return False


def profile_from_dict(d):
    return _coerce(Profile, _migrate(d)) if d else Profile()


# ---------- settings ----------

def load_settings():
    f = paths.settings_file()
    try:
        return _coerce(Settings, read_toml(f))
    except (OSError, ValueError):
        return Settings()


def save_settings(s):
    _atomic_write(paths.settings_file(), dumps(s.to_dict(), "Open2GPU settings"))


# ---------- broken files ----------

def repair(stamp=None):
    """At app start: move a settings or profile file that cannot be read aside (to
    `<name>.broken-<time>`, kept for the user, not loaded) so the app starts with the rest, and remove
    temporary files a crash left behind. Returns [{file, why, kept_as}] for the toast and Health check."""
    stamp = stamp or time.strftime("%Y%m%d-%H%M%S")
    found = []
    cands = [paths.settings_file()]
    d = paths.profiles_dir()
    if fileio.is_dir(d):
        cands += fileio.glob(d, "*.toml")
    for f in cands:
        try:
            read_toml(f)
            continue
        except FileNotFoundError:
            continue
        except fileio.Unreadable as e:
            why = e.why
        except OSError as e:
            why = t("file.cannot_read", reason=e.strerror or e)
        dest = f.with_name(f"{f.name}.broken-{stamp}")
        n = 2
        while fileio.stat_of(dest, follow=False) is not None:
            dest = f.with_name(f"{f.name}.broken-{stamp}-{n}")
            n += 1
        try:
            os.replace(f, dest)
            kept = dest.name
        except OSError:
            kept = ""                      # left in place; loading skips it
        label = t("file.settings" if f == paths.settings_file() else "file.profile", name=f.name)
        found.append({"file": label, "why": why, "kept_as": kept})
    for folder in (paths.config_dir(), d):
        fileio.clean_temp(folder)
    return found


# ---------- environment ----------

# Variables the render build (the DXVK fork) reads, checked against its source (env::getEnvVar calls).
# The app sets only these, plus DXVK's own DXVK_CONFIG. Auto split is not read by the render build
# yet, so `split_auto` is saved and not sent. test/test_app.py checks this list against the fork
# source when O2G_FORK_SRC is set. The render build reads O2G_PACER / O2G_PACER_HZ in AFR mode only:
# tick holds presents on a grid only when O2G_PACER_HZ is set; ema is logged and holds nothing.
FORK_ENV = ("O2G_AFR", "O2G_SPLIT", "O2G_CROSS", "O2G_GPU1", "O2G_FRAMES_CSV", "O2G_PACER", "O2G_PACER_HZ")
NOT_IN_BUILD = {"split_auto": t("field.split_auto")}
PACER_BUILD = {"ema": t("pacer.ema_build")}


def tick_hz(p, display_hz=0):
    """Tick rate: the profile's own value, else the test's frame cap, else the display refresh; 0 = unknown."""
    if p.pacer_hz:
        return p.pacer_hz
    if p.kind == "test":
        return p.test_fps
    return int(round(display_hz)) if display_hz and display_hz > 0 else 0


def pacer_status(p, display_hz=0):
    """One line for the editor: what the pacer choice does with the current render build."""
    if not pacer_sent():
        return t("pacer.not_sent")
    if not p.enabled:
        return t("pacer.off")
    if p.pacer == "tick":
        hz = tick_hz(p, display_hz)
        if not hz:
            return t("pacer.no_rate")
        key = "pacer.grid_set" if p.pacer_hz else ("pacer.grid_test" if p.kind == "test" else "pacer.grid_display")
        return t(key, hz=hz)
    if p.pacer == "ema":
        return t("pacer.ema_build")
    return t("pacer.none")


def pacer_sent():
    return "O2G_PACER" in FORK_ENV


GPU_MODES = ("two", "one")


def one_gpu(s):
    """One-GPU mode: the machine is used with GPU0 alone. Two-GPU rendering (Open2GPU on) is refused at launch,
    GPU readings and checks look at GPU0 only and never read a file of another GPU."""
    return (getattr(s, "gpu_mode", "two") or "two").strip() == "one"


def render_env(p, s, frames_csv=None, under_wine=True, display_hz=0):
    """The variables our DXVK build reads for this profile (ordered). Off = nothing."""
    if not p.enabled:
        return {}
    env = {"O2G_AFR": "afr", "O2G_SPLIT": p.split, "O2G_CROSS": p.cross}
    if s.gpu1_pci.strip():
        env["O2G_GPU1"] = s.gpu1_pci.strip()
    if pacer_sent():
        env["O2G_PACER"] = p.pacer
        hz = tick_hz(p, display_hz) if p.pacer == "tick" else 0
        if hz:
            env["O2G_PACER_HZ"] = str(hz)
    # frames in flight = DXVK's own frame latency option (upstream DXVK reads it)
    env["DXVK_CONFIG"] = f"dxgi.maxFrameLatency = {p.frames_in_flight}"
    if frames_csv:
        env["O2G_FRAMES_CSV"] = str(frames_csv)
    return env
