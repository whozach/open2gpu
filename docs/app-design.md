# Open2GPU desktop app: design note (P3, A1)

Goal (roadmap P3): a desktop app to switch Open2GPU on or off per game and watch both GPUs and the
frame rate while a game runs. Code: `tools/app/` (see its README for running and installing).

## 1. What it is

- A normal desktop window (Qt 6 / QML through PySide6, one Python process). It has its own icon, a menu
  entry, and a single instance: starting it again brings the open window to the front.
- No web server, no network, no account. It reads NVML (the NVIDIA driver library) and its own files
  only.
- It draws with Qt's software renderer by default (`QT_QUICK_BACKEND=software`), so the window costs a
  little CPU and no GPU time (not yet measured while a game runs).
- Flat look: solid surfaces, one accent colour, one spacing scale (4/8 px), short fade and slide
  animations (150/200/240 ms, one easing curve). With reduced motion set, every animation is instant.
- Smallest window 1040 x 620 logical pixels; checked at 1x, 1.5x and 2x scale (Hyprland's monitor scale or
  `QT_SCALE_FACTOR`). Long values wrap (run logs) or shorten with "…" (file paths in fields); the frame
  graph keeps its labels in a gutter so the newest frames never cover them.
- Larger text alone: `OPEN2GPU_TEXT_SCALE` (1 to 2; anything else is 1) scales every type size and the
  height of controls, not the rest of the layout. Checked on every screen and in Help at 1, 1.5 and 2 in
  the smallest window and at 1280 x 800: no text outside its card or the window, no two texts over each
  other, no word broken by wrapping (test_backend `TestTextScale`).
- Keyboard: every control is reached with Tab and Shift+Tab, shows focus and has a name for screen
  readers; the Tab order follows the reading order (the rail, then the page top to bottom, left to right
  within a row; test_backend `TestKeyboard`).

## 2. Screens

A narrow rail on the left switches between eight screens.

| Screen | Shows | Actions |
|---|---|---|
| **Games** | One row per profile: name, how it launches (Wine/Proton, Linux, built-in test), on/off switch, split ratio, last run result, a red "Refused: anti-cheat" (or Steam library) line for a game the app never starts, and an amber "One GPU only" line with the reason when its title profile refuses two-GPU rendering. Selecting a row opens the profile editor on the right; for a refused game it starts with a red card that says why, with the README's anti-cheat warning for an anti-cheat game. | Add (or import from a file), edit, delete, export, switch on/off, Launch, Test hidden |
| **Live** | Two GPU cards (load %, VRAM used/total, PCIe link generation and width, PCIe traffic, temperature, power); FPS, average and 1 % low frame time, a frame-time graph of the last ~5 s, and the share of frames each GPU rendered. Shows the running game, or the last run after it ends. A banner shows the GPU state when it is not ok: "GPU work stopped" or "GPU down" (section 6). Below, the overlay view: the compact out-of-game panel (docs/overlay-design.md) fed by the run's growing frame log; it says "No new frames" when the log stops growing and "GPU readings paused" under `GPU_STOP`. | Stop (only processes the app started) |
| **Runs** | One row per launch (newest first): profile, start time, duration, exit code, guard rc (red dot on a guard STOP). For the selected run a result strip: state, duration, guard rc or refusal reason, whole-run frame figures (frames, average FPS, 1 % low, worst frame time, each GPU's share) and the render build's pacer line; then its log. | Open the run folder, show it on Live, Export report |
| **Titles** | The title profiles from the render build (section 3, Title profiles): one row per game and API with its decision as a dot and words (Two GPUs allowed, Two GPUs refused, Untested), the `.exe` it matches, the graphics API, for an allowed title the copy budget, rules and the detection run (frames, MiB copied per frame), the date it was tested, the reason for a refusal ("Starts on one GPU: …") and notes; above, the counts per decision. Read-only. | Import (check a file, then replace the list on Replace), Export |
| **Settings** | GPUs: Two GPUs (default) or One GPU (GPU0 only, section 6). Paths: DXVK build (Windows DLL folder), Wine binary, gamescope, test program; optional PCI address of the second GPU; optional GPU guard. Under each a check while typing (`checks.py`: file-system and sysfs reads only, nothing is started): both DLLs present, Wine executable, gamescope on PATH, PCI address present, guard executable. A "GPU safety" card: guard, where `GPU_STOP` would be and whether it is set, the current GPU state. Where files live. | Save |
| **Health check** | Is this machine ready? One row per check with a green, amber, red or grey dot, and for every warning or failure a plain "What to do". Checks: render build DLLs, Wine, gamescope, smoke test program, two display GPUs (sysfs PCI class files only, no NVML), a driver bound to each, the second-GPU address, GPU guard, `GPU_STOP`, free space for run folders (warn under 2 GiB, fail under 200 MiB), PySide6. Read-only (`doctor.py`): nothing is started and no GPU or driver call is made. Same from the command line: `open2gpu doctor [--json]` (exit 1 = something to fix). | Check again, Open Settings |
| **Setup guide** | Opens by itself on first start (no settings file yet). At the top, always, the anti-cheat warning (the README's words, and that the app's refusal goes by file names and can miss a game). The steps to get going, each with what the app sees now and a "What to do": GPU driver (`/sys/module/nvidia/version` and each card's driver link), GPUs seen (PCI class files; the card's name from the system's PCI ID list when it has one; one card without One-GPU mode is a hint, not a fault; with two cards it says whether they are the one setup tried so far, two identical NVIDIA cards by PCI device ID, or an untested pair; cards of different vendors only are a hint), each card's PCIe link ("slot up to GenX xN, now GenY xM", read from the PCI port the card hangs off, never from the card; cards slow the link when idle; a link narrower than x8 gets a note), the render build (info while unset: it is not published yet; in One-GPU mode "used only in two-GPU mode"), Wine or Proton, the GPU guard, a "Not measured here" step (frame copy speed between the cards, two-GPU speed in a game and whether a game works need a run on two GPUs; not shown in One-GPU mode) and the first game profile. With `GPU_STOP` set an amber "GPU work paused" card shows, the link step and the guard step say "Paused", and no link file is read. Read-only (`guide.py`): files and sysfs, nothing started, no NVML. | Check again, Health check, Open Settings, Go to Games |
| **Results** | A first look at a single-GPU test series (the G3/G5/C0 run folders of the runbook) and the analysers' reports, read from files only. Per cost and stage: runs counted, runs left out, runs with a problem, and per run what its files show (exit code, guard rc before and after, VM record, `guard.invalid`, frames, average FPS, p50/p99 frame time, 1 % low). Problems are named per run (missing file, exit not 0, guard not 0 before or not 0/2 after, a VM during a timed run, not 2000 frames). A series, run or report marked `SIMULATED` gets a loud banner and muted colours. The verdict is the analysers' (the independent check's `*-single-report.md` and the runner's `*-report.txt`), shown as written; when both numbers files are there, the page says whether their numbers agree. Read-only (`results.py`): regular files only, no links, 256 KiB per file, 400 runs. | Open series, Open analysis, Refresh |

The profile editor also shows the exact environment variables a launch will set, so nothing is hidden.

Profile editor details:

- **Inline checks.** Each problem shows in red under the field it belongs to (`profiles.problems()` and
  `safety.check_fields()` return `(field, message)` pairs): empty name, missing or Steam-owned `.exe`,
  anti-cheat next to the game, bad quoting in arguments, a missing Wine binary or working folder. A saved
  profile shows all of them; a new one only for fields already used, until Save or Launch is pressed. Problems
  that are fixed on the Settings page (DXVK build, test program, gamescope) show once in the Launch card
  with an "Open Settings" button. The footer counts the fields to fix.
- **Unsaved changes.** An amber dot and "Unsaved changes" in the footer, a dot on the profile's row, and a
  dot on the Games rail item while another page is open. Selecting another profile or adding one with
  unsaved changes asks first: Keep editing, Discard or Save.
- **Dry run.** Shows exactly what Launch would run now, for the editor's working copy (saved or not):
  the command, the variables set and removed, `run.sh` and `game.sh`, the files a launch writes, and
  whether the launch would start or be refused (with the reasons, including `GPU_STOP`). The scripts are
  built even when a launch would be refused. Nothing is started and nothing is written: `launcher.plan()`
  only computes; only `Runner.start()` makes the run folder. Paths inside the new run folder show as
  `<run folder>`. "Copy all" puts the plain-text form on the clipboard. Same from the command line:
  `open2gpu dry-run <profile> [--json]` (exit 0 = would start, 1 = would be refused).

Run report (Runs → Export report, or `open2gpu report <run> [--stdout]`): `report.md` in the run folder,
Markdown that can be shared. It holds the result (state, exit code, duration, guard pre/post rc and what a
STOP means), the settings used (split, frame copy, pacer and its rate, DXVK config, the variables the app
set), the render build's pacer line, whole-run frame figures and each GPU's share. Anything the app did not
measure says "not measured" with the reason: frame figures when Open2GPU was off or no frame log exists,
the pacer when the build wrote no pacer line, and always GPU load, VRAM, power, temperature and PCIe
traffic (the app shows them live but keeps no samples per run). No personal paths (`report.py`): paths in
the run folder are shown relative to it (`<run folder>/frames.csv`), every other path as its last part and
a short hash (`DemoGame.exe #1a2b3c4d`), and the user and host names are replaced. GPU guard files are
listed, not copied; the log is not copied.

Diagnostics (Help → Save diagnostics, or `open2gpu diagnostics [--out DIR] [--no-zip]`): one folder and
a zip of it in `$XDG_STATE_HOME/open2gpu/diagnostics/`, to attach to an issue. It holds versions (app,
Python, PySide6, Qt, kernel, OS, the NVIDIA driver from `/sys/module/nvidia/version`; the render build
and Wine versions say "not measured"), the settings with their checks, the health check, a summary of
each profile without its command line, arguments or paths, the newest run's report, that run's GPU guard
files listed (text files up to 32 KiB copied), the GPU_STOP state with the first lines of its reason and
whether `GPU1_IN_VM` is set (`gpu1-in-vm.txt`).
Everything is redacted like the run report, plus e-mail addresses, Steam IDs and the values of variables
whose names contain STEAM, TOKEN, PASS, SECRET, LOGIN, ACCOUNT, AUTH, COOKIE, SESSION or API_KEY; system
paths such as `/usr/bin/gamescope` stay readable. No Steam or game account file is read and the run log is
not included. A last check searches every file for the home path, user name, host name, e-mail addresses
and Steam IDs; if one is found the bundle is deleted and nothing is saved. Reads files and sysfs only.

Keyboard: every control is reachable with Tab, in reading order: the rail, then the page (list, then
editor). Buttons press with Enter or Space, switches flip with Space, segmented choices move with the
arrow keys (Home and End jump to the ends), steppers change with the arrow keys or + and -. List rows
(games, runs) and rail items select with Enter. A blue outline marks keyboard focus only (mouse clicks
do not take focus), and a focused control scrolls into view. An open dialog (dry run, unsaved changes,
delete, import, Help) takes focus on its safe button, keeps Tab inside itself and closes with Escape. A test
walks the focus chain of every page offscreen and fails if a visible control cannot be reached.

Keyboard shortcuts, also in the app's Help (F1, Ctrl+/ or "Help and shortcuts" at the foot of the rail). The list lives in
`o2gapp/shortcuts.py`; a test checks that this table matches it and that every shortcut in the QML is in it.

| Where | Keys | What it does |
|---|---|---|
| Anywhere | Ctrl+1 … Ctrl+8 | Go to Games, Live, Runs, Titles, Settings, Health check, Setup guide, Results |
| Anywhere | F1 or Ctrl+/ | Show or hide Help (keyboard shortcuts, Save diagnostics) |
| Anywhere | Tab or Shift+Tab | Next or previous control (a blue outline shows keyboard focus) |
| Anywhere | Escape | Close a dialog, Help or the Add menu |
| Controls | Enter or Space | Press a button, open a list row or rail item, flip a switch |
| Controls | Left or Up | Choices (such as Windows, Linux, Smoke test): previous option |
| Controls | Right or Down | Choices: next option |
| Controls | Home or End | Choices: first or last option |
| Controls | Left, Down or - | Number steppers: one smaller |
| Controls | Right, Up or + | Number steppers: one larger |
| Games | Ctrl+S | Save the profile being edited (when it has changes) |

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
| `split_auto` | `false` | Opt-in: let the render build choose the ratio. Saved, not sent yet (see 4) |
| `pacer` | `tick` | Frame pacer: `tick` (default), `ema` (opt-in, chosen explicitly) or `off`. Choosing `ema` shows a short note under the control (`profiles.PACER_NOTES`); the other choices show none |
| `pacer_hz` | `0` | Tick rate, 1 to 1000 Hz; `0` = auto: the smoke test's frame cap, else the primary display's refresh rate (window only) |
| `frames_in_flight` | `2` | 1 to 4: DXVK's frame latency |
| `cross` | `link` | How GPU1's frames reach GPU0: `link` or `staging` |
| `hidden` | `false` | Run inside a headless gamescope (nothing shows on any screen) |

**Profile files (export and import).** Export (editor footer, or `open2gpu export <profile> [-o FILE]`)
writes one JSON file: `{"format": "open2gpu-profile", "version": 1, "app_version": ..., "profile": {...}}`,
where `profile` holds the keys above (not the id). Paths under the home folder are written as `~/...` (the
launcher expands `~`); the command line and arguments are kept as written, so check them before sharing.
Import (Games → Add → From a file…, or `open2gpu import FILE [--check | --replace | --copy]`) never starts
anything and reads a file only if it is a regular file of at most 64 KiB. It rejects, listing every reason:
invalid JSON or UTF-8, a key given twice, `NaN`/`Infinity`, another format, a newer format version,
unknown keys (including `id`, environment variables such as `O2G_PACER_DIV`, or an `env` table), a value
of the wrong JSON type (`true` is not `1`, `60.0` is not `60`, `"60"` is not `60`), the editor's own range
checks (`pacer` tick, ema or off; `pacer_hz` 0 to 1000; `frames_in_flight` 1 to 4; `split` 1 to 99 each;
`cross`; `hidden_size`), control characters such as line breaks in any text, and paths that do not start
with `/` or `~/`. The app shows what the profile would run before saving. A profile with the same name is
never replaced silently: the dialog offers Keep both or Replace, and the command line needs `--copy` or
`--replace`. The profile's file name comes from its name (letters, digits and dashes only), always inside
the profiles folder. The render build does not read a pacer divider (`O2G_PACER_DIV` is read by the
afrtest tool only), so profiles have none.

Other app files: `settings.toml` next to the profiles; run folders (log, frame CSV, environment, run
record) in `$XDG_STATE_HOME/open2gpu/runs/`; Wine prefixes the app makes in
`$XDG_DATA_HOME/open2gpu/prefixes/<id>/`; window size and position in `$XDG_STATE_HOME/open2gpu/`.

### Title profiles

The render build's per-title profiles (`o2gapp/titles.py`) say, per game and graphics API, whether it may
split the game across both GPUs (`afr`: allowed, refused with a reason, or untested), its copy budget (MiB per
displayed frame; `null` is the build default, 0), a rule per resource class, and the detection run the entry
comes from. The format (`open2gpu-title-profiles`, version 1) belongs to the render core:
`docs/title-profiles.md`; `core/profile/title_profile.cpp` is the reference loader. The app reads it with the
same rules, so a file the build rejects is rejected here too: at most 1 MiB of a regular file, UTF-8 without a
byte order mark, nothing after the document, no duplicate keys, no NaN or infinity, numbers of at most 32
characters and integers within 64 bits, nesting depth 8, at most 2048 items in a list and 64 keys in an
object, no lone surrogate, every key present and no other, exact types, ids `a-z0-9-`, a file name (no folder
or wildcard) to match, no control, invisible or text-direction characters, real dates, an allowed title only
with a real (not simulated) detection run of 100 frames or more that copies every class it saw within the
budget, a reason for every refusal, and no run or rules for an untested title. The first problem of each entry
is listed with its JSON path (up to 20). `test/test_titles.py` runs the core's shared cases
(`core/profile/cases`: 8 files to accept, 62 to reject) when they are there.

A good file replaces the app's copy (`title-profiles.json` in the settings folder), written again from the
checked entries, only after Replace; nothing is started. Games match an entry by their `.exe` file name (ASCII
case ignored; one entry per API), Linux games by the program of their command. "Refused" is a decision, not a
launch refusal: the game still starts, on one GPU. The Games list shows an amber "One GPU only" line with the
reason, the editor shows the entry and says there is no override, and the app offers none. A launch with
Open2GPU on gets only the file's path, in `O2G_TITLE_PROFILES` (shown in the dry run), never values from it;
the render build reads the file and splits only an allowed title. No entry, untested, refused or an invalid
file all mean one GPU. A saved copy that cannot be read shows its reason on the page, counts as an empty list
and is not passed to a launch.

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
| `frames_in_flight` | | `DXVK_CONFIG="dxgi.maxFrameLatency = N"` (upstream DXVK option) |
| `pacer` | | `O2G_PACER=tick\|ema\|off`; for `tick` also `O2G_PACER_HZ=<rate>` when a rate is known |
| `split_auto` | | nothing yet (below) |

   The app sets only variables the render build reads. Checked in the DXVK fork's source
   (`env::getEnvVar` calls, branch `o2g/afr`): `O2G_AFR`, `O2G_SPLIT` (`a:b`, 1..64 each, no `auto`),
   `O2G_CROSS`, `O2G_GPU1`, `O2G_FRAMES_CSV`, `O2G_FRAMES_CLOCK`, `O2G_CLOCK_OFFSET_NS`, `O2G_WARMUP`,
   `O2G_DETECT`, `O2G_VERIFY_CSV`, `O2G_SNAPSHOT(_DIR)`, `O2G_PROBE_LINK`, and (AFR mode only)
   `O2G_PACER` and `O2G_PACER_HZ`. What the build does with the pacer, as of branch `o2g/afr`:
   `tick` holds presents on a fixed grid only when `O2G_PACER_HZ` is set (otherwise it logs "no tick
   rate" and holds nothing), so the app sends a rate with `tick` whenever it knows one, and the editor
   says when it does not; `ema` is logged as not part of this build and holds nothing, which the editor
   states; `off` holds nothing. The default launch path never sets `ema`. Auto split is not read there
   yet (it exists as `afrtest --split auto`), so `split_auto` is saved and not sent and the fixed ratio
   runs. Frames in flight needs no variable of its own; DXVK's `dxgi.maxFrameLatency` is it.
   `test_fork_reads_every_variable_we_set` (run with `O2G_FORK_SRC=<fork checkout>`) fails if the app
   sets a name the fork does not read, or if the fork starts reading one of the old reserved names
   (`O2G_PACING`, `O2G_SPLIT_AUTO`, `O2G_FRAMES_IN_FLIGHT`). Older profiles with `pacing = false` load
   as `pacer = "off"`, `pacing = true` as the default.
   After a run, the build's last "O2G: pacer ..." line (log.txt and the DXVK logs in the run folder;
   the end-of-run summary "n of m presents held, avg X ms, max Y ms" wins over the start line) is kept
   as `pacer_result` in the run record and shown under the run's header on the Live page.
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
   `game.sh` outlives the SIGTERM and waits for its program, so with a GPU guard the post check runs only
   once the program is gone (after the SIGKILL when it ignores SIGTERM), not while it may still hold a GPU.

## 5. What the app must never do

- Never change Steam's files, libraries, launch options or prefixes: an exe or prefix inside a Steam
  library (`steamapps`, `compatdata`) is refused, and Steam games are not launched in this version.
  Proton's Wine binary may be picked as the Wine to use; it is only executed, never changed.
- Never touch a running process it did not start: no injecting, no attaching, no overlays drawn into
  other processes, no killing by name.
- Never launch games with anti-cheat: the game folder (and two levels up) is checked for
  EasyAntiCheat, BattlEye, Vanguard, `start_protected_game.exe` and similar markers, and the launch is
  refused. Online games with anti-cheat may ban players for a changed `d3d11.dll`. The Games list and
  the editor say why a game is refused; for anti-cheat they show the README's warning (a warning, not a
  way around it: the app never hides from, spoofs or bypasses anti-cheat).
- Never need root, change system files, or install anything outside the user's own folders.
- Never send data anywhere.

### Errors and broken files

- **Saving:** every file the app writes (profiles, settings, run records, run files, reports,
  exports, window size) goes through `fileio.atomic_write`. It writes a hidden temporary file in the
  same folder, flushes it to disk, renames it over the old file and flushes the folder. A crash, a
  kill or a full disk at any moment leaves the old file or the new one, never half of one. A test
  kills a child process (SIGKILL) in the middle of saving a profile and of saving new settings.
- **Broken files at start:** a settings or profile file that cannot be read is moved aside before
  anything loads. This covers invalid TOML, text that is not UTF-8, a folder in its place, and a file
  over 256 KiB. The file is renamed to `<name>.broken-<time>` and kept for the user. A toast says so,
  and the Health check lists each one with the reason. Values of the wrong type fall back to the
  default for that field. Temporary files a crash left behind are removed after an hour.
- **Uncaught errors:** `errors.py` catches every uncaught error: Python errors (also in slots called
  from QML and in worker threads) and JavaScript errors in QML. It writes each one to
  `$XDG_STATE_HOME/open2gpu/errors.log` (capped at 256 KiB) and shows the error panel over the
  window. The panel has the error in one line, details on request, and Save diagnostics, Copy
  details, Keep using and Quit. Other QML warnings are only logged. When a Python slot error comes
  back from QML as a JavaScript "Error:", it is shown once.
- **A window that cannot be built:** if `Main.qml` does not load, or the backend fails while
  starting, a self-contained fallback window (`ErrorWindow.qml`: no theme, no app components) shows
  the reason and offers Save diagnostics and Quit. The window never opens blank.
- **Diagnostics after an error:** the bundle includes `errors.txt` (the end of the error log,
  redacted). Each part of the bundle is made on its own, so one failing part leaves the others.

### Accessibility

- Every keyboard-reachable control has a screen-reader name and role. The roles are: button, check
  box (switches), combo box (choices, read as "Launch kind: Windows"), spin box (number steppers),
  editable text (fields), page tab (rail) and list item (game and run rows). The dialogs have the
  dialog role; the error panel and toasts have the alert role. Screen readers can also call each
  control's actions (press, toggle, increase, decrease).
- `TestKeyboard.test_every_control_has_a_screen_reader_name_and_role` walks every page, Help and
  the error panel offscreen and reads each control through Qt's accessibility interface, the same
  one AT-SPI uses.
- Keyboard only (`TestKeyboard.test_keyboard_only_walkthrough`): each of the seven pages is opened with
  its Ctrl+number shortcut and once from the rail with Tab and Enter; Tab goes round every control and
  comes back to the first, Shift+Tab visits the same controls in reverse. Each control that gets focus
  shows it (the focus ring, or the border of a text field or the run log), is scrolled into view, and has
  a screen-reader name. Help (F1), the profile and title import dialogs and the dry run keep Tab inside
  themselves: while one is open the rail and the page behind it are out of the Tab order, and Escape
  closes it. The Runs page's log is reachable with Tab ("Run log"), so it can be read and scrolled with
  the keyboard.
- Contrast (`TestContrast`, WCAG 2.2): all text colours, including the green, amber and red states,
  the muted grey and the accent, reach 4.5:1 on every surface (background, rail, card, raised,
  hover). Outlines of fields, choices, steppers and switches (`Theme.lineInput`) reach 3:1. To get
  there, `Theme.muted` went from `#6b6f78` (3.2:1 on hover) to `#858992`, and switches that are off
  are now drawn as an outline. States do not rely on colour alone. Setup guide steps and Health check
  rows show a word next to the dot or ring (Done or OK, To fix, To check, Paused, Info). Run rows say
  ok, exit N, stopped or not started. The two dots in the rail (a run is live, unsaved edits) are
  colour only on screen; screen readers hear them in the rail item's description.

## 6. Live data

- GPUs: `tools/bench/o2gbench/nvml.py` (the bench runner's NVML sampler), one sample per GPU every
  500 ms during a run and every 1 s otherwise, on a background thread at low priority. Every NVML call,
  opening NVML included, runs on that thread, so a GPU stuck in the driver cannot freeze the window.
- GPU state, shown as a banner on the Live page and checked before every launch:

| State | When | Live page | Launch |
|---|---|---|---|
| ok | both GPUs answer | GPU cards | allowed (other checks still apply) |
| GPU work stopped | the stop file `GPU_STOP` exists (`$O2G_GPU_STOP_FILE`, else next to the GPU guard's folder) | amber banner; GPU readings paused, no NVML call at all | refused |
| GPU1 in a virtual machine | the file `GPU1_IN_VM` exists (`$O2G_GPU1_IN_VM_FILE`, else next to `GPU_STOP`), or `GPU1_VM_ONLY` next to it (GPU1 kept for a virtual machine for good) | amber banner (also on Games and Setup guide); GPU0 alone is read, no NVML call or sysfs read names GPU1 | refused, every launch (also "off" and smoke tests: they load the same DLLs, which list the GPUs) |
| First GPU1 check not passed | only where the test scripts' two-GPU gates are in use (`tools/pair-refuse.sh` in the stop file's folder): no `GPU1_TOUCH_OK` next to `GPU_STOP` with the line `boot_id=<this boot>` (missing, an earlier boot's, or this boot's id unreadable) | unchanged; Health check row "First check of the second card" (Info; OK once passed, "not a measurement") | Open2GPU on: refused; Open2GPU off: allowed |
| One-GPU mode | Settings → GPUs: One GPU (`gpu_mode = "one"`) | GPU0 card alone; one GPU is all that is expected (no "only 1 of 2"); no NVML call or sysfs read names GPU1 | Open2GPU on: refused ("turn Open2GPU off to start it"); Open2GPU off and the smoke test with Open2GPU off: allowed |
| GPU down | a GPU's reading fails ("No answer" on its card), one NVML call has waited more than 5 s (the GPU is named), or only 1 of 2 GPUs is visible | red banner | refused |
| no data | NVML missing or cannot open | amber line | allowed |

  `run.sh` also checks the stop file, `GPU1_IN_VM` and `GPU1_VM_ONLY` itself when it starts, and the GPU guard wraps every run
  (section 4 of the app README). A run that is already going when `GPU_STOP` appears is not stopped by
  the app (it never signals a process on its own): readings pause, no new run starts, and Stop still works
  with the guard's post check (`test/test_e2e.py`, `test_gpu_stop_mid_run`).
- Frames: the run's `frames.csv` (`frame,present_ns,gpu,...`, the format of `core/metrics/frame_log.h`) is read from
  where it was last read every 250 ms; FPS and frame times use the last 1 s and 5 s.
- A run with Open2GPU off writes no frame CSV, so the Live screen shows GPU data only and says so.

Run record (`run.json`) fields read from the run's files once the run has ended, and kept:
`guard_pre_rc` and `guard_rc` (from `log.txt` tags), `pacer_result` (the build's last "O2G: pacer"
line), `frame_summary` (`frames`, `avg_fps`, `low1_fps` from the 99th-percentile frame time, `max_ms`,
`share` per GPU). Records written by older versions get them the first time the run list is read.
A run folder from the rehearsal (`"simulated": true` in `run.json`, or a `SIMULATED` file in the folder;
[rehearsal.md](rehearsal.md)) is listed like any run; its report starts with a "SIMULATED run" line and
has a Simulated row, so an exported report cannot pass for a measurement.

## 7. Later (notes only)

- Overlay: per `docs/overlay-design.md`, a MangoHud preset now. The out-of-game panel (option C) is on the
  Live page, fed by tailing the run's frame log; a panel on its own on a second screen and a lower-latency feed
  than the file wait for the render-core owners. Later, if needed, a text line drawn by our DXVK fork at
  present. Not a separate Vulkan layer.
- Steam games: only through a wrapper the user adds to a game's launch options by hand
  (`open2gpu run <profile> -- %command%`); the app would never edit Steam's config.
- Windows build of the app (readiness: `docs/app-windows.md`); messages and what to do: `docs/app-faq.md`; Direct3D 12 / Vulkan profiles when those paths exist.

## 8. Code map and tests

| Part | File | What it does |
|---|---|---|
| Entry point | `o2gapp/main.py` | Window (single instance, first start opens the Setup guide) and the command line: `run`, `list`, `env`, `dry-run`, `report`, `doctor`, `diagnostics`, `export`, `import` |
| Window bridge | `o2gapp/backend.py` | Properties and slots the QML pages use |
| Errors | `o2gapp/errors.py`, `o2gapp/errorui.py` | Error log, hooks for uncaught Python and QML errors, the fallback window's helper |
| Safe files | `o2gapp/fileio.py` | Atomic writes, reads that say why a file is unreadable, leftover temporary files |
| Folders | `o2gapp/paths.py` | XDG folders on Linux, `%APPDATA%` and `%LOCALAPPDATA%` on Windows, the single-instance socket |
| Profiles | `o2gapp/profiles.py` | Profile and settings files (TOML), validation per field, the variables a launch sets |
| Diagnostics | `o2gapp/diagnostics.py` | The redacted bundle for issue reports, with a final leak check |
| Profile files | `o2gapp/profile_io.py` | Export one profile as JSON; strict, read-only check before import |
| Safety | `o2gapp/safety.py` | Launch refusals per field: Steam, anti-cheat, missing files; `refusals()`: why a game never starts, for the Games list and the editor |
| Title profiles | `o2gapp/titles.py` | The render core's per-title profiles, format v1 (allowed, refused, untested; copy budget; rules; detection run): strict check, import, export, matching a game, the `O2G_TITLE_PROFILES` path for a launch |
| Launches | `o2gapp/launcher.py` | Plan (run.sh, game.sh), dry run, start and stop, run records, guard results |
| Processes | `o2gapp/procs.py` | One interface for starting, identifying and ending a run's processes: Linux (`sh`, own session, `killpg`, `/proc/<pid>/stat` only), a refusing backend for Windows, and an in-memory fake for tests (`test/fakeprocs.py`) |
| Live data | `o2gapp/live.py` | GPU sampler (NVML on its own thread, paused by `GPU_STOP`), GPU state, frame log reader |
| Settings checks | `o2gapp/checks.py` | One check per Settings field |
| Health check | `o2gapp/doctor.py` | Machine check from files and sysfs (`$O2G_SYS_PCI` / `$O2G_SYS_MODULE` point tests at a made-up tree) |
| Setup guide | `o2gapp/guide.py` | First-start steps from files and sysfs; PCIe links from the ports, none under `GPU_STOP` |
| Run report | `o2gapp/report.py` | report.md without personal paths |
| Results | `o2gapp/results.py` | Reads a single-GPU series folder and the analysers' outputs for the Results page (problems per run, SIMULATED, agreement of the numbers files) |
| Overlay model | `o2gapp/overlay.py` | Frame records to what an overlay panel shows |
| Shortcuts | `o2gapp/shortcuts.py` | The keyboard shortcut list for the Help dialog and this document |
| Messages | `o2gapp/strings.py` | Every message the Python code writes for people (window, command line and `--help`, dry run, report.md, diagnostics bundle), keyed, for a later translation. Not yet in it: QML labels (`qsTr` later), fixed tokens that tools read |
| Pages | `qml/*.qml` | Games, Live, Runs, Titles (`TitlesPage`, `TitlesImportDialog`), Settings, Health check, Setup guide, Results (`ResultsPage`), Help (`HelpDialog`: diagnostics, known limitations, shortcuts), profile import (`ImportDialog`), the error panel (`ErrorPanel`) and the fallback window (`ErrorWindow`), and shared controls (`Btn`, `Toggle`, `Seg`, `Stepper`, `Field`, `SettingRow`, `FocusRing`) |
| Packaging | `packaging/` | Icon, menu entry, Arch PKGBUILD draft (not published) |

Tests run on the CPU only, with no window on any screen and no GPU call:

- `test/test_titles.py`: title profiles, format v1: hostile files (broken JSON, not UTF-8, a byte order mark,
  text after the document, duplicate keys, NaN, huge or long numbers, deep nesting, too large, a pipe or a
  device instead of a file, too many titles or keys, unknown and missing keys, wrong types, out-of-range
  budgets, paths and wildcards instead of file names, a right-to-left override, a lone surrogate, impossible
  dates, a simulated run, inconsistent run counts, each rule per decision, duplicates), import and export, a
  refused title still starting on one GPU with only the file's path passed, and the core's shared cases.
- `test/test_app.py`: profiles, variables, safety, plans and dry run, runner and guard (fake guard
  scripts), GPU states (fake NVML), frame figures, health check (synthetic sysfs), run reports (synthetic
  run folders), overlay model (synthetic frames), following a growing frame log (half-written last line,
  truncated or replaced file, missing file, broken lines), profile import with hostile files, the
  diagnostics bundle (planted home path, user, host, e-mail, Steam ID and secrets must not appear), the
  setup guide (made-up sysfs: links, narrow link, no ports, one GPU, no driver, `GPU_STOP`), atomic
  writes (a child killed mid-save), broken settings and profile files, the error log, the Runner on a fake process table (stop order,
  hard kill, guard post-check, Wine services, pid reuse, adopted runs, refused on Windows), and that
  every message quoted in `docs/app-faq.md` is still in the code; `TestPortable`: text files are read and
  written as UTF-8 and no module needs a Unix-only module to load. Every test
  uses a made-up sysfs tree (`test/fakegpu.py`), never the machine's.
- `test/test_backend.py`: backend slots, the main window loading without QML warnings, keyboard reach on
  every page, the overlay panel drawn offscreen, the Live overlay fed by a growing log (stale, ended,
  `GPU_STOP`), every page at 1.5x and 2x scale in the smallest window, the command line, paths, install
  in a temporary home, packaging files, the error panel and fallback window, screen-reader names and
  roles of every control, theme contrast, the Windows folder layout (simulated), and the AppImage recipe
  (AppDir layout, its starter offscreen with NVML blocked, no personal path inside).
- `test/test_i18n.py`: every user-visible QML string inside `qsTr()`, and every page, dialog and panel in
  the pseudo-locale (`OPEN2GPU_PSEUDO_LOCALE=1`: `[[ ]]`, 30 % longer) at 1040x620, scale 1 and 2, scrolled
  top to bottom: no cut, elided or overlapping text, nothing untranslated, no QML warning (`test/pseudoshot.py`).
- `test/test_e2e.py`: a profile of every launch kind (native, Wine, Proton's Wine, hidden through gamescope,
  the smoke test) started through the Launch slot with stand-in Wine, wineserver, gamescope and guard and a
  CPU-only game: run to the end, stopped, crashed (SIGSEGV), hung (ignores SIGTERM, with a child: only its
  own processes end, an identical program outside the app keeps running), and `GPU_STOP` appearing
  mid-run; the run folder, run record, toasts and report are checked each time.
- `test/snap.py`: offscreen screenshots of any page and state for review (fake GPU data);
  `test/fakegame.py` is a CPU-only stand-in game that writes a frame log.

