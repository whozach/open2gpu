# Open2GPU app: messages and what to do

Each heading below is a message the app shows, word for word. Text in `<angle brackets>` stands for
a value that changes, such as a path or a name. Under each heading: what the message means and what
to do. A test (`TestFaq` in `tools/app/test/test_app.py`) checks that every message here still
exists in the app's code. A message that is renamed or removed in the code fails the test until this
page is updated.

For problems with the GPUs themselves (one GPU found, no speed-up, stutter), see
[troubleshooting.md](troubleshooting.md). The design of the app is in [app-design.md](app-design.md).

## Starting a game

### "GPU_STOP is set (<path>): no GPU run starts until it is removed."
A GPU problem was reported, and the stop file was created so that nothing else runs on the GPUs.
Open the file to read the reason. Only whoever runs the test machine removes it, after
the cause is fixed. While it is there, the Live page shows "GPU work stopped" and the app makes no
NVML call (NVML is the NVIDIA driver library the app reads GPU load from).

### "GPU work is stopped: GPU_STOP is set."
This is the same stop file as above, as shown on the Live page. GPU readings are paused until the
file is removed.

### "GPU1 is handed to a virtual machine (GPU1_IN_VM is set: <path>)."
GPU1 is lent to a virtual machine (for example a Windows VM). While the file is there, no game starts
(also with Open2GPU off), the app reads GPU0 only and touches nothing of GPU1. Only the person in charge
of the machine makes and removes the file; when GPU1 is back with the NVIDIA driver, the app reads both
GPUs again by itself.

### "<GPU> does not answer. It may be down; no run should start."
NVML could not read one of the cards. The app refuses every launch while this shows. Do not start
other GPU work. Save diagnostics (Help, F1) and report it. A GPU that dropped off the bus usually
comes back only after a reboot.

### "Only <n> of <m> GPUs are visible. The other one may be down."
The driver sees fewer cards than the app expects. As above: no launch, report it. The Health check's
"Two GPUs" row lists what the system sees.

### "Another run (<name>) is still going; tests run one at a time."
Runs on the GPUs are kept one at a time. Stop the other run on the Live page, or wait for it to end.

### "Wait <n> s: GPU runs keep <m> s idle between them."
After a run, the GPUs get a short rest before the next one. Try again after the time shown.

### "GPU guard not found or not executable: <path>"
The GPU guard (the health-check script that runs before and after every launch) is missing or not
executable. Fix the path in Settings → GPU guard, or make the file executable.

### "<name> was not started: <reason>."
The run script refused to start the game. The most common reason is "the GPU guard refused this
run": the guard's check before the launch failed, so the game was not started. The run folder has
`guard.*` files with the guard's own output. Read them before trying again.

### "GPU guard rc <n>: stop all GPU work and report. Details: guard.* in the run folder."
The guard's check after the run found a problem (return code 3 or higher). Stop all GPU work, save
diagnostics and report it. The guard may also have created GPU_STOP.

### "This game is inside a Steam library. The app never launches or changes Steam games."
Open2GPU never touches Steam's files or games in this version. Use a copy of the game outside
`steamapps`, or a game that is not from Steam.

### "Anti-cheat found next to the game (<marker>). Open2GPU does not launch a game where it finds anti-cheat."
Online games with anti-cheat may ban players for a changed `d3d11.dll`. The app refuses these games
on purpose. There is no setting to turn this off. It recognises anti-cheat by file and folder names,
so it can miss one: a game that is not refused is not known to be safe (see the README's warning).

### "The Wine prefix is inside Steam's folders. Pick another prefix."
The app does not use Proton's prefixes (`compatdata`). Leave the profile's prefix empty, and the app
makes its own.

### "The game file does not exist: <path>"
The `.exe` in the profile was moved or deleted. Choose it again with Browse.

### "No Wine binary set (Settings, or this profile)."
Windows games need Wine. Set Settings → Wine binary, for example a Proton build's `files/bin/wine`.

### "Wine binary not found: <path>"
The Wine path in Settings or in the profile does not point to a file. Fix the path.

### "The DXVK build folder (Settings) must contain d3d11.dll and dxgi.dll."
With Open2GPU on, the app needs the render build: the DXVK fork's `out/win64/bin` folder. Build it
([dxvk-build.md](dxvk-build.md)) and set the folder in Settings.

### "Set the d3d11smoke.exe path in Settings to run the test."
The smoke test needs its test program. Build it (tools/d3d11smoke) and set the path in Settings.

### "gamescope is needed for hidden runs and was not found."
Hidden runs and the smoke test run inside a headless gamescope. Install gamescope, or set its path in
Settings, or turn off "Run hidden" for this profile.

### "Working folder not found: <path>"
The profile's working folder does not exist. Fix it, or leave it empty (the game's own folder is
used).

### "The app never starts Steam."
A Linux profile's command starts Steam. That is refused, as with Steam games above.

### "This game is already running."
One run per profile at a time. Stop it on the Live page first.

### "Save the profile first."
Launch and Export work on the saved profile. Press Save (Ctrl+S) first.

### "Could not start: <reason>"
The system refused to start the run script. The reason comes from the system: for example, a full
disk, or a run folder that cannot be written. The Health check's "Space for run folders" row helps
here.

### "Starting games on Windows is not available yet: the app's Windows process backend is not written (see docs/app-windows.md)."
The app runs on Windows, but it cannot start games there yet. See [app-windows.md](app-windows.md).

## Profiles and settings

### "Split must look like 2:3 (1 to 99 frames each)."
The split is how many frames each GPU renders per round, GPU0 : GPU1. Use the two number boxes.

### "Hidden size must look like 1280x720."
This is the size of the hidden (headless) screen for hidden runs, as width x height.

### "<Profile file or Settings file> <name> could not be read and was set aside. See Health check."
At start, the app found a profile or settings file it could not read: not valid TOML, not UTF-8, a folder, or
too big. It renamed the file to `<name>.broken-<time>` in the same folder and did not load it. Open
the renamed file in a text editor to copy what you need into the app, then delete it. The Health
check row "Unreadable file set aside" gives the exact reason.

For the settings file, the app starts with default settings and shows the Setup guide. Your old
values are in `settings.toml.broken-<time>`.

### "Not an Open2GPU profile file (expected a JSON object)."
Import only accepts files made with Export (`*.open2gpu.json`). Nothing was changed.

### "Made by a newer Open2GPU (format version <n>); this app reads version <m>."
Update the app, then import again.

### "File is too large (<n> bytes; a profile is under <m> KiB)."
A profile file is small. This file is something else. Nothing was imported.

## Diagnostics and errors

### "Diagnostics not saved: personal details were left in it."
Before saving, the app checks the bundle once more for home paths, user and host names, e-mail
addresses and Steam IDs. Something was still found, so the bundle was deleted rather than saved.
Please report this (without the bundle). It means the redaction missed a case.

### "Diagnostics not saved: <reason>"
The bundle could not be written. The usual causes are a full disk or a folder that cannot be
written.

### "Something went wrong"
The error panel. The app hit an error it did not expect, and the details are in the panel. Your
saved profiles and settings are not affected. You can press Keep using. To report it, press Save
diagnostics and attach the zip: it includes the end of the error log (`errors.log` in the app's
state folder), redacted.

### "Open2GPU could not start"
The fallback window. The main window could not be built: a broken install, or an error while
starting. Press Save diagnostics and attach the zip to an issue. Reinstalling the app usually fixes
a broken install. Your profiles and settings are kept: they live in your own config folder, not in
the app's.
