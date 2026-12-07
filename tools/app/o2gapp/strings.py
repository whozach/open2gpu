"""Every message the app's Python code shows in the window, in one place, so it can be translated later.

    from .strings import t
    t("launch.stop_set", path=stopf)   # "GPU_STOP is set (<path>): no GPU run starts until it is removed."

A message is a str.format template with named fields; t() fills them in. An unknown key or a missing
field raises. Sentences are never glued together from pieces, so a translation can order a sentence its
own way; singular and plural are separate keys. A translation would be a second MESSAGES table with the
same keys and the same fields (test/test_app.py TestStrings checks that keys and fields match the code).

In this file: launch refusals, editor field problems, Settings checks, the Health check, the Setup
guide, GPU states, toasts, profile import errors, unreadable-file reasons and the pacer lines.
Not in this file (yet):
  - the static labels in the QML files (buttons, headings): to be wrapped in qsTr() later;
  - the command line's own output (main.py; its window messages are here) and `open2gpu doctor`'s line marks;
  - the keyboard shortcut list (already one list, shortcuts.py);
  - run reports and diagnostics bundles (report.py, diagnostics.py): files for issue reports, kept in English;
  - log lines and the error log.
docs/app-faq.md quotes many of these messages; its test reads this file.
SPDX-License-Identifier: MIT
"""

MESSAGES = {
    # ---------- launch refusals (safety.py, launcher.py, procs.py, backend.py) ----------
    "safety.steam_game": "This game is inside a Steam library. The app never launches or changes Steam games.",
    "safety.no_exe": "The game file does not exist: {path}",
    "safety.anticheat": "Anti-cheat found next to the game ({marker}). Open2GPU never launches anti-cheat games.",
    "safety.steam_prefix": "The Wine prefix is inside Steam's folders. Pick another prefix.",
    "safety.no_wine": "No Wine binary set (Settings, or this profile).",
    "safety.wine_missing": "Wine binary not found: {path}",
    "safety.no_dlls": "The DXVK build folder (Settings) must contain d3d11.dll and dxgi.dll.",
    "safety.no_smoke": "Set the d3d11smoke.exe path in Settings to run the test.",
    "safety.steam_command": "The app never starts Steam.",
    "safety.anticheat_command": "Open2GPU never launches anti-cheat games.",
    "safety.no_workdir": "Working folder not found: {path}",
    "safety.no_gamescope": "gamescope is needed for hidden runs and was not found.",
    "launch.cannot_build": "Cannot build the launch: {reason}",
    "launch.busy": "Another run ({name}) is still going; tests run one at a time.",
    "launch.gap": "Wait {seconds} s: GPU runs keep {gap} s idle between them.",
    "launch.guard_missing": "GPU guard not found or not executable: {path}",
    "launch.stop_set": "GPU_STOP is set ({path}): no GPU run starts until it is removed.",
    "launch.stop_refused": "{name} is set",
    "launch.guard_refused": "the GPU guard refused this run",
    "launch.not_saved": "Save the profile first.",
    "launch.running": "This game is already running.",
    "launch.could_not_start": "Could not start: {reason}",
    "window.load_failed": "The main window could not be loaded",
    "window.no_window": "Main.qml created no window.",
    "procs.not_on_windows": "Starting games on Windows is not available yet: the app's Windows process backend "
                            "is not written (see docs/app-windows.md).",

    # ---------- profile editor (profiles.py, backend.py) ----------
    "profile.new_game": "New game",
    "profile.new_smoke": "Smoke test (hidden)",
    "field.name_empty": "Name is empty.",
    "field.kind_unknown": "Unknown kind '{kind}'.",
    "field.choose_exe": "Choose the game's .exe.",
    "field.enter_command": "Enter the command to run.",
    "field.split": "Split must look like 2:3 (1 to 99 frames each).",
    "field.frames_in_flight": "Frames in flight must be 1 to 4.",
    "field.pacer": "Pacer must be tick, ema or off.",
    "field.pacer_hz": "Tick rate must be 1 to 1000 Hz (0 = auto).",
    "field.cross": "Frame copy must be link or staging.",
    "field.hidden_size": "Hidden size must look like 1280x720.",
    "field.test_limits": "Test frames 1-100000 and frame cap 1-1000.",
    "field.label_args": "Arguments",
    "field.label_command": "Command",
    "field.quoting": "{label}: {error}.",
    "field.split_auto": "Auto split",

    # ---------- pacer (profiles.py, backend.py) ----------
    "pacer.label_tick": "Tick (default)",
    "pacer.label_ema": "EMA",
    "pacer.label_off": "Off",
    "pacer.label_auto": "Auto",
    "pacer.note_ema": "Smoother, but may be covered by a third-party patent. Not reviewed by a lawyer. "
                      "Use at your own risk.",
    "pacer.ema_build": "This render build does not pace with EMA yet: nothing is held.",
    "pacer.not_sent": "saved, not sent yet: the render build does not read O2G_PACER yet",
    "pacer.off": "Open2GPU is off: no pacer is used.",
    "pacer.no_rate": "No tick rate known (no display found): pick one, or tick holds nothing.",
    "pacer.grid_set": "Presents are released on a {hz} Hz grid (set here).",
    "pacer.grid_test": "Presents are released on a {hz} Hz grid (test frame cap).",
    "pacer.grid_display": "Presents are released on a {hz} Hz grid (display refresh).",
    "pacer.none": "No pacing.",

    # ---------- Settings checks (checks.py, backend.py) ----------
    "check.dlls_unset": "Not set: Open2GPU cannot be switched on for a game.",
    "check.dlls_missing": "Missing here: {files}",
    "check.dlls_ok": "d3d11.dll and dxgi.dll found.",
    "check.wine_unset": "Not set: Windows games need a Wine binary (or one in their profile).",
    "check.found": "Found.",
    "check.not_executable": "Not found or not executable.",
    "check.smoke_unset": "Not set: the built-in smoke test is unavailable.",
    "check.file_missing": "File not found.",
    "check.gamescope_found": "Found: {path}",
    "check.gamescope_missing": "Not found: hidden runs and the smoke test will fail.",
    "check.gpu1_auto": "Automatic: the render build picks the other card.",
    "check.gpu1_form": "Use the form 0000:07:00.0.",
    "check.gpu1_absent": "No PCI device with this address.",
    "check.gpu1_ok": "PCI device present.",
    "check.guard_off": "Off on purpose: launches run without a health check.",
    "check.guard_unset": "Not set (and no $O2G_GPU_GUARD): launches run without a health check.",
    "check.guard_found_env": "Found (from $O2G_GPU_GUARD).",
    "check.guard_missing_env": "Not found or not executable (from $O2G_GPU_GUARD).",
    "check.stop_unknown": "Unknown: set a GPU guard (or $O2G_GPU_STOP_FILE) so the app can see it.",
    "check.stop_set": "Set: no GPU run starts until it is removed.",
    "check.stop_not_set": "Not set.",
    "settings.no_dll": "No d3d11.dll in the DXVK folder.",
    "settings.no_wine": "Wine binary not found.",
    "settings.no_smoke": "d3d11smoke.exe not found.",

    # ---------- GPU states on the Live page (live.py) ----------
    "gpu.stopped": "GPU work is stopped: GPU_STOP is set. GPU readings are paused and no run starts until it is "
                   "removed.",
    "gpu.stalled": "GPU{gpu} stopped answering ({seconds} s without a reply). It may be down; readings are on "
                   "hold and no run should start.",
    "gpu.stalled_any": "A GPU stopped answering ({seconds} s without a reply). It may be down; readings are on "
                       "hold and no run should start.",
    "gpu.no_answer": "{names} does not answer. It may be down; no run should start.",
    "gpu.missing": "Only {seen} of {expected} GPUs are visible. The other one may be down.",
    "gpu.no_bench": "GPU data needs tools/bench next to the app.",
    "gpu.no_nvml": "No NVIDIA GPU data ({reason}).",

    # ---------- Health check (doctor.py, backend.py) ----------
    "doctor.title_dlls": "Open2GPU render build",
    "doctor.fix_dlls": "Build the render build (docs/dxvk-build.md) and set its out/win64/bin folder in "
                       "Settings → DXVK build.",
    "doctor.title_wine": "Wine or Proton",
    "doctor.fix_wine": "Install Wine, or point Settings → Wine binary at a Proton build's files/bin/wine.",
    "doctor.title_gamescope": "gamescope (hidden runs)",
    "doctor.fix_gamescope": "Install gamescope (Arch: pacman -S gamescope) or set its full path in Settings.",
    "doctor.title_smoke": "Smoke test program",
    "doctor.fix_smoke": "Build d3d11smoke (tools/d3d11smoke/build.sh win64) and set its path in Settings.",
    "doctor.title_gpus": "Two GPUs",
    "doctor.gpus_ok": "{count} display devices: {names}.",
    "doctor.gpus_one": "Only 1 display device: {names}.",
    "doctor.fix_gpus_one": "Open2GPU needs two GPUs. Check that both cards are seated and powered, and that the "
                           "second one is enabled in the firmware setup. A GPU that dropped off the bus comes "
                           "back only after a reboot.",
    "doctor.gpus_none": "No display devices found in sysfs.",
    "doctor.fix_gpus_none": "Check that the GPU driver is installed and the machine sees its graphics cards.",
    "doctor.title_driver": "GPU driver",
    "doctor.no_driver": "No driver bound to {cards}.",
    "doctor.fix_driver": "Install or load the GPU driver for every card (NVIDIA: the nvidia package).",
    "doctor.title_gpu1": "Second GPU address",
    "doctor.fix_gpu1": "Leave Settings → Second GPU empty (automatic) or enter an address from the list above.",
    "doctor.title_guard": "GPU guard",
    "doctor.fix_guard": "Set Settings → GPU guard to the health-check script the testers use, so every launch "
                        "checks the GPUs before and after.",
    "doctor.title_stop": "GPU_STOP",
    "doctor.stop_set": "Set at {path}: no GPU run starts.",
    "doctor.fix_stop": "A GPU problem was reported. Read the reason in the file, fix the cause, then remove the "
                       "file. Only remove it when the person in charge of the test machine says so.",
    "doctor.title_disk": "Space for run folders",
    "doctor.disk_unknown": "Could not read the free space.",
    "doctor.fix_disk_unknown": "Check that {folder} is on a mounted, writable disk.",
    "doctor.disk_free": "{free} free.",
    "doctor.fix_disk_low": "Free some space, or delete old run folders from the Runs page's folder.",
    "doctor.fix_disk_warn": "Long runs write frame logs; free a few GiB to be safe.",
    "doctor.title_qt": "Qt for Python (window)",
    "doctor.qt_ok": "PySide6 found.",
    "doctor.qt_missing": "PySide6 not found: only the command line works.",
    "doctor.fix_qt": "Install PySide6 (Arch: pacman -S pyside6).",
    "doctor.title_broken": "Unreadable file set aside",
    "doctor.broken_renamed": "{file} could not be read: {why}. It was renamed to {kept_as} and not loaded.",
    "doctor.broken_kept": "{file} could not be read: {why}. It was not loaded.",
    "doctor.fix_broken": "Open the renamed file to copy what you still need into the app, then delete it.",
    "doctor.sum_errors": "{errors} problem to fix before launching.",
    "doctor.sum_errors_n": "{errors} problems to fix before launching.",
    "doctor.sum_errors_warn": "{errors} problem to fix before launching, {warnings} to check.",
    "doctor.sum_errors_n_warn": "{errors} problems to fix before launching, {warnings} to check.",
    "doctor.sum_warn": "Ready, with {warnings} thing to check.",
    "doctor.sum_warn_n": "Ready, with {warnings} things to check.",
    "doctor.sum_ok": "Ready: everything Open2GPU needs is in place.",

    # ---------- Setup guide (guide.py) ----------
    "guide.not_measured": "not measured",
    "guide.no_cards": "No graphics card found in sysfs.",
    "guide.fix_no_cards": "Install the GPU driver (NVIDIA: the nvidia package) and reboot.",
    "guide.fix_unbound": "Install or load the driver for every card (NVIDIA: the nvidia package).",
    "guide.driver_nvidia": "NVIDIA driver {version} loaded; every card uses {drivers}.",
    "guide.driver_other": "Driver loaded; every card uses {drivers}.",
    "guide.title_gpus": "Two GPUs seen",
    "guide.gpus_ok": "{count} cards: {names}.",
    "guide.gpus_one": "1 card seen: {names}.",
    "guide.gpus_zero": "0 cards seen.",
    "guide.fix_gpus": "Open2GPU needs two GPUs. Check both cards are seated and powered and the second one is "
                      "enabled in the firmware setup.",
    "guide.title_link": "GPU links (PCIe)",
    "guide.link_paused": "Not read while GPU_STOP is set: GPU work is paused until it is removed.",
    "guide.link_unknown": "GPU{gpu}: not measured",
    "guide.link_gpu": "GPU{gpu}: slot up to {max}, now {now}",
    "guide.link_text": "{links}. Cards slow the link down when idle, so 'now' is often lower than 'up to'.",
    "guide.link_narrow_card": "GPU{gpu} (x{width})",
    "guide.link_narrow": "{cards} sits on a narrow link: frames copied between the cards cross it.",
    "guide.fix_dlls": "Build it (docs/dxvk-build.md) and set its out/win64/bin folder in Settings.",
    "guide.title_wine": "Wine or Proton (Windows games)",
    "guide.fix_wine": "Install Wine, or set a Proton build's files/bin/wine in Settings.",
    "guide.title_work": "GPU work",
    "guide.paused": "Paused: GPU_STOP is set, so no run starts. Only the person in charge of this machine "
                    "removes it, after the cause is fixed.",
    "guide.fix_guard": "Set Settings → GPU guard to the testers' health-check script.",
    "guide.title_unknown": "Not measured here",
    "guide.unknown": "Whether the cards copy frames to each other quickly, how fast a game runs on two GPUs, and "
                     "whether a given game works: not measured. They need a run on the GPUs (the smoke test or "
                     "the bench runner).",
    "guide.title_games": "Add a game",
    "guide.games_one": "1 game profile.",
    "guide.games_n": "{count} game profiles.",
    "guide.games_none": "No game profiles yet: add a Windows game, a Linux command or the smoke test.",

    # ---------- unreadable files (fileio.py, profiles.py) ----------
    "file.folder": "it is a folder, not a file",
    "file.cannot_read": "cannot be read ({reason})",
    "file.too_big": "it is larger than {kib} KiB",
    "file.not_utf8": "it is not UTF-8 text",
    "file.bad_toml": "it is not valid TOML ({error})",
    "file.not_table": "it is not a TOML table",
    "file.settings": "Settings file {name}",
    "file.profile": "Profile file {name}",

    # ---------- profile import (profile_io.py) ----------
    "import.dup_key": "Key given twice: {key}.",
    "import.bad_number": "{name} is not a number this app accepts.",
    "import.cannot_read": "Cannot read the file: {reason}.",
    "import.not_file": "Not a regular file.",
    "import.too_large_n": "File is too large ({size} bytes; a profile is under {kib} KiB).",
    "import.too_large": "File is too large.",
    "import.not_utf8": "Not UTF-8 text.",
    "import.too_deep": "Nested too deeply.",
    "import.bad_json": "Not valid JSON ({error}).",
    "import.not_object": "Not an Open2GPU profile file (expected a JSON object).",
    "import.unknown_top": "Unknown top-level keys: {keys}.",
    "import.bad_format": 'Not an Open2GPU profile file ("format" must be "{format}").',
    "import.version_type": '"version" must be a whole number.',
    "import.version_newer": "Made by a newer Open2GPU (format version {version}); this app reads version {ours}.",
    "import.version_low": '"version" must be 1 or more.',
    "import.app_version": '"app_version" must be a short text.',
    "import.profile_object": '"profile" must be a JSON object.',
    "import.unknown_keys": "Unknown profile keys: {keys}.",
    "import.unknown_keys_more": "Unknown profile keys: {keys} and {more} more.",
    "import.wrong_type": '"{key}" must be {want}, not {got}.',
    "import.too_long": '"{key}" is too long (over {limit} characters).',
    "import.control_chars": '"{key}" contains control characters (such as a line break).',
    "import.not_full_path": '"{key}" must be a full path (starting with / or ~/), not "{value}".',
    "import.out_of_range": '"{key}" is out of range.',
    "import.type_bool": "true or false",
    "import.type_int": "a whole number",
    "import.type_str": "text",
    "import.type_float": "a decimal number",
    "import.type_list": "a list",
    "import.type_dict": "an object",
    "import.type_null": "null",
    "import.runs_smoke": "the built-in smoke test",
    "import.bad_mode": "Unknown import mode {mode}.",
    "import.exists": 'A profile named "{name}" exists. Replace it or keep both.',

    # ---------- toasts and results in the window (backend.py) ----------
    "toast.export_unsaved": "Save the profile first, then export it.",
    "toast.write_failed": "Could not write the file: {reason}.",
    "toast.exported": "Exported {name} to {file}.",
    "toast.imported": "Profile imported. Nothing was started.",
    "toast.diag_leak": "Diagnostics not saved: personal details were left in it.",
    "toast.diag_failed": "Diagnostics not saved: {reason}.",
    "toast.saved": "Saved {file}.",
    "toast.copied": "Copied to the clipboard.",
    "toast.guard_rc": "GPU guard rc {rc}: stop all GPU work and report. Details: guard.* in the run folder.",
    "toast.not_started": "{name} was not started: {reason}.",
    "toast.refused": "refused",
    "toast.stopped": "{name} stopped.",
    "toast.ended": "{name} ended.",
    "toast.ended_code": "{name} ended with exit code {code}.",
    "toast.started": "Started {name}.",
    "toast.started_hidden": "Started {name} (hidden).",
    "toast.report_saved": "Report saved as report.md in the run folder.",
    "report.no_run": "No such run.",
    "report.write_failed": "Could not write the report: {reason}",
    "run.running_since": "Running since {time}",
    "run.stopped": "stopped",
    "run.not_started": "not started",
    "run.ok": "ok",
    "run.exit": "exit {code}",
    "run.guard_stop": "GPU guard STOP",
    "run.guard_rc2": "guard rc 2",
}


def t(key, /, **fields):
    """The message `key` with its fields filled in. KeyError for an unknown key or a missing field."""
    return MESSAGES[key].format(**fields)
