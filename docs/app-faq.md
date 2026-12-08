# Open2GPU app: messages and what to do

Each heading below is a message the app shows, word for word. Text in `<angle brackets>` stands for
a value that changes, such as a path or a name. Under each heading: what the message means and what
to do. A test (`TestFaq` in `tools/app/test/test_app.py`) checks that every message here still
exists in the app's code. A message that is renamed or removed in the code fails the test until this
page is updated.

For problems with the GPUs themselves (one GPU found, no speed-up, stutter), see
[troubleshooting.md](troubleshooting.md). The design of the app is in [app-design.md](app-design.md).

## Starting a game

### "A stop file exists (<path>): no game starts and no GPU is read until it is deleted."
A GPU problem was reported, and the stop file was created (by you, or by a watcher you run) so that
nothing else runs on the GPUs. Read the first lines of the file for the reason, fix the cause, then
delete the file. Open2GPU never creates or deletes it. While it is there, the Live page shows "GPU work stopped" and the app makes no
NVML call (NVML is the NVIDIA driver library the app reads GPU load from).

### "A stop file exists: GPU readings are paused and no run starts until it is deleted."
This is the same stop file as above, as shown on the Live page. GPU readings are paused until the
file is removed.

### "Games are paused. The file <path> exists, which tells Open2GPU that the second graphics card belongs to a virtual machine."
The second card is lent to a virtual machine (for example a Windows VM). You make and delete the file
yourself; Open2GPU never does. While it exists, the app does not look at the second card at all, and
even a game started with Open2GPU off is refused, because such a game may still load graphics libraries
that list both cards. A file named `GPU1_VM_ONLY` in the same folder (the card kept for a virtual
machine for good) does the same; the path in the message then names that file. When the card is back
with the NVIDIA driver and the file is gone, the app lists both cards again.

### "Two-GPU rendering waits for the first check of the second card in this boot (<reason>: <path>)."
This shows only where the test scripts' two-GPU gates are in use: their `tools/pair-refuse.sh` sits in the
folder of the stop file. There, a game with Open2GPU on starts only after the first light check of the
second card has passed in this boot. The test scripts write `GPU1_TOUCH_OK` next to the stop file with the
line `boot_id=<this boot>` when that check passes. A file from an earlier boot does not count, and if the
app cannot read this boot's id it counts as not passed. A game with Open2GPU off still starts. The
Health check shows the same state as "First check of the second card"; it is a check that the card
answers, not a measurement. On other machines (no `tools/pair-refuse.sh` there) nothing of this is asked.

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
The GPU guard (an optional health-check script that runs before and after every launch) is missing or
not executable. Fix the path in Settings → GPU guard, make the file executable, or leave the field
empty.

**GPU guard (optional).** A guard is a small script you choose in Settings. Open2GPU runs it before a
game starts (`pre`) and after it ends (`post`). A guard should only read (the kernel log, PCIe error
counters, the driver's health report). It must not reset, unload or change a GPU, and Open2GPU never
does that either. If `pre` fails, the game is not started. If `post` reports a serious GPU error,
Open2GPU shows it and marks the run red; it does not fix anything. Leave the field empty if you have no
guard; games then run without the health check. Open2GPU does not ship a guard yet.

### "<name> was not started: <reason>."
The run script refused to start the game. The most common reason is "the GPU guard refused this
run": the guard's check before the launch failed, so the game was not started. The run folder has
`guard.*` files with the guard's own output. Read them before trying again.

### "The GPU guard reported a serious problem (code <n>). Read the guard files in the run folder before you start another game."
The guard's check after the run found a problem (return code 3 or higher). Stop all GPU work, read the
`guard.*` files in the run folder, save diagnostics and report it. A separate watcher can create the
stop file; the guard only reads it.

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
The app has not been run on Windows yet (only its Python code, under Wine), and it cannot start games
there. See [app-windows.md](app-windows.md).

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
