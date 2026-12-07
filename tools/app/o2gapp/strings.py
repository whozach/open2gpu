"""Every message the app's Python code writes for people, in one place, so it can be translated later.

    from .strings import t
    t("launch.stop_set", path=stopf)   # "GPU_STOP is set (<path>): no GPU run starts until it is removed."

A message is a str.format template with named fields; t() fills them in. An unknown key or a missing
field raises. Sentences are never glued together from pieces, so a translation can order a sentence its
own way; singular and plural are separate keys. A translation would be a second MESSAGES table with the
same keys and the same fields (test/test_app.py TestStrings checks that keys and fields match the code).

In this file: launch refusals, editor field problems, Settings checks, the Health check, the Setup
guide, GPU states, toasts, profile import errors, unreadable-file reasons, the pacer lines, the dry run,
the command line's output and --help, the run report (report.md) and the diagnostics bundle.
Not in this file (yet):
  - the static labels in the QML files (buttons, headings): they go through qsTr() (o2gapp/i18n.py);
  - the keyboard shortcut list (already one list, shortcuts.py);
  - fixed tokens that tools read: status marks such as [ok  ]/[FAIL], file and variable names, the
    redaction marks <user>, <host>, <e-mail>, <removed>, and the lines run.sh writes into log.txt;
  - the error log's own lines (errors.py).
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
    "window.start_failed": "The app failed while starting: {error}",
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
    "settings.sampling_default": "GPU0 is read through NVML (load, VRAM, temperature, power). GPU1: only its PCIe link, from sysfs; the app makes no NVML call to GPU1.",
    "settings.sampling_gpu1_on": "GPU0 is read through NVML. GPU1 through NVML too, once every {ms} ms.",
    "settings.sampling_stop": "GPU_STOP is set: no NVML call is made at all, on either GPU, and GPU readings are paused. Once it is removed, GPU0 is read through NVML and GPU1 shows only its PCIe link, from sysfs.",
    "settings.sampling_no_switch": "NVML for GPU1 cannot be turned on in the app: it needs at least {min_s} s between samples, and a shorter interval only after the after-reboot check has cleared it (docs/nvml-policy.md).",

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
    "common.not_measured": "not measured",

    # ---------- run report, report.md (report.py) ----------
    "rpt.title": "{app} run report",
    "rpt.simulated": "**SIMULATED run: the frames come from a model (o2g_simrun), not from a GPU. This is a "
                     "rehearsal of the tools, not a measurement; do not quote its numbers.**",
    "rpt.simulated_row": "Simulated",
    "rpt.simulated_value": "yes: not a measurement",
    "rpt.intro_run": "Run `{run}` of profile **{profile}**.",
    "rpt.intro_made": "Made by the {app} app {version}. Paths are shown relative to the run folder or as a name "
                      "with a short hash; no personal paths.",
    "rpt.no_record": "no run.json in {run}",
    "rpt.h_result": "Result",
    "rpt.state": "State",
    "rpt.state_by_user": "{state} (stopped by the user)",
    "rpt.refused": "Refused",
    "rpt.exit_code": "Exit code",
    "rpt.started": "Started",
    "rpt.duration_label": "Duration",
    "rpt.duration": "{minutes}:{seconds} (m:ss)",
    "rpt.guard_label": "GPU guard",
    "rpt.no_guard": "no GPU guard was set for this run",
    "rpt.guard": "pre rc {pre}, post rc {post}",
    "rpt.guard_stop": "pre rc {pre}, post rc {post} (STOP: all GPU work stops until the cause is found)",
    "rpt.guard_pcie": "pre rc {pre}, post rc {post} (correctable PCIe errors were logged)",
    "rpt.h_settings": "Settings used",
    "rpt.kind": "Kind",
    "rpt.kind_hidden": "{kind}, hidden (headless gamescope)",
    "rpt.two_gpu": "Two-GPU rendering",
    "rpt.on": "on",
    "rpt.off": "off",
    "rpt.split": "Split (GPU0 : GPU1)",
    "rpt.cross": "Frame copy",
    "rpt.pacer": "Pacer",
    "rpt.not_sent": "not sent",
    "rpt.pacer_at": "{pacer} at {hz} Hz",
    "rpt.dxvk_config": "DXVK config",
    "rpt.none": "none",
    "rpt.variables": "Variables the app set:",
    "rpt.h_pacer": "Pacer",
    "rpt.pacer_said": "Render build said: `{line}`",
    "rpt.pacer_none": "Pacer result: not measured (the render build wrote no pacer line).",
    "rpt.h_frames": "Frames",
    "rpt.frames": "Frames",
    "rpt.avg_fps": "Average FPS",
    "rpt.low1": "1 % low FPS",
    "rpt.low1_value": "{fps} (from the 99th-percentile frame time)",
    "rpt.worst": "Worst frame time",
    "rpt.worst_value": "{ms} ms",
    "rpt.share": "GPU share",
    "rpt.share_part": "GPU{gpu} {pct} %",
    "rpt.share_none": "not measured (the frame log has no GPU column)",
    "rpt.frames_note": "Frame times are present-to-present times from the run's frame log (frames.csv), written by "
                       "the render build. They are not display scan-out times.",
    "rpt.one_frame": "Only {frames} frame logged: frame rate not measured.",
    "rpt.why_off": "Open2GPU was off for this run",
    "rpt.why_no_log": "the render build wrote no frame log",
    "rpt.frames_none": "Frame rate, 1 % low, worst frame time and GPU share: not measured ({why}).",
    "rpt.h_not_kept": "Not measured by the app",
    "rpt.gpu_load": "GPU load",
    "rpt.vram_used": "VRAM used",
    "rpt.power": "Power",
    "rpt.temperature": "Temperature",
    "rpt.pcie_traffic": "PCIe traffic",
    "rpt.pcie_link": "PCIe link during the run",
    "rpt.not_kept": "{fields}: not measured. The app shows GPU readings live but does not keep them per run; use "
                    "the bench runner (`tools/bench`) for logged GPU data.",
    "rpt.h_files": "Files in the run folder",
    "rpt.guard_files": "GPU guard files (kept for review, not copied here): {files}",

    # ---------- diagnostics bundle (diagnostics.py) ----------
    "diag.readme": """{app} diagnostics ({version}), made {made}

Attach the zip to an issue. Personal details are replaced: home paths and other paths become a
name and a short hash, the user and host names become <user> and <host>, e-mail addresses,
Steam IDs and account-like variable values are removed. Profiles are summarised without their
command lines or paths. No Steam or game account file is read. The run log is not included.
errors.txt is the end of the app's own error log (Python and QML errors), redacted the same way.

Files:
{files}
""",
    "diag.not_installed": "not installed",
    "diag.nvidia_none": "not loaded (or not an NVIDIA system)",
    "diag.v_app": "Open2GPU app",
    "diag.v_kernel": "Kernel",
    "diag.v_os": "Operating system",
    "diag.v_nvidia": "NVIDIA driver (kernel module)",
    "diag.v_render_build": "Render build (DXVK fork)",
    "diag.render_build_unknown": "not measured: the DLLs carry no version file; see settings below",
    "diag.v_wine": "Wine or Proton",
    "diag.wine_unknown": "not measured: the app does not start Wine to ask",
    "diag.part_failed": "{part}: not made ({error})",
    "diag.empty": "(empty)",
    "diag.profile": "profile {n}: {name}\n  {values}\n  command line, arguments and paths: not included",
    "diag.no_profiles": "no profiles",
    "diag.no_report": "newest run: report not made ({error})",
    "diag.no_runs": "no runs yet",
    "diag.stop_set": "GPU_STOP: set (no GPU run starts)\nreason given in the file:\n{reason}",
    "diag.stop_not_set": "GPU_STOP: not set",
    "diag.stop_unknown": "GPU_STOP: unknown (no GPU guard set)",
    "diag.errors": "The end of the app's error log (newest last):\n{tail}",
    "diag.no_errors": "no errors logged",
    "diag.gpu1_nvml_off": "GPU1 NVML sampling: off (the default; GPU1 shows its PCIe link only, docs/nvml-policy.md)",
    "diag.gpu1_nvml_on": "GPU1 NVML sampling: on, once every {ms} ms",
    "diag.nvml_calls": "NVML calls since the app started: {per_gpu}; not tied to a GPU: {system}",
    "diag.nvml_gpu": "GPU{index} {calls}",
    "diag.nvml_calls_none": "NVML calls since the app started: none (NVML not loaded)",
    "diag.guard_copied": "{name}  {size} bytes  copied (redacted) into guard/",
    "diag.guard_not_copied": "{name}  {size} bytes  not copied (large or not text)",
    "diag.guard_files": "GPU guard files of the newest run:\n{files}",
    "diag.no_guard_files": "the newest run has no GPU guard files",
    "diag.leak": "personal details left in {where}",
    "diag.leak_home": "home path",
    "diag.leak_user": "user name",
    "diag.leak_host": "host name",
    "diag.leak_mail": "e-mail address",
    "diag.leak_steam": "Steam ID",
    "doctor.what_to_do": "what to do: {fix}",

    # ---------- dry run text (launcher.py; the command line and the Copy button) ----------
    "dry.title": "Open2GPU dry run: nothing was started or written.",
    "dry.refused": "A launch would be refused now:",
    "dry.command": "command",
    "dry.vars_set": "variables set",
    "dry.none": "(none)",
    "dry.vars_removed": "variables removed",
    "dry.files": "files a launch writes in {folder}",

    # ---------- command line (main.py) ----------
    "cli.no_profile": "no profile '{profile}'",
    "cli.no_profile_in": "no profile '{profile}' in {folder}",
    "cli.no_profile_see": "no profile '{profile}' (see: {app} list)",
    "cli.no_run": "no run '{run}'",
    "cli.refused": "refused: {reason}",
    "cli.started": "run {run} started (pid {pid}), folder {folder}",
    "cli.ended": "run {run} {state}, exit code {code}",
    "cli.list_row": "{id:24} {kind:7} {state:3} split {split}  {name}",
    "cli.on": "on",
    "cli.off": "off",
    "cli.not_imported": "not imported:",
    "cli.import_profile_on": "profile: {name} ({kind}, Open2GPU on)",
    "cli.import_profile_off": "profile: {name} ({kind}, Open2GPU off)",
    "cli.import_runs": "runs:    {runs}",
    "cli.check_only": "check only: nothing saved",
    "cli.import_exists": 'a profile named "{name}" exists: add --replace to overwrite it or --copy to keep both',
    "cli.import_saved": "saved as {id} (nothing was started)",
    "cli.diag_not_saved": "not saved: {reason}",
    "cli.h_select": "profile id to select on the Games page",
    "cli.h_run": "start a profile without the window",
    "cli.h_wait": "wait for the run to end and return its result",
    "cli.h_list": "list profiles",
    "cli.h_env": "print the variables a launch would set",
    "cli.h_dry_run": "show the exact command, scripts and variables of a launch; starts nothing",
    "cli.h_doctor": "health check: is this machine ready? (read-only, no GPU call)",
    "cli.h_export": "write a profile as one JSON file (stdout, or -o FILE)",
    "cli.h_output": "file to write (adds .open2gpu.json when it has no .json)",
    "cli.h_import": "check a profile file and save it; never starts anything",
    "cli.h_check": "only check the file; save nothing",
    "cli.h_replace": "overwrite a profile with the same name",
    "cli.h_copy": "keep both when a profile with the same name exists",
    "cli.h_diagnostics": "save a redacted diagnostics bundle (folder + zip) to attach to an issue",
    "cli.h_out": "folder to put the bundle in (default: the app's state folder)",
    "cli.h_no_zip": "keep only the folder",
    "cli.h_report": "write report.md (Markdown, no personal paths) into a run folder",
    "cli.h_report_run": "run id (see the Runs page) or run folder",
    "cli.h_stdout": "print the report instead of writing it",
}


_pseudo = None


def set_pseudo(fn):
    """i18n.install sets this for the pseudo-locale (OPEN2GPU_PSEUDO_LOCALE=1): fn(template) -> template.
    None turns it off."""
    global _pseudo
    _pseudo = fn


def text(s):
    """A fixed text that is not (yet) a MESSAGES key, such as the shortcut list (shortcuts.py), in the current
    language: today only the pseudo-locale changes it."""
    return _pseudo(s) if _pseudo else s


def t(key, /, **fields):
    """The message `key` with its fields filled in. KeyError for an unknown key or a missing field."""
    m = MESSAGES[key]
    return (_pseudo(m) if _pseudo else m).format(**fields)
