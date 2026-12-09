# Open2GPU desktop app

Turn two-GPU rendering on or off per game, launch games through the Open2GPU DXVK build, and watch
both GPUs and the frame rate live. Design: [`docs/app-design.md`](../../docs/app-design.md).

One Python process with a Qt Quick window (PySide6). No server, no network, no account, no root.

## Run

```sh
tools/app/open2gpu                 # open the window (a second start brings it to the front)
tools/app/open2gpu --page live     # open on a page: games | live | runs | settings | health | guide
tools/app/open2gpu --version      # name and version
tools/app/open2gpu list            # profiles
tools/app/open2gpu env <profile>   # the variables a launch would set
tools/app/open2gpu dry-run <profile> [--json]  # the exact command, scripts and variables; starts nothing
tools/app/open2gpu report <run> [--stdout]  # report.md of one run: settings, guard, pacer, frames; no personal paths
tools/app/open2gpu export <profile> [-o FILE]  # one profile as JSON (home paths as ~/...)
tools/app/open2gpu import FILE [--check|--replace|--copy]  # strict check, then save; never starts anything
tools/app/open2gpu diagnostics [--out DIR] [--no-zip]  # redacted bundle (folder + zip) to attach to an issue
tools/app/open2gpu doctor [--json]  # health check: render build, Wine, gamescope, two GPUs (sysfs), guard, GPU_STOP, disk
tools/app/open2gpu run <profile> [--wait]   # launch without the window; an open window shows it
```

Needs Python 3.11+ and PySide6 (tested with 6.12; Arch: `pyside6`), plus `gamescope` for hidden runs. GPU data
comes from the bench runner's NVML sampler (`tools/bench/o2gbench/nvml.py`), so keep `tools/bench`
next to `tools/app`.
CI tests on one newer Python; `test/test_min_python.py` reads the app's and the bench's code and fails
on anything Python 3.11 cannot run (newer syntax or standard-library names).

## Install (current user)

```sh
tools/app/install.sh               # menu entry "Open2GPU", icon, ~/.local/bin/open2gpu
tools/app/install.sh --uninstall   # removes those three files; profiles and runs stay
```

The menu entry points at this folder; run the installer again if the folder moves.

**Anti-cheat:** read the [warning](../../README.md#warning) before you launch a game through the app. In short:

- A game with anti-cheat may refuse to start or kick you, not only ban you.
- This applies to single-player games with an online part too.
- Open2GPU is not tested with any game that has anti-cheat, and no anti-cheat vendor has approved it.
- The app refuses a game when it finds known anti-cheat files next to it, with no switch to turn that off.
  It goes by file and folder names, so it can miss one: a game that is not refused is not known to be safe.
- Vanguard, Ricochet and EA Javelin have no Linux support; on Linux, use Open2GPU only with games without anti-cheat.

## First steps

1. **Settings:** set the DXVK build folder (our `d3d11.dll` and `dxgi.dll`, the fork's
   `out/win64/bin`), a Wine binary (Proton's `files/bin/wine` works) and, for the test, the path to
   `d3d11smoke.exe` (`tools/d3d11smoke/build.sh win64`).
2. **Games → Add → Smoke test**, then **Run test**. It renders d3d11smoke with Open2GPU on inside a
   headless gamescope (nothing shows on any screen) at 60 fps, and the Live page shows both GPUs,
   FPS, frame times and how many frames each GPU rendered.
3. **Games → Add → Windows game** for a real game: pick its `.exe`, set the split, Launch. This needs the
   modified DXVK build, which is not published yet, and no real game has run on two GPUs so far.

## Profiles

Plain TOML, one file per game, in `$XDG_CONFIG_HOME/open2gpu/profiles/` (default
`~/.config/open2gpu/profiles/`). Example:

```toml
name = "Demo Game"
kind = "wine"                 # wine | native | test
exe = "/games/Demo/Demo.exe"
enabled = true                # Open2GPU on/off
split = "2:3"                 # frames per round, GPU0:GPU1
split_auto = false            # opt-in, reserved (O2G_SPLIT_AUTO)
pacer = "tick"                # tick (default) | ema | off  -> O2G_PACER
pacer_hz = 0                  # tick rate, 0 = auto (test frame cap, else display refresh) -> O2G_PACER_HZ
frames_in_flight = 2          # DXVK frame latency 1..4
cross = "link"                # link | staging
hidden = false                # run inside a headless gamescope
```

Run folders (`run.sh`, `game.sh`, `env.txt`, `log.txt`, `frames.csv`, DXVK logs, `run.json`, the
guard's `guard.*` files) are in `$XDG_STATE_HOME/open2gpu/runs/`; `run.sh` is the whole launch (guard
checks around `game.sh`, the program part) and can be re-run by hand. Wine
prefixes the app makes are in `$XDG_DATA_HOME/open2gpu/prefixes/`.

## Safety rules (enforced before every launch)

- Games or prefixes inside a Steam library (`steamapps`, `compatdata`) are refused; the app never
  changes Steam's files.
- Games with known anti-cheat files or folders next to them (EasyAntiCheat, BattlEye, Vanguard,
  `start_protected_game.exe`, ...) are refused; the check goes by names and can miss one.
- **GPU guard (optional):** a small read-only script you choose in Settings → GPU guard (or
  `$O2G_GPU_GUARD`). `run.sh` runs `GUARD pre <run folder>` before the program and `GUARD post <run
  folder>` after it, also after Stop. A non-zero `pre` starts nothing (run state "refused"). `post` 2 =
  correctable PCIe errors, logged; 3 or more = a serious GPU error: the app shows it and marks the run
  red; it does not fix anything. A guard should only read (the kernel log, PCIe error counters, the
  driver's health report) and must not reset, unload or change a GPU; Open2GPU never does that either.
  Empty or `none`: games run without the check. Open2GPU does not ship a guard yet.
- **Stop file:** while `GPU_STOP` exists (`$O2G_GPU_STOP_FILE`, else next to the guard's folder:
  `<dir>/tools/guard.sh` -> `<dir>/GPU_STOP`), no launch starts; `run.sh` checks it again at start.
- **GPU1 in a virtual machine:** while `GPU1_IN_VM` exists (`$O2G_GPU1_IN_VM_FILE`, else next to
  `GPU_STOP`) or `GPU1_VM_ONLY` next to it (GPU1 kept for a virtual machine for good), every launch is refused (`run.sh` checks it again at start), Games, Live and the Setup guide
  show a banner, and the app reads GPU0 alone: no NVML call and no sysfs file of GPU1. The app never makes
  or removes these files.
- **One-GPU mode:** with Settings → GPUs: One GPU, the app reads GPU0 alone (no NVML call and no sysfs
  file of GPU1) and expects one GPU. A profile with Open2GPU on is refused ("turn Open2GPU off to start
  it"); with Open2GPU off a game starts as usual on GPU0. The Setup guide suggests this mode on a machine
  with one card.
- Smoke tests run one at a time, with at least 10 s idle after the previous run.
- Stop only signals the run's own process group (then `wineserver -k` for the run's own prefix).
  Nothing is killed by name; the app never attaches to or injects into a running process.

## Cost

The window draws with Qt's software renderer (`QT_QUICK_BACKEND=software`): no GPU time, no GPU
memory. NVML is read for GPU0 once per second (twice during a run) on a background thread at nice
10. GPU1 gets no NVML call ([docs/nvml-policy.md](../../docs/nvml-policy.md)): its card shows the PCIe
link from the port above it (sysfs) and "not measured" for the rest (`nvml: false` in its rows). The
frame log is read incrementally four times a second.

## Tests

```sh
cd tools/app
python3 -m test.run                          # everything below, with the home guard (exit 1 on any change)
python3 -m unittest test.test_app            # profiles, env mapping, safety rules, runner, dry run, frame stats
python3 -m unittest test.test_backend        # backend slots, QML load, CLI, paths, packaging (offscreen Qt, fake GPU)
python3 -m unittest test.test_i18n           # every QML string in qsTr(); every page in the pseudo-locale at 1x and 2x
QT_QPA_PLATFORM=offscreen XDG_CONFIG_HOME=/tmp/x/c XDG_STATE_HOME=/tmp/x/s XDG_DATA_HOME=/tmp/x/d \
  python3 test/snap.py /tmp/shots           # offscreen screenshots of every page (fake GPU data)
test/hidden-run.sh /tmp/shots [motion|reduced]   # the real window on a private headless compositor
```

Home guard (`test/homeguard.py`): the tests never touch the real `~/.config/open2gpu`,
`~/.local/state/open2gpu` or `~/.local/share/open2gpu`. Each test gets a temporary `HOME` and XDG
folders. Any run of the test package records those real folders first and fails (exit 1, with the
changed files listed) if they differ at the end. `snap.py` uses a throwaway folder for any XDG
variable that is not set.

`snap.py` never reads NVML unless `SNAP_REAL_GPUS=1`: `SNAP_FAKE_GPUS=ok|one|down|stall` picks the
fake GPU state and `SNAP_GPU_STOP=1` shows the "GPU work stopped" banner. `js:<item>:<expression>` and
`shot:<name>` steps drive the window between shots (with `SNAP_SEP='|'`; `test/fakegame.py` is a CPU-only
stand-in game that writes a frame log, for Live and Runs screenshots), for example
`games:demo-game|js:editor:dryOpen=true|shot:dry-run`. The Live page's GPU states
are in `docs/app-design.md` section 6.

`hidden-run.sh` starts a private headless sway (own runtime folder and session bus, no Xwayland,
the real `WAYLAND_DISPLAY`/`DISPLAY` removed first), runs the real launcher there, switches pages
through the single-instance hand-over and saves screenshots. `APP_SEED=<dir>` copies a config tree in;
`RUN_PROFILE=<id>` also launches a profile and shoots the Live page mid-run; it needs
`O2G_GPU_GUARD=<guard>` (or `none` on purpose), copies the run's log and `guard.*` files to the output
folder, and exits 3 if the guard said stop.
The smoke test renders on both GPUs (lightly, 60 fps); on a shared machine, book GPU time first.

Translations: every user-visible QML string goes through `qsTr()`, and the Python messages are in
`o2gapp/strings.py`. No translation ships yet. `OPEN2GPU_PSEUDO_LOCALE=1` starts the app in a pseudo-locale
(`o2gapp/i18n.py`): every string in `[[ ]]`, 30 % longer, with accented vowels. Untranslatable or cut text then
shows. `test/test_i18n.py` finds QML strings outside `qsTr()`. It also runs `test/pseudoshot.py`, which shows
every page and the Help, error and dry-run panels at 1040x620, at scale 1 and 2, scrolled from top to bottom. It
fails on any text that is cut, elided (except paths), running out of its box or into another text, or left
untranslated, and on any QML warning. `PSEUDO_SNAP_OUT=<dir>` keeps its screenshots.

Reduced motion: `OPEN2GPU_REDUCED_MOTION=1`, or the desktop's "animations off" setting.

Errors: uncaught errors are logged to `~/.local/state/open2gpu/errors.log` and shown in an error
panel (Save diagnostics, Copy details, Keep using, Quit). A settings or profile file that cannot be
read is renamed to `<name>.broken-<time>` at start and listed in the Health check. Details:
`docs/app-design.md` section 5. Every message and what to do: `docs/app-faq.md`. Windows
readiness: `docs/app-windows.md`.

## Files

`open2gpu` (launcher), `o2gapp/` (`brand.py` name, `paths.py` folders, `fileio.py` atomic writes,
`errors.py` error log and hooks, `errorui.py` fallback window, `strings.py` window messages, `procs.py` process backends, `profiles.py` profiles and environment, `safety.py` launch refusals, `launcher.py` run folders and process groups, `live.py`
GPU sampler and frame log reader, `backend.py` QML bridge, `main.py` window and command line),
`qml/` (`Main.qml` window and rail, `*Page.qml`, `ProfileEditor.qml`, parts, `Theme.qml`),
`packaging/` (icon, desktop entry), `install.sh`, `test/`.
