"""Launch refusals: Steam libraries, anti-cheat games, missing files. Each rule returns a plain message."""
import os
from pathlib import Path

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
            out.append(("exe", "This game is inside a Steam library. The app never launches or changes Steam games."))
        elif not exe.is_file():
            out.append(("exe", f"The game file does not exist: {exe}"))
        else:
            m = anticheat_marker(exe.parent)
            if m:
                out.append(("exe", f"Anti-cheat found next to the game ({m}). Open2GPU never launches anti-cheat games."))
        if p.prefix and in_steam(p.prefix):
            out.append(("prefix", "The Wine prefix is inside Steam's folders. Pick another prefix."))
    if p.kind in ("wine", "test"):
        key = "wine" if p.wine else "settings"
        if not wine_bin:
            out.append(("settings", "No Wine binary set (Settings, or this profile)."))
        elif not Path(wine_bin).expanduser().is_file():
            out.append((key, f"Wine binary not found: {wine_bin}"))
        if p.enabled or p.kind == "test":
            dl = Path(s.dxvk_dlls).expanduser() if s.dxvk_dlls else None
            if not dl or not (dl / "d3d11.dll").is_file() or not (dl / "dxgi.dll").is_file():
                out.append(("settings", "The DXVK build folder (Settings) must contain d3d11.dll and dxgi.dll."))
    if p.kind == "test":
        if not s.smoke_exe or not Path(s.smoke_exe).expanduser().is_file():
            out.append(("settings", "Set the d3d11smoke.exe path in Settings to run the test."))
    if p.kind == "native":
        low = p.command.lower()
        if "steam" in low.split("/")[-1:] or any(w in ("steam", "steam-runtime") for w in low.split()):
            out.append(("command", "The app never starts Steam."))
        if any(m in low for m in ("overwatch",)):
            out.append(("command", "Open2GPU never launches anti-cheat games."))
        if p.workdir and not Path(p.workdir).expanduser().is_dir():
            out.append(("workdir", f"Working folder not found: {p.workdir}"))
    if p.hidden or p.kind == "test":
        gs = s.gamescope or "gamescope"
        from shutil import which
        if not (Path(gs).is_file() or which(gs)):
            out.append(("settings", "gamescope is needed for hidden runs and was not found."))
    return out


def check(profile, settings, wine_bin):
    """Problems that block a launch (empty list = OK)."""
    return [m for _, m in check_fields(profile, settings, wine_bin)]
