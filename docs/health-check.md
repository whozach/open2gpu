# The Health check page, row by row

The desktop app's **Health check** page (also `open2gpu doctor` on the command line) lists what
Open2GPU needs on this machine. It only reads files and system information: it starts nothing,
changes nothing and makes no call to a graphics card. Each row has a state:

| State | Shown as | Means |
|---|---|---|
| ok | green | in place |
| info | grey | worth knowing; nothing to fix |
| warn | amber | something to check; games may still start |
| error | red | a problem to fix before launching |

The line at the top counts the errors and warnings. Below, each row: what its states mean and the
first thing to try. A row's own "What to do" line in the app says the same in short. For symptoms
that are not a row here (no speed-up, a slow link, stutter), see
[troubleshooting.md](troubleshooting.md); for the app's other messages, [app-faq.md](app-faq.md).

## Unreadable file set aside

Shown only after a start that found a settings or game profile file it could not read: not valid
TOML, not UTF-8, larger than the app reads, a folder, a pipe or a device where the file should be,
or a file it may not read. The app renamed it to `<name>.broken-<date>` and started without it.

First fix: open the renamed file, copy what you still need into the app (Settings, or the game's
profile), then delete it. Nothing else is lost: the app never loads a file it cannot read.

## Open2GPU render build

The folder with the render build's `d3d11.dll` and `dxgi.dll` (Settings → DXVK build).

- **info, "Not available yet"**: no folder is set. The render build is not published, so this is
  the normal state; everything else in the app works, and Open2GPU cannot be switched on for a game.
  In one-GPU mode this row is always info: games run without the render build there.
- **error, "Missing here"**: a folder is set but one of the two files is not in it.
- **ok**: both files are there.

First fix: if you built the render build yourself, point Settings → DXVK build at its
`out/win64/bin` folder. Otherwise leave it empty.

## Wine or Proton

The Wine binary that starts Windows games (Settings → Wine binary, or a game's own profile).

- **warn, "Not set"**: Windows games need one; Linux games and the smoke test do not.
- **error, "Not found or not executable"**: the path is wrong, or the file cannot be run.
- **ok**: found.

First fix: install Wine, or point Settings → Wine binary at a Proton build's `files/bin/wine`.

## gamescope (hidden runs)

gamescope runs a game or the smoke test hidden, with no window on any screen.

- **warn, "Not found"**: hidden runs and the smoke test will fail; games in a window still start.
- **ok**: found, with its path.

First fix: install gamescope (Arch: `pacman -S gamescope`) or set its full path in Settings.

## Smoke test program

`d3d11smoke.exe`, the small Direct3D 11 test program behind the built-in smoke test.

- **info, "Not set"**: the smoke test is not available; games are not affected.
- **error, "File not found"**: a path is set but there is no file there.
- **ok**: found.

First fix: build it (`tools/d3d11smoke/build.sh win64`) and set its path in Settings.

## Two GPUs (or "GPU0 (one-GPU mode)")

The graphics cards the system lists (from sysfs: no card is called).

- **ok, two or more display devices**: the cards Open2GPU can use. Only two identical NVIDIA cards
  have been tried.
- **warn, "Only 1 display device"**: one card is seen. With one card, Open2GPU cannot speed a game up.
- **error, "No display devices found"**: no card is seen at all.
- **warn, "GPU1 is not checked"**: the second card is marked as handed to a virtual machine (see
  "GPU1 in a virtual machine" below); it is not looked at.
- **ok, one-GPU mode**: only GPU0 is looked at, on purpose.

First fix: with one card, choose Settings → GPUs: One GPU. With two cards installed and only one
seen, check that the second is seated, powered and enabled in the firmware setup. With none seen,
check that the GPU driver is installed.

## GPU driver

Shown only when a card has no driver bound to it.

- **warn, "No driver bound to ..."**: the system sees the card but no driver handles it.

First fix: install or load the GPU driver for every card (NVIDIA: the `nvidia` package).

## GPU mode

Settings → GPUs: Two GPUs (Open2GPU splits frames across GPU0 and GPU1) or One GPU (GPU0 only;
games run with Open2GPU off).

- **ok**: the mode in use, in words.
- **error, "Unknown GPU mode"**: the settings file holds another value.

First fix: choose Two GPUs or One GPU in Settings → GPUs and save.

## Second GPU address

Settings → Second GPU (optional): which card the render build uses as GPU1.

- **info, "Automatic"**: empty; the render build picks the other card. This is the usual setting.
- **info, "Not used in one-GPU mode"** or **"Not checked"** (the second card is with a virtual
  machine): nothing to do.
- **error, "Use the form ..."**: not a PCI address in the form Settings shows.
- **error, "No PCI device with this address"**: no device has that address on this machine.
- **ok, "PCI device present"**.

First fix: leave it empty (automatic), or enter an address from the "Two GPUs" row.

## GPU guard

Settings → GPU guard (optional): a read-only health-check script of your own that the app runs
before and after every launch (`guard pre|post <run folder>`). If it refuses, the game does not
start; an exit code of 3 or more after a run marks the run red. See
[using-open2gpu.md](using-open2gpu.md#settings).

- **info, "Optional, not set"** or **"Off on purpose"** (`none`): games run with no check before or
  after. Nothing to fix.
- **error, "Not found or not executable"**: the path is wrong, or the script cannot be run.
- **ok, found**.

First fix: if you have such a script, set its path; otherwise leave it empty.

## GPU_STOP

A file named `GPU_STOP` in the folder above the guard script's folder (or the file that
`$O2G_GPU_STOP_FILE` names). While it is there, no GPU run starts: the app refuses, and each run's own script checks again just before it starts the game.

- **error, "Set at ..."**: the file is there. Anything at that name counts, also an empty file, a
  folder or a link that points nowhere; if its folder cannot be read, the app counts it as set too.
- **ok, "Not set"**.
- **info, "Unknown"**: no guard (and no `$O2G_GPU_STOP_FILE`) is set, so the app does not know where
  the file would be.

First fix: a GPU problem was reported. Read the reason in the first lines of the file, fix the
cause, then delete the file yourself. Open2GPU never creates or deletes it.

## First check of the second card

Shown only where the test scripts' two-GPU gates are in use, in two-GPU mode, and while the second
card is not marked as handed to a virtual machine. Launches with Open2GPU on wait until a first check
of the second card has passed in this boot (a `GPU1_TOUCH_OK` file next to `GPU_STOP` with this
boot's id); games with Open2GPU off can start.

- **ok, "Passed in this boot"**: a check that the card answers, not a measurement.
- **info, "Not passed in this boot"**, with why: no record yet, a record of an earlier boot, or this
  boot's id cannot be read. Each counts as not passed.

First fix: none in the app. The check is run by the people who run the test scripts; after a reboot
it is needed again.

## GPU1 in a virtual machine

A file named `GPU1_IN_VM` (or `GPU1_VM_ONLY`) next to `GPU_STOP`, or the file that
`$O2G_GPU1_IN_VM_FILE` names, marks the second card as handed to
a virtual machine. While one is there, Open2GPU does not look at or use that card and starts no game.

- **warn, "The file ... is present"**: the card is marked as used by a virtual machine. As with
  `GPU_STOP`, anything at that name counts.
- **ok, "Not set"**: the card is with the NVIDIA driver here.
- **info, "Unknown"**: no guard is set, so the app does not know where the file would be.

First fix: stop the virtual machine and give the card back to the NVIDIA driver, then delete the
file yourself. Open2GPU never creates or deletes it.

## Space for run folders

Free space on the disk that holds the run folders (each run writes its logs and a frame log).

- **ok**: 2 GiB or more free.
- **warn**: under 2 GiB free, or the free space could not be read.
- **error**: under 200 MiB free.

First fix: free some space, or delete old run folders (Runs page → Open folder).

## Qt for Python (window)

PySide6, which draws the app's window.

- **ok, "PySide6 found"**.
- **warn, "PySide6 not found"**: only the command line works (`open2gpu doctor`, `open2gpu run`).

First fix: install PySide6 (Arch: `pacman -S pyside6`).

## What the app does with damaged files

A damaged file never stops the app and never adds a number it did not measure:

- **settings and game profiles**: set aside as above, and the app starts with the defaults; a value
  of the wrong type (a word where a number belongs, an endless number) falls back to its default.
- **run folders**: a `run.json` that is not a JSON object, too large, or a pipe or a device is not
  listed; a field of the wrong type is left out (the file is then never rewritten). Frame figures
  come only from the run's own `frames.csv` in its folder: a line cut off, with the wrong number of
  columns, or with a time that does not move forward is skipped, so a damaged frame log gives fewer
  frames, never made-up ones.
- **`GPU_STOP` and the virtual-machine markers**: anything at their names counts as set (see above).
