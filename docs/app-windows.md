# The app on Windows: readiness note

Status: design note. The app's Python code (not its window) has been run in Windows Python under
Wine (section 6); nothing has been run on a real Windows machine. The app (tools/app) is built and
tested on Linux. This note lists what assumes Linux, what each part would show on
Windows today, how the app could be packaged there, and what the Windows side of the render work
has to provide before the app can start games on Windows.

Words used below:

- **not measured**: the app shows these words when it has no source for a value. It never guesses.
- **render build**: the DXVK fork (`d3d11.dll`, `dxgi.dll`) that splits frames across the two GPUs.
- **frame feed**: `frames.csv` in the run folder, written by the render build. It feeds the Live
  page, the overlay and the reports.

## 1. Already Windows-neutral

These parts use Python and Qt APIs that are the same on both systems. Some of them have small
switches for Windows, listed here.

| Part | Why it is neutral | Tested on Linux by |
|---|---|---|
| Window, pages, dialogs, overlay drawing | Qt Quick with the software renderer (`QT_QUICK_BACKEND=software`). No GPU is used to draw the app. | `TestQmlLoads`, `TestKeyboard`, `TestScaling` |
| App folders | `paths.base()`. On Windows it uses `%APPDATA%\open2gpu` for settings and profiles, and `%LOCALAPPDATA%\open2gpu\state` and `\data` for runs and prefixes. An XDG variable that is set still wins (useful for portable setups). | `TestPaths.test_windows_folders` (simulated) |
| Single instance | `paths.local_socket()`. On Windows this is a plain name, and Qt turns it into a named pipe. On Linux it is a socket file in `$XDG_RUNTIME_DIR`. | `TestPaths.test_windows_folders` |
| Saving files | `fileio.atomic_write()`: a temporary file, then `os.replace` (atomic on NTFS too). The folder flush and `fchmod` are skipped on Windows; the folder's permissions apply instead. | `TestAtomicWrites` |
| Broken settings or profile files | `profiles.repair()` (plain file reads) | `TestBrokenFiles` |
| Error log, error panel, fallback window | `errors.py`, `ErrorPanel.qml`, `ErrorWindow.qml` | `TestErrorLog`, `TestCrashWindow` |
| Profile import and export | JSON, no paths that depend on the system. Path fields are written as `~/...`; on Windows that means the user folder. | `TestProfileFile` |
| Settings checks for files | `Path.is_file()` and similar calls | `TestSettingsChecks` |
| Anti-cheat refusal | It looks for marker file names near the game, using `Path.parts`, which works with `\` paths. | `TestSafety` |
| Free disk space (Health check) | `shutil.disk_usage` | `TestDoctor` |
| Accessibility names and roles | Qt accessibility. On Windows it maps to UI Automation, on Linux to AT-SPI. | `TestKeyboard.test_every_control_has_a_screen_reader_name_and_role` |

## 2. Linux assumptions, and what each shows on Windows

"Today" means what the current code would show if it ran on Windows unchanged. "Real source"
is a candidate for later. None of the candidates has been checked on Windows.

| Part | Linux source | Windows today | Real source on Windows (candidate) |
|---|---|---|---|
| GPU list (Health check, Setup guide "GPUs seen") | sysfs: `/sys/bus/pci/devices/*/class`, `vendor` | No cards found. Must be changed to show "not measured". | DXGI adapter list (`IDXGIFactory6::EnumAdapterByGpuPreference`), or SetupAPI with the display class. Neither needs a GPU job. |
| Driver version | `/sys/module/nvidia/version` | "not loaded". Must be changed to "not measured". | Registry `DriverVersion` of the display adapter, or `nvmlSystemGetDriverVersion` from `nvml.dll` (see the NVML row below). |
| PCIe link speed and width (Setup guide) | The upstream port's `current_link_speed` and `max_link_width` in sysfs | "not measured" (no sysfs tree) | SetupAPI device properties `DEVPKEY_PciDevice_CurrentLinkSpeed`, `CurrentLinkWidth`, `MaxLinkSpeed`, `MaxLinkWidth` |
| Live GPU load, memory, temperature | NVML through `tools/bench/o2gbench/nvml.py`, which loads `libnvidia-ml.so.1` | "No NVIDIA GPU data" (the library name differs) | The same NVML calls from `nvml.dll`. It ships with the driver. Only the library name changes. GPU_STOP still pauses every NVML call. |
| Leftover-process scan after a run | `procs.LinuxProcesses`: `/proc/<pid>/stat` only (never `cmdline` or `environ`) | `procs.UnsupportedProcesses`: nothing is scanned or signalled | A Job Object: every process the game starts belongs to the job, and the app ends the job. This needs no scan. |
| Starting a run | `procs.LinuxProcesses`: `sh run.sh`, which runs `sh game.sh` (Wine or a Linux command), in a new session | Refused with a plain reason before anything starts ("Starting games on Windows is not available yet …"); the dry run says the same | Start the game `.exe` directly, with the variables in its environment, inside a Job Object. Section 4 decides how the DLLs get to the game. |
| Stopping a run | `procs.LinuxProcesses`: `killpg(SIGTERM)`, then `SIGKILL` for what is left | Nothing to stop (no run starts) | Ask the window to close first, then `TerminateJobObject`. |
| Hidden runs (smoke test) | Headless gamescope | Not available. The toggle must be hidden on Windows. | No equivalent yet. The smoke test would show a small window, or run on a second desktop (to be designed). |
| Kinds "Windows (Wine)" and "Linux" | Wine or Proton binary, a Linux command | Wine is not needed. A "Linux" profile makes no sense there. | One kind, "Windows game": the `.exe`, its arguments and its folder. |
| Wine and Proton checks, prefixes | Settings → Wine; app-made prefixes in `data/prefixes` | Shown as missing | Hidden on Windows |
| GPU guard and GPU_STOP | A shell script, called as `guard pre|post <run folder>`; return code 3 or more means stop all GPU work | Fails to start the script | The same contract with a `.cmd`, `.ps1` or `.exe` (section 4) |
| Diagnostics: OS name, kernel | `/etc/os-release`, `platform.release()` | "not measured", and the Windows version number | `platform.win32_ver()` |
| Diagnostics and reports: removing personal details | `report.Scrubber` knows `/`-style home paths and Linux system folders | Windows paths (drive letter, backslashes, the user's own folder) are not shortened. The final leak check still finds the home path, so the bundle is refused rather than saved with it (fail closed). | Teach the Scrubber `\` paths, drive letters and `%USERPROFILE%`, and add Windows system folders to the list kept as they are |
| App-menu entry, icon, file name | `packaging/open2gpu.desktop.in`, `install.sh`, `PKGBUILD`, SVG icon | Not used | A Start-menu shortcut made by the installer, and an `.ico` built from the same SVG (section 3) |
| Open a folder (Open folder buttons) | `QDesktopServices.openUrl` | Works (Explorer) | — |

The smallest useful Windows version is: folders, window, profiles, the "not measured" rows,
diagnostics with the Scrubber extended, and live GPU data through `nvml.dll`. Starting games waits
for section 4.

## 3. Packaging options

| Option | What the user gets | Start-menu entry and icon | Cost and risk | Note |
|---|---|---|---|---|
| Zip with an embedded Python | A folder: python.org's embeddable Python, the PySide6 wheels, the app, and a small `open2gpu.cmd` | — (the user pins it themselves) | Free. A console window flashes unless `pythonw.exe` is used. | Fastest way to let testers try it |
| PyInstaller or Nuitka, one-folder build | `Open2GPU.exe` with its own icon and name | Icon only | Free. Antivirus tools sometimes flag unsigned frozen Python apps. | Gives a real app name in the taskbar |
| Inno Setup installer around the one-folder build | An installer, a Start-menu entry, an uninstaller | ✓ | Free | Recommended once the app starts games on Windows |
| MSIX | A Store-style package | ✓ | Needs a code-signing certificate, which is paid. That is a separate decision, not part of this plan. | Not now |

Code signing removes the SmartScreen warning on first start. It needs a paid certificate, so it is
not part of this plan unless that is decided separately. Recommended path: a one-folder build with
PyInstaller or Nuitka, then an Inno Setup installer around it. Both are free, and both can be
built from Linux in a Windows VM or CI later. Nothing is built for Windows yet.

**Dry run.** `tools/app/packaging/windows-dryrun.py --out <new folder outside the checkout>` lists what the
one-folder build would hold from this repository (the app, its QML, the bench reader it imports, the icon,
`LICENSE`, `NOTICE`, `THIRD-PARTY.md`), checks it (notices present, `SPDX-License-Identifier: MIT` on every
code file, text only, nothing over 1 MiB, no home path or e-mail address) and writes `MANIFEST.json`
(`"built": false`, `"published": false`), `FILES.txt`, `SHA256SUMS` and `LICENSES.md`. The parts a real
build adds from outside (Python, the C runtime, PySide6 and Qt, the notices each of them bundles, the
freezer's start program, the installer) are listed with their licences as their projects state them, marked not checked until the exact versions
are. It runs, fetches and builds nothing. Whether a Windows binary is ever released is still open.

## 4. What the Windows render work must provide

The app needs these answers or files before it can start games on Windows:

1. **How a game gets the render build.** Either the DLLs are copied next to the game's `.exe` (and
   taken away after the run), or some other way. If copying: which files, how a game's own DLLs
   are kept safe, and how the app undoes it after a crash.
2. **The variables.** Confirm that the render build reads the same `O2G_*` variables on Windows
   (`O2G_AFR`, `O2G_SPLIT`, `O2G_CROSS`, `O2G_GPU1`, `O2G_FRAMES_CSV`, `O2G_PACER`, `O2G_PACER_HZ`)
   and `DXVK_CONFIG`, from the process environment.
3. **Which GPU is GPU1.** On Linux `O2G_GPU1` is a PCI address (`0000:0X:00.0`). On Windows: the
   same address, an adapter LUID, or an index. The app's Settings field and its check follow
   that format.
4. **The frame feed.** The render build writes `frames.csv` at `O2G_FRAMES_CSV` (a Windows path),
   with the same columns, and flushes it often enough for the Live page to tail it (about once per
   second or better).
5. **A GPU guard for Windows.** A command with the same contract (`pre` and `post`, the run
   folder, return code 3 or more means stop all GPU work), and where GPU_STOP lives on Windows.
6. **Anti-cheat rules.** Confirm the marker list holds on Windows, and add any Windows-only
   markers. The app refuses those games, as it does on Linux.
7. **Stopping.** Whether closing the game's window is safe for the render build (it flushes
   `frames.csv`), and how long to wait before ending the job.
8. **The smoke test.** A `d3d11smoke.exe` that runs on Windows without Wine, with the same frame
   cap variable.
9. **Driver and GPU facts.** Whether the Health check may read link speeds and the driver version
   through NVML on Windows. NVML is a driver call, so the GPU rules decide this. The alternative is
   SetupAPI, which is read-only.

## 5. Next steps in the app (Linux-side work, no Windows run)

- Make every sysfs-based row say "not measured" when `paths.is_windows()` is true, with tests that
  simulate it. This is the same way `TestPaths` simulates Windows folders.
- Let `nvml.py` pick `nvml.dll` on Windows (one line, plus a test with a fake library name).
- Extend `report.Scrubber` to `\` paths, drive letters and `%USERPROFILE%`, with the same leak
  tests as for Linux.
- Hide Wine, prefix, gamescope and hidden-run controls on Windows. Add a "Windows game" kind.
- Done: runs start and stop through one process interface (`o2gapp/procs.py`). The Linux backend
  holds the `sh`, session, `killpg` and `/proc` code, and an in-memory fake (`test/fakeprocs.py`)
  tests the Runner's start, stop, hard kill, guard post-check, Wine services and pid reuse. Windows
  gets `UnsupportedProcesses` (every start refused) until a Job Object backend is written, once
  section 4 is answered.

## 6. Tested in Windows Python (CPU only, under Wine)

`tools/ci/app-tests-wine.sh` runs `test_app`, `test_titles` and the `qsTr` / pseudo-locale checks of
`test_i18n` in python.org's Windows embeddable Python (3.13, 64-bit), under Wine, with the ANSI code
page (cp1252, no UTF-8 mode). It needs a Wine binary and the unpacked embeddable package, and runs in a
bubblewrap sandbox that cannot reach a GPU or a display: a `/dev` without GPU nodes, no X11 or Wayland
socket, empty `/sys/bus/pci`, `/sys/class/drm` and `/proc/driver`, Wine's display, OpenGL, Vulkan,
Direct3D, CUDA, NVAPI and NVML DLLs turned off, and its own PID namespace. No Qt is loaded.

First run: 155 tests, 45 did not pass. Bugs it found and that are fixed now:

| Bug on Windows | Effect | Fix |
|---|---|---|
| `time.clock_gettime_ns` does not exist there | the dry run and every launch plan crashed | `launcher.clock_offset_ns()` returns "0" without Linux clocks |
| `os.nice` does not exist there | the GPU sampler thread died at its first line: no GPU data, ever | the thread starts without it |
| text files opened without `encoding=` | cp1252 instead of UTF-8: env.txt, run.json, the error log, the diagnostics files and others would fail or garble on non-ASCII text | every text read and write says UTF-8 (`TestPortable` checks all of `o2gapp`) |
| diagnostics files written in text mode | CRLF line ends in the bundle | written with `\n` |
| the test home guard imported `pwd` | no test module could load | the guard watches `%APPDATA%` and `%LOCALAPPDATA%` (from the shell's known folders) |

Now: 163 tests ran, 0 failed. 42 skipped: 30 start games through the Linux process backend (Windows
refuses every start, section 2), 6 are run reports (the Scrubber gap below), 2 kill a child with SIGKILL,
1 uses a FIFO, 1 needs the render build's source, 1 needed the render core's shared title profile cases (not in the
tree at that run; they are now, and the test runs), 1 needs a C++ compiler. 3 are expected failures, the
known gaps below: when one is fixed, the script fails with "unexpected pass" until its mark is removed.

Known gaps (expected failures or skips in Windows Python):

- Run reports and the diagnostics bundle do not shorten Windows paths (`report.Scrubber`, section 2). The
  final leak check then refuses the bundle instead of saving it.
- Settings checks cannot see "not executable" (Windows has no executable bit): a GPU guard or Wine binary
  that is not a program passes the check. Waits for the Windows guard contract (section 4, item 5).

Not testable here (what this setup cannot show):

- The window: QML pages, dialogs, keyboard focus and screen-reader names on Windows (UI Automation instead
  of AT-SPI), high-DPI scaling on Windows. They need PySide6's Windows wheels and a Qt window under Wine;
  a window is a display test, which the GPU rules allow only in a GPU slot and not while `GPU_STOP` is set.
- Starting, stopping and watching a game: no Windows process backend yet (Job Object, section 2).
- Live GPU data through `nvml.dll`: a driver call. NVML is turned off in the sandbox on purpose.
- GPU list, driver version and PCIe links from DXGI or SetupAPI: not written yet (section 2).
- Real NTFS behaviour: `os.replace` over a file another program has open, sharing violations, antivirus
  locks, long paths over 260 characters. Wine maps files to the Linux file system.
- The single-instance named pipe between two real Windows processes, the Start-menu entry and the icon.
- Code signing and SmartScreen (section 3).
