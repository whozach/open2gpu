# D3D11 test titles for P2 and how to launch them on our DXVK build (W5)

> This describes code in a fork that is not published yet.

Builds on a list of candidate titles and their licence notes, kept outside this repository; this file adds how each title runs through **our** DXVK build. Nothing here was downloaded or launched except our own `tools/d3d11smoke`.
Tags: [ran] = run on the project's test PC. [unverified] = not tested. The licence column is a reading of each licence, not advice.

## Ranked list

| # | Title | API | Why | GPU-bound at 1440p? | Temporal data | Licence / cost | State |
|---|---|---|---|---|---|---|---|
| 1 | **Our `tools/d3d11smoke`** (MIT) | D3D11 | Fully ours, frame-locked, exact image hash per run; Map(DISCARD) upload every frame | Yes, by `--loops` (2048 loops at 1440p = 2.63 ms GPU per frame) | None | MIT | [ran] offscreen through our build, Wine and native. Needs a swap-chain mode for P2 present tests |
| 2 | **Unigine Heaven 4.0 Basic, Windows build** | D3D11 (also D3D9) | Classic tessellation-heavy flythrough; MSAA, no TAA [unverified] | Likely with extreme tessellation + 8x MSAA [unverified] | None expected [unverified] | Free, evaluation/educational use only, no redistribution, no commercial use | Not downloaded. **the copy downloaded for the bench is the Linux build (OpenGL), which does not use DXVK.** P2 needs `Unigine_Heaven-4.0.exe` (260 MB) |
| 3 | **Unigine Valley 1.0 Basic, Windows build** | D3D11 (also D3D9) | Same engine, outdoor scene | Likely [unverified] | None expected [unverified] | Same as Heaven | Not downloaded (`Unigine_Valley-1.0.exe`, 359 MB) |
| 4 | Diligent Engine samples (Apache-2.0) | D3D11/D3D12/Vulkan from one code base | Open source, scriptable; same scene on D3D11 (DXVK) and Vulkan (later layer) | Pick heavy samples [unverified] | Some samples have TAA [unverified] | Apache-2.0 | Source only; now buildable here with llvm-mingw [unverified] |
| 5 | Microsoft DirectX-SDK-Samples (MIT) | D3D11 | Small API-feature tests: UAVs, deferred contexts, queries, compute (step D/F checks) | Mostly light | Some | MIT | MSVC projects; needs a CMake/mingw port [unverified] |
| 6 | Unigine Superposition Basic (Windows) | D3D11 | Heavier modern scene | Very likely | Check preset [unverified] | Same family as Heaven; 1.34 GB | Needs the maintainer's OK (size) |
| 7 | Shadow of the Tomb Raider Demo (Steam 974630) | D3D11/D3D12 | Real game with TAA: tests step F | Likely at max [unverified] | TAA | Free, Steam account action | Needs the maintainer's OK; runs only through Steam |
| — | GravityMark 1.89 | Vulkan/D3D12/D3D11 [D3D11 unverified] | Has its **own** explicit AFR/SFR multi-GPU mode: a ceiling for "what explicit AFR achieves on these two cards over PCIe" | Built to be | None | EULA 3.6(c) bans use "with applications other than" GravityMark: hooking it with our DXVK is **risky**; use only as a reference run of its own mGPU mode, if the maintainer accepts the EULA | Downloaded by the performance tester, not extracted (EULA pending) |
| — | DX9 / DX10 | DXVK covers both (`d3d9.dll`, `d3d10core.dll` are in our build) | See [D3D9 and D3D10 titles](#d3d9-and-d3d10-titles) | | | | Later; P2 is D3D11 only |

Excluded (never run): any online or anti-cheat title.

## How each is launched on our build (all hidden from the desktop screens)

Common pieces, from `docs/dxvk-build.md` and `tools/d3d11smoke/run-wine.sh`:
- Our DLLs: `d3d11.dll` + `dxgi.dll` from the fork's `out/win64/bin`, placed next to the game's `.exe`, with `WINEDLLOVERRIDES="d3d11,dxgi=n"`.
- Wine: Proton Experimental's `files/bin/wine` with a **private prefix** (not any Steam prefix). Copy Proton's `lib/vkd3d/x86_64-windows/libvkd3d*.dll` next to the exe if the title uses `d3dcompiler_47`.
- Hidden: run inside `gamescope --backend headless -W 2560 -H 1440 -- ...` with the session's `DISPLAY`/`WAYLAND_DISPLAY` removed. Gamescope's headless backend gives Wine an invisible X server and a Vulkan WSI, so swap-chain games can present. Without any display, Wine stalls during DXVK start-up (seen with Proton 11).
- GPU choice: Mesa's device-select layer with `DRI_PRIME=pci-<GPU's PCI id>` and `MESA_VK_DEVICE_SELECT_FORCE_DEFAULT_DEVICE=1` (both cards have the same name, so name filters cannot pick one). Use GPU1 for 1-GPU tests (GPU0 drives the desktop).
- Proof that our build ran: `DXVK_LOG_LEVEL=info DXVK_LOG_PATH=<dir>`; first lines `DXVK: v3.2` and `Build: x86_64 clang 23.1.7` (the upstream Proton DXVK says 3.1.1 and a different build).
- Frame times: d3d11smoke prints them itself; for games use MangoHud logging inside gamescope (the test harness, `--frames mangohud --gamescope-headless WxH`) or `DXVK_HUD` (visible only inside the headless gamescope).

Per title:
1. **d3d11smoke**: `tools/d3d11smoke/run-wine.sh --frames 300 --loops 2048 --size 2560x1440` (Wine) or the native binary with `DXVK_WSI_DRIVER=SDL3 SDL_VIDEO_DRIVER=offscreen`. [ran]
2. **Heaven / Valley (Windows)**: install once into the private prefix, headless: `wine Unigine_Heaven-4.0.exe /VERYSILENT /DIR=...` [unverified: installer type and switches], then start the engine directly without the Qt launcher, e.g. `heaven.exe -video_app direct3d11 -video_fullscreen 0 -video_width 2560 -video_height 1440 -sound_app null -extern_define RELEASE,QUALITY_ULTRA,TESSELLATION_EXTREME ...` [unverified: flags from the Phoronix Test Suite Wine profile, not tested; the licence notes say the Basic edition lacks "Command Line Automation", so the benchmark-run trigger may need the launcher]. `-sound_app null` keeps it silent.
3. **Diligent samples**: build with llvm-mingw, run `Sample.exe --mode d3d11` in headless gamescope [unverified].
4. **Steam titles (SotTR demo)**: need Steam running and a launch option (`WINEDLLOVERRIDES="d3d11,dxgi=n" %command%` plus our DLLs in the game folder): both are changes to the user's Steam setup and need the maintainer's OK. Not for the first P2 runs.

## D3D9 and D3D10 titles

Notes only (2026-12-08): nothing below was run. Free or already owned titles only; no online or anti-cheat title.

What our build does with each API (read from the fork's source):
- **D3D9** has its own device in `d3d9.dll`. The fork changes nothing there but the version text, so a D3D9 title on our build runs DXVK's D3D9 path on **one GPU**: `O2G_AFR` has no effect on it. A D3D9 run checks picture and stability only. DXVK writes its D3D9 log to `<exe>_d3d9.log`, and `tools/d3d11smoke/dxvk-info.sh` reads the descriptor-heap and binding-model lines from it.
- **D3D10** goes through `d3d10core.dll`, whose `D3D10CoreCreateDevice` creates a D3D11 device in our `d3d11.dll`. That is where the Open2GPU device code is, so a D3D10 title with `O2G_AFR` set would get the second device, as a D3D11 title does. This has never run. Until a D3D10 run has passed the hash check, D3D10 runs leave `O2G_AFR` unset.
- Both get descriptor heaps off (`DXVK_CONFIG="dxvk.enableDescriptorHeap = False"`), as D3D11 runs do.

| Title | API | Cost / owned | Bitness | DLLs from our build | What it can show | State |
|---|---|---|---|---|---|---|
| Unigine Heaven 4.0 Basic, Windows build | D3D9 and D3D11. The launcher script offers `-video_app direct3d9`, `direct3d11` and `opengl`; its basic preset is `direct3d9`. No D3D10 mode. | Free Basic edition; already downloaded and installed into a private prefix (not Steam) | 32-bit (PE32) | win32 `d3d9.dll` | The D3D9 path on one GPU next to the same scene in D3D11. The D3DX9 helper it needs ships in its `bin/` folder. | Not run. The Windows dry run below passes. |
| Unigine Valley 1.0 Basic, Windows build | D3D9 and D3D11 (same launcher) | As Heaven | 32-bit (PE32) | win32 `d3d9.dll` | As Heaven, outdoor scene | Not run |
| Microsoft DirectX-SDK-Samples, `C++/Direct3D` (D3D9) and `C++/Direct3D10` | D3D9: 33 samples. D3D10: 37 samples, among them `SimpleSample10`, `Instancing10`, `ParticlesGS`, `SoftParticles`. Listed from the repository on GitHub. | MIT, source only | We choose (build both) | win32 or win64 `d3d9.dll`; D3D10: `d3d10core.dll` + `d3d11.dll` + `dxgi.dll` | **The only free D3D10 source we found.** Small API tests of the D3D10-to-D3D11 path. | Not built. A build with llvm-mingw is [unverified]: the samples use the old D3DX and DXUT. |
| Our `tools/d3d11smoke/d3d10smoke.cpp` (the D3D10 variant of d3d11smoke) | D3D10 | Ours, MIT | Both (`bin/d3d10smoke.exe`, `bin/d3d10smoke32.exe`) | As above; `run-wine.sh` with `SMOKE_API=d3d10` copies and overrides all three | The same frame-locked scene and exact hash check through `D3D10CreateDevice` (Wine's `d3d10.dll` calls `d3d10core`), shaders as `vs_4_0`/`ps_4_0`, offscreen or `--swapchain`: the cheapest proof of the D3D10 path, first on one GPU without `O2G_AFR` | Cross-built (llvm-mingw), never run. `RUN_DRY=1 SMOKE_API=d3d10 run-wine.sh` prints the plan; `test_d3d10smoke.py` checks the source and the exes' imports |
| Resident Evil 6 Benchmark Tool (Steam 229950) | D3D9 | Free on Steam; adding it is an account action | [unverified] | — | A real D3D9 engine | Needs the maintainer's OK; not P2 |

Not used: any online or anti-cheat title, for example League of Legends (D3D9/D3D11, Vanguard) and Grand Theft Auto V (D3D10/11, BattlEye). Paid titles are not used either.

## Windows runner (dry run only)

`tools/dxvk-titles/win_run.py` is the runner for one D3D9, D3D10 or D3D11 title on Windows. It needs only Python's standard library. **It has only a dry run.** It prints what a Windows run would do and starts nothing. It touches no GPU, and creates, copies and changes no file. Real Windows runs wait for a Windows test PC and the maintainer's go: without `--dry-run` it exits with code 2.

```
python tools/dxvk-titles/win_run.py --dry-run --exe <game.exe> --api d3d9|d3d10|d3d11 \
    [--mode fork1|native] --dlls <fork output: win64/bin, win32/bin, SHA256SUMS> [-- game args]
```

- `fork1` (the default): our DLLs for the API go next to the exe. The exe's PE header picks win32 or win64. The game's own DLLs of those names are moved to `o2g-backup/` first. The runner sets `DXVK_LOG_LEVEL=info`, `DXVK_LOG_PATH`, `DXVK_CONFIG` (heaps off unless `--dxvk-config` is given) and `O2G_SINGLE_GPU=1`; `O2G_AFR` is never set. After the exit, the plan deletes the copies, moves the backup back and writes `dxvk-info.txt`.
- `native`: the control. No DLL is copied and no DXVK variable is set: Windows' own Direct3D.
- **Refused for good (exit 3):** an anti-cheat marker in the exe's folder or up to two folders above it (the app's list in `tools/app/o2gapp/safety.py`), or an exe inside a Steam library. Nothing tries to get around anti-cheat.
- **Refused as asked (exit 2):**
  - a file that is not a Windows program, or a CPU other than x86/x64;
  - a DLL missing from the set, missing from `SHA256SUMS`, or with a different sha256;
  - no `SHA256SUMS` at all;
  - an `o2g-backup/` folder left by an earlier run.
- An existing `dxvk.conf` in the game folder is reported: DXVK reads it from the working folder in addition to `DXVK_CONFIG`.
- Tests: `tools/dxvk-titles/test_win_run.py`, with fake exes (PE32, PE32+, ARM64, no MZ, no PE) and a fake DLL set. 37 checks, 0 failed; with `WIN_RUN_REAL_DLLS=<fork output>`, 39 checks against a real DLL set. `--mutate`: 18 broken copies of the runner, all 18 caught.
- Dry runs on the installed Windows builds, using the fork's output for the logical-owner commit (`SHA256SUMS` matched):
  - Heaven D3D9: exit 0, win32 `d3d9.dll` only, plus the D3D9 note.
  - Valley D3D11: exit 0, win32 `d3d11.dll` + `dxgi.dll`.
  - Valley without `--dry-run`: exit 2.
  - Nothing in the game folders changed.
- Not checked: the runner in Windows Python on Windows (it was run in Linux CPython only), whether DXVK on Windows picks GPU0 when two identical cards are present (the runner sets no GPU choice), and any real Windows run.

## Needs the maintainer's OK
- Download the **Windows** builds of Heaven (260 MB) and Valley (359 MB) into the bench folder (same vendor, same EULA as the Linux builds already downloaded).
- Later: Superposition (1.34 GB), the SotTR demo (Steam library change), GravityMark EULA acceptance.

## Not checked
Any title other than d3d11smoke; installer switches; Heaven/Valley command-line flags and whether they reach a benchmark run without the launcher; Diligent/DirectX-SDK builds with llvm-mingw; any run of the DX9/DX10 paths of our build; any real run on Windows (only the dry run above exists).

## GravityMark rule

GravityMark: no numbers, screenshots or result files are published or committed (project rule; the licence terms are unsettled). Local reference runs only.
