"""Where the app keeps its files (XDG base directories, never inside the repo)."""
import os
from pathlib import Path

from .brand import APP_ID


def _xdg(var, fallback):
    v = os.environ.get(var)
    return Path(v) if v and os.path.isabs(v) else Path.home() / fallback


def config_dir():
    return _xdg("XDG_CONFIG_HOME", ".config") / APP_ID


def profiles_dir():
    return config_dir() / "profiles"


def settings_file():
    return config_dir() / "settings.toml"


def state_dir():
    return _xdg("XDG_STATE_HOME", ".local/state") / APP_ID


def runs_dir():
    return state_dir() / "runs"


def data_dir():
    return _xdg("XDG_DATA_HOME", ".local/share") / APP_ID


def prefixes_dir():
    return data_dir() / "prefixes"


def runtime_dir():
    v = os.environ.get("XDG_RUNTIME_DIR")
    return Path(v) if v else Path("/tmp")


def app_root():
    """tools/app (this package's parent)."""
    return Path(__file__).resolve().parent.parent


def repo_tools():
    return app_root().parent


def ensure():
    for d in (profiles_dir(), runs_dir(), prefixes_dir()):
        d.mkdir(parents=True, exist_ok=True)
