# SPDX-License-Identifier: MIT
"""Launch refusals: Steam libraries, anti-cheat games, missing files. Each rule returns a plain message."""
import os
from pathlib import Path

from .strings import t

# Folder or file names that mark an anti-cheat game (checked in the game folder and two levels up).
ANTICHEAT_MARKERS = (
    "easyanticheat", "easyanticheat_eos", "battleye", "beclient.dll", "beclient_x64.dll",
    "start_protected_game.exe", "eaanticheat", "eaanticheat.gameservice.exe", "vanguard", "vgk.sys",
    "riot client", "faceit", "xigncode", "nprotect", "gameguard", "mhyprot", "ace-base.sys",
    "anticheatexpert", "punkbuster", "pnkbstra.exe", "overwatch",
)
# Path parts that mean "this belongs to Steam": never launched from or written into.
STEAM_PARTS = ("steamapps", "compatdata", ".steam", "steamlibrary")


def _parts(path):
    return [x.lower() for x in Path(path).parts]


def in_steam(path):
    if not path:
        return False
    return any(p in _parts(Path(path).expanduser()) for p in STEAM_PARTS)


def anticheat_marker(game_dir):
    """Name of the first anti-cheat marker found near the game, or None."""
    d = Path(game_dir)
    if any("overwatch" in part for part in _parts(d)):
        return "overwatch"
    for _ in range(3):
        try:
            names = [n.lower() for n in os.listdir(d)]
        except OSError:
            names = []
        for n in names:
            for m in ANTICHEAT_MARKERS:
                if n == m or n.startswith(m):
                    return n
        if d.parent == d:
            break
        d = d.parent
    return None


def check_fields(profile, settings, wine_bin):
    """(field, message) pairs for launch blockers; 'settings' = fix it on the Settings page."""
    p, s = profile, settings
    out = []
    if p.kind == "wine":
        exe = Path(p.exe).expanduser()
        if not p.exe.strip():
            pass                                   # profiles.problems() already says "choose the .exe"
        elif in_steam(exe):
            out.append(("exe", t("safety.steam_game")))
        elif not exe.is_file():
            out.append(("exe", t("safety.no_exe", path=exe)))
        else:
            m = anticheat_marker(exe.parent)
            if m:
                out.append(("exe", t("safety.anticheat", marker=m)))
        if p.prefix and in_steam(p.prefix):
            out.append(("prefix", t("safety.steam_prefix")))
    if p.kind in ("wine", "test"):
        key = "wine" if p.wine else "settings"
        if not wine_bin:
            out.append(("settings", t("safety.no_wine")))
        elif not Path(wine_bin).expanduser().is_file():
            out.append((key, t("safety.wine_missing", path=wine_bin)))
        if p.enabled or p.kind == "test":
            dl = Path(s.dxvk_dlls).expanduser() if s.dxvk_dlls else None
            if not dl or not (dl / "d3d11.dll").is_file() or not (dl / "dxgi.dll").is_file():
                out.append(("settings", t("safety.no_dlls")))
    if p.kind == "test":
        if not s.smoke_exe or not Path(s.smoke_exe).expanduser().is_file():
            out.append(("settings", t("safety.no_smoke")))
    if p.kind == "native":
        low = p.command.lower()
        if "steam" in low.split("/")[-1:] or any(w in ("steam", "steam-runtime") for w in low.split()):
            out.append(("command", t("safety.steam_command")))
        if any(m in low for m in ("overwatch",)):
            out.append(("command", t("safety.anticheat_command")))
        if p.workdir and not Path(p.workdir).expanduser().is_dir():
            out.append(("workdir", t("safety.no_workdir", path=p.workdir)))
    if p.hidden or p.kind == "test":
        gs = s.gamescope or "gamescope"
        from shutil import which
        if not (Path(gs).is_file() or which(gs)):
            out.append(("settings", t("safety.no_gamescope")))
    return out


def refusals(profile):
    """Why this game is refused for good, whatever the settings: [{kind, short, text, warning}], kind = steam or
    anticheat. Missing files and settings are not here (the editor shows them under their fields), nor is a title
    profile that refuses two-GPU rendering (that game still starts, on one GPU).
    For anti-cheat, `warning` is the README's anti-cheat warning: a warning only. The app does not look for
    ways around anti-cheat; it does not start the game."""
    p, out = profile, []

    def add(kind, text):
        out.append({"kind": kind, "short": t(REFUSAL_LABELS[kind]), "text": text,
                    "warning": t("refusal.anticheat_warning") if kind == "anticheat" else ""})
    if p.kind == "wine" and p.exe.strip():
        exe = Path(p.exe).expanduser()
        if in_steam(exe):
            add("steam", t("safety.steam_game"))
        elif exe.is_file():
            m = anticheat_marker(exe.parent)
            if m:
                add("anticheat", t("safety.anticheat", marker=m))
        if p.prefix and in_steam(p.prefix):
            add("steam", t("safety.steam_prefix"))
    if p.kind == "native":
        low = p.command.lower()
        if "steam" in low.split("/")[-1:] or any(w in ("steam", "steam-runtime") for w in low.split()):
            add("steam", t("safety.steam_command"))
        if "overwatch" in low:
            add("anticheat", t("safety.anticheat_command"))
    return out


REFUSAL_LABELS = {"steam": "refusal.steam", "anticheat": "refusal.anticheat"}


def check(profile, settings, wine_bin):
    """Problems that block a launch (empty list = OK)."""
    return [m for _, m in check_fields(profile, settings, wine_bin)]
