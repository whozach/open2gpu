# SPDX-License-Identifier: MIT
"""Where the app keeps its files, never inside the repo.

Linux: the XDG base directories (~/.config, ~/.local/state, ~/.local/share, $XDG_RUNTIME_DIR).
Windows (not run there yet; docs/app-windows.md): %APPDATA%\\open2gpu for settings and profiles,
%LOCALAPPDATA%\\open2gpu\\state and \\data for runs and prefixes. An XDG variable that is set still wins
on both, so tests and portable setups can point the app anywhere.
"""
import os
from pathlib import Path

from .brand import APP_ID

# where each kind of folder lives: (XDG variable, Linux fallback under home, Windows variable, Windows sub-folder)
KINDS = {
    "config": ("XDG_CONFIG_HOME", ".config", "APPDATA", ""),
    "state": ("XDG_STATE_HOME", ".local/state", "LOCALAPPDATA", "state"),
    "data": ("XDG_DATA_HOME", ".local/share", "LOCALAPPDATA", "data"),
}


def is_windows():
    return os.name == "nt"


def _abs_env(var):
    v = os.environ.get(var)
    return Path(v) if v and os.path.isabs(v) else None


def base(kind):
    """The app's own folder of one kind (config | state | data)."""
    xdg, fallback, win_var, win_sub = KINDS[kind]
    p = _abs_env(xdg)
    if p is not None:
        return p / APP_ID
    if is_windows():
        w = _abs_env(win_var) or Path.home() / "AppData" / ("Roaming" if win_var == "APPDATA" else "Local")
        return w / APP_ID / win_sub if win_sub else w / APP_ID
    return Path.home() / fallback / APP_ID


def config_dir():
    return base("config")


def profiles_dir():
    return config_dir() / "profiles"


def settings_file():
    return config_dir() / "settings.toml"


def state_dir():
    return base("state")


def runs_dir():
    return state_dir() / "runs"


def data_dir():
    return base("data")


def prefixes_dir():
    return data_dir() / "prefixes"


def runtime_dir():
    v = os.environ.get("XDG_RUNTIME_DIR")
    if v:
        return Path(v)
    return state_dir() if is_windows() else Path("/tmp")


def local_socket(name):
    """The single-instance socket: a file in the runtime folder on Linux, a plain pipe name on Windows
    (Qt makes it \\\\.\\pipe\\<name>)."""
    return name if is_windows() else str(runtime_dir() / name)


def app_root():
    """tools/app (this package's parent)."""
    return Path(__file__).resolve().parent.parent


def repo_tools():
    return app_root().parent


def ensure():
    for d in (profiles_dir(), runs_dir(), prefixes_dir()):
        d.mkdir(parents=True, exist_ok=True)
