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
| — | DX9 / DX10 | DXVK covers both (`d3d9.dll`, `d3d10core.dll` are in our build) | Heaven/Valley also have a D3D9 mode; Resident Evil 6 benchmark (D3D9) is CPU-bound [unverified] | | | | Later; P2 is D3D11 only |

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

## Needs the maintainer's OK
- Download the **Windows** builds of Heaven (260 MB) and Valley (359 MB) into the bench folder (same vendor, same EULA as the Linux builds already downloaded).
- Later: Superposition (1.34 GB), the SotTR demo (Steam library change), GravityMark EULA acceptance.

## Not checked
Any title other than d3d11smoke; installer switches; Heaven/Valley command-line flags and whether they reach a benchmark run without the launcher; Diligent/DirectX-SDK builds with llvm-mingw; DX9/DX10 paths of our build; Windows.

## GravityMark rule

GravityMark: no numbers, screenshots or result files are published or committed (project rule; the licence terms are unsettled). Local reference runs only.
