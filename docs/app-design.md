# Open2GPU desktop app: design note (P3, A1)

Goal (roadmap P3): a desktop app to switch Open2GPU on or off per game and watch both GPUs and the
frame rate while a game runs. Code: `tools/app/` (see its README for running and installing).

## 1. What it is

- A normal desktop window (Qt 6 / QML through PySide6, one Python process). It has its own icon, a menu
  entry, and a single instance: starting it again brings the open window to the front.
- No web server, no network, no account. It reads NVML (the NVIDIA driver library) and its own files
  only.
- It draws with Qt's software renderer by default (`QT_QUICK_BACKEND=software`), so the window costs a
  little CPU and no GPU time, even while a game runs on both cards.
- Flat look: solid surfaces, one accent colour, one spacing scale (4/8 px), short fade and slide
  animations (150/200/240 ms, one easing curve). With reduced motion set, every animation is instant.

## 2. Screens

A narrow rail on the left switches between four screens.

| Screen | Shows | Actions |
|---|---|---|
| **Games** | One row per profile: name, how it launches (Wine/Proton, Linux, built-in test), on/off switch, split ratio, last run result. Selecting a row opens the profile editor on the right. | Add, edit, delete, switch on/off, Launch, Test hidden |
| **Live** | Two GPU cards (load %, VRAM used/total, PCIe link generation and width, PCIe traffic, temperature, power); FPS, average and 1 % low frame time, a frame-time graph of the last ~5 s, and the share of frames each GPU rendered. Shows the running game, or the last run after it ends. | Stop (only processes the app started) |
| **Runs** | One row per launch (newest first): profile, start time, duration, exit code, frame count. The selected run's log. | Open the run folder |
| **Settings** | Paths: DXVK build (Windows DLL folder), Wine binary, gamescope, test program; optional PCI address of the second GPU. Where files live. | Save |

The profile editor also shows the exact environment variables a launch will set, so nothing is hidden.

## 3. Profiles

One plain TOML file per game in `$XDG_CONFIG_HOME/open2gpu/profiles/<id>.toml` (default
`~/.config/open2gpu/profiles/`). Never in the repo. Files can be edited by hand; the app re-reads them.

| Key | Default | Meaning |
|---|---|---|
| `name` | | Shown in the list |
| `kind` | `wine` | `wine` (Windows game through Wine/Proton), `native` (Linux command), `test` (built-in d3d11smoke) |
| `exe` / `command`, `args`, `workdir` | | What to start |
| `wine`, `prefix` | settings / app-made prefix | Wine binary and prefix for `wine` |
| `enabled` | `true` | Open2GPU on or off |
| `split` | `2:3` | Frames per GPU per round (GPU0:GPU1), fixed ratio |
| `split_auto` | `false` | Opt-in: let the render build choose the ratio |
| `pacing` | `true` | Even frame pacing |
| `frames_in_flight` | `2` | 1 to 4 |
| `cross` | `link` | How GPU1's frames reach GPU0: `link` or `staging` |
| `hidden` | `false` | Run inside a headless gamescope (nothing shows on any screen) |

Other app files: `settings.toml` next to the profiles; run folders (log, frame CSV, environment, run
record) in `$XDG_STATE_HOME/open2gpu/runs/`; Wine prefixes the app makes in
`$XDG_DATA_HOME/open2gpu/prefixes/<id>/`; window size and position in `$XDG_STATE_HOME/open2gpu/`.

## 4. How a launch works

1. Safety checks (section 5). Any failure stops the launch with a plain message.
2. A run folder is made with `run.sh` (the whole launch as a plain script that can be re-run by hand),
   `env.txt`, the run record and, later, `log.txt` and the frame log. `open2gpu run <profile>` does
   the same from a terminal; the window picks such runs up.
3. The profile becomes environment variables for our DXVK build
   (`docs/dxvk-afr-plan.md` section 7):

| Profile | Off | On |
|---|---|---|
| render mode | no `O2G_*` variables, Wine's own `d3d11`/`dxgi` | `O2G_AFR=afr` |
| `split` | | `O2G_SPLIT=2:3` |
| `cross` | | `O2G_CROSS=link` (or `staging`) |
| frame log | | `O2G_FRAMES_CSV=<run>/frames.csv` (+ `O2G_CLOCK_OFFSET_NS` under Wine, as `tools/d3d11smoke/run-wine.sh` does) |
| second GPU | | `O2G_GPU1=<pci>` if set in Settings |
| `frames_in_flight` | | `DXVK_CONFIG="dxgi.maxFrameLatency = N"` (upstream DXVK option) and `O2G_FRAMES_IN_FLIGHT=N` |
| `pacing`, `split_auto` | | `O2G_PACING=0/1`, `O2G_SPLIT_AUTO=1` |

   `O2G_PACING`, `O2G_SPLIT_AUTO` and `O2G_FRAMES_IN_FLIGHT` are reserved names: the current render
   build does not read them yet, and the editor says so next to each control. Until it does, auto split
   runs with the fixed ratio.
4. Start, by kind:
   - `wine`: our `d3d11.dll` and `dxgi.dll` are copied into the prefix's `system32` (only prefixes the app
     made, or that the user picked and that pass the checks), `WINEDLLOVERRIDES=d3d11,dxgi=n` (off: `=b`),
     then `<wine> <exe> <args>` in the game's folder. Proton's Wine binary works as `wine`.
   - `native`: the command as given, with the same variables (for DXVK-native builds).
   - `test`: `d3d11smoke.exe` with a swap chain is copied into the run folder next to the DLLs (as
     `run-wine.sh` does) and always runs hidden; `dxvk.maxFrameRate` in `DXVK_CONFIG` caps it (60 fps
     by default) so a test stays light.
   - `hidden` (forced for `test`): wrapped as `env -u DISPLAY -u WAYLAND_DISPLAY gamescope --backend
     headless -W <w> -H <h> -- ...`, so no window can reach a real screen.
5. The game runs in its own process group with its output in `<run>/log.txt`. Closing the app does not
   stop it; the app finds the run again from the run record. Stop sends SIGTERM to that group, then
   SIGKILL after 5 s, and runs `wineserver -k` for the run's own prefix. Nothing is killed by name.

## 5. What the app must never do

- Never change Steam's files, libraries, launch options or prefixes: an exe or prefix inside a Steam
  library (`steamapps`, `compatdata`) is refused, and Steam games are not launched in this version.
  Proton's Wine binary may be picked as the Wine to use; it is only executed, never changed.
- Never touch a running process it did not start: no injecting, no attaching, no overlays drawn into
  other processes, no killing by name.
- Never launch games with anti-cheat: the game folder (and two levels up) is checked for
  EasyAntiCheat, BattlEye, Vanguard, `start_protected_game.exe` and similar markers, and the launch is
  refused. Online games with anti-cheat may ban players for a changed `d3d11.dll`.
- Never need root, change system files, or install anything outside the user's own folders.
- Never send data anywhere.

## 6. Live data

- GPUs: `tools/bench/o2gbench/nvml.py` (the bench runner's NVML sampler), one sample per GPU every
  500 ms during a run and every 1 s otherwise, on a background thread at low priority.
- Frames: the run's `frames.csv` (`frame,present_ns,gpu,...`, the format of `core/metrics/frame_log.h`) is read from
  where it was last read every 250 ms; FPS and frame times use the last 1 s and 5 s.
- A run with Open2GPU off writes no frame CSV, so the Live screen shows GPU data only and says so.

## 7. Later (notes only)

- In-game overlay: per `docs/overlay-design.md`, a MangoHud preset now; later a text line drawn by our
  DXVK fork at present. Not a separate Vulkan layer.
- Steam games: only through a wrapper the user adds to a game's launch options by hand
  (`open2gpu run <profile> -- %command%`); the app would never edit Steam's config.
- Windows build of the app; Direct3D 12 / Vulkan profiles when those paths exist.
