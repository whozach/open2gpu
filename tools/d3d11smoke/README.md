# d3d11smoke

Tiny headless Direct3D 11 test used to prove a DXVK build works (Open2GPU W2) and, later, to
check AFR output frame by frame.

What it does: creates a D3D11 device on a chosen DXGI adapter, renders N frames of a
fullscreen pixel shader into an offscreen RGBA8 texture (default) or a DXGI swap chain
(`--swapchain`), updates a constant buffer every frame with `Map(WRITE_DISCARD)`, measures GPU
time per frame with timestamp queries, reads the last frame back and checks every pixel. Each
pixel is RGBA = (x & 255, y & 255, frame & 255, 255), so the hashes are the same on every GPU and
every correct build, and the CPU can compute the expected hash of every frame (`--hash-csv`).

## Build

```sh
# Windows exe (needs a mingw-w64 C++ compiler on PATH, e.g. llvm-mingw in a user folder)
./build.sh win64
# Linux, against DXVK-native (the folder with include/dxvk and lib/)
DXVK_NATIVE_PREFIX=<dxvk-native install> ./build.sh native
```

## D3D10 variant (d3d10smoke)

`d3d10smoke.cpp` is the same test through the Direct3D 10 API: `D3D10CreateDevice` on the chosen DXGI
adapter, shaders compiled as `vs_4_0` / `ps_4_0`, `ID3D10Buffer::Map(WRITE_DISCARD)` every frame, D3D10
timestamp queries, offscreen or `--swapchain`, `--history`, `--ramp`, `--hash-csv`. The shader, the image and
every hash are the same as d3d11smoke's, so results compare 1:1. It is a Windows exe only (`build.sh win64`
and `win32` build `bin/d3d10smoke.exe` and `bin/d3d10smoke32.exe` next to the D3D11 ones).
DXVK has no separate D3D10 device: `d3d10core.dll` creates it through `d3d11.dll` (with the fork, through
the Open2GPU code), and Wine's own `d3d10.dll` calls `d3d10core`. The run therefore needs
`d3d10core.dll`, `d3d11.dll` and `dxgi.dll` and logs to `d3d10smoke_d3d11.log`. With the runner:
```sh
SMOKE_API=d3d10 WINE=... WINEPREFIX=... DXVK_DLLS=<dxvk>/out/win64/bin ./run-wine.sh --frames 300
```
It has never run yet. Until a D3D10 run has passed the hash check on one GPU, D3D10 runs leave `O2G_AFR`
unset. `test_d3d10smoke.py` checks the source against d3d11smoke and the built exes' imports (CPU only).

## D3D12 variant (d3d12smoke)

`d3d12smoke.cpp` is the same test through Direct3D 12, for the VKD3D-Proton fork (P4): `D3D12CreateDevice`
on the chosen DXGI adapter, one direct queue, two frame slots (each with its own command allocator and
list; a slot's fence is waited for before it is reused) and one command list per frame, a root signature
with a root constant buffer view, an upload buffer that stays mapped (each frame writes its own 256-byte
slice), a fence signal after every frame, timestamp queries, a readback of the last frame. Shaders are
compiled as `vs_5_0` / `ps_5_0`; the image and every hash are the same as d3d11smoke's. Options as above
(`--swapchain`, `--history`, `--ramp`, `--hash-csv`). With `--swapchain` every frame is presented: the
fork counts frames and chooses owners at `Present`, so only that mode exercises its routing (offscreen
frames are never presented). Windows exe only (`bin/d3d12smoke.exe`, `bin/d3d12smoke32.exe`). D3D12
games present through DXVK's DXGI under Proton, so the run needs DXVK's `dxgi.dll` plus VKD3D-Proton's
`d3d12.dll` and `d3d12core.dll`:
```sh
SMOKE_API=d3d12 WINE=... WINEPREFIX=... DXVK_DLLS=<dxvk>/out/win64/bin \
  VKD3D_DLLS=<vkd3d-o2g>/build.win64/libs ./run-wine.sh --swapchain --frames 300
```
`VKD3D_DLLS` is a folder with both DLLs, or the fork's `build.win64/libs` (with `d3d12/` and
`d3d12core/`). The runner sets `VKD3D_CONFIG` with `no_descriptor_heap` (as `../d3d12run/vkd3d-env.sh`
does for real games), `VKD3D_DEBUG=info` and the log `$RUN_DIR/vkd3d.log`, and writes
`$RUN_DIR/vkd3d-info.txt` after the run. It has never run yet; until a D3D12 run has passed the hash
check on one GPU, D3D12 runs leave `O2G_AFR` unset. `test_d3d12smoke.py` checks the source and the built
exes' imports (CPU only). There is no 32-bit build of the fork yet, so the win32 exe has no fork DLLs to run with.

**Dry run** (`RUN_DRY=1`, any API): `run-wine.sh` applies the same refusals as a real run, with the same
exit codes (`GPU_STOP` / `GPU1_IN_VM`: 6; `GPU1_VM_ONLY` with `O2G_AFR`: 2), then prints the exe and DLLs
it would copy (with sha256), `WINEDLLOVERRIDES`, `DXVK_CONFIG` (with `SMOKE_API=d3d12` also `VKD3D_CONFIG`,
`VKD3D_DEBUG` and the vkd3d log), the `O2G_*` variables and the command.
It creates, copies and starts nothing; exit 1 when the exe or a DLL is missing.

## Run

Wine/Proton (hidden inside headless gamescope; see `run-wine.sh` for the variables):
```sh
WINE=<proton>/files/bin/wine WINEPREFIX=<private prefix> DXVK_DLLS=<dxvk>/out/win64/bin \
GPU_PCI=pci-<id of the GPU> ./run-wine.sh --frames 300 --loops 2048 --size 2560x1440
# first run: add --dump-dxbc 'Z:<dir>' to save the compiled shaders for the native build
```

Native Linux:
```sh
DXVK_WSI_DRIVER=SDL3 SDL_VIDEO_DRIVER=offscreen ./bin/d3d11smoke --dxbc <dir> \
  --frames 300 --loops 2048 --size 2560x1440
```

Options: `--list` (adapters only), `--adapter N`, `--size WxH`, `--frames N`, `--loops N`
(shader cost), `--swapchain` (window + FLIP_DISCARD swap chain, 2 buffers, `Present(0,0)` every frame; Windows build:
run it inside headless gamescope so nothing shows; native build with SDL3 (`build.sh native` adds it when
`pkg-config sdl3` finds it): an SDL3 window, `DXVK_WSI_DRIVER=SDL3`, and with `SDL_VIDEO_DRIVER=offscreen` no
window is shown, which needs a Vulkan driver with `VK_EXT_headless_surface`, e.g. lavapipe), `--hash-csv FILE`
(expected FNV-1a over RGBA for every frame, `frame,expected_hash`), `--dump-dxbc DIR` (Windows
only), `--dxbc DIR` (load shaders), `--ramp N` (the shader cost rises from 1/16 to full over
the first N frames and falls back over the last N, so a GPU sees no sharp load edge at the start
or end of a run. The image and hashes are unchanged. An extra `result: ramp=... steady_fps=...`
line covers the full-cost frames only).

Output: `rgb_fnv1a` (RGB bytes of the last frame, comparable with older runs), `rgba_fnv1a`
(all four bytes) and `expected` (CPU-computed `rgba_fnv1a`).

With the Open2GPU DXVK fork, `run-wine.sh` passes `O2G_*` variables through and sets
`O2G_CLOCK_OFFSET_NS` when `O2G_FRAMES_CSV` is set (Wine's QPC is CLOCK_MONOTONIC_RAW; the
METRICS frame CSV wants CLOCK_MONOTONIC). `GS_SIZE=WxH` sets gamescope's invisible output size.
Example, broadcast check on both GPUs (no `GPU_PCI`, both must be visible):
```sh
O2G_AFR=broadcast O2G_VERIFY_CSV=/tmp/verify.csv O2G_FRAMES_CSV=/tmp/frames.csv GS_SIZE=1280x720 \
WINE=... WINEPREFIX=... DXVK_DLLS=<fork>/out/win64/bin \
./run-wine.sh --swapchain --size 1280x720 --frames 300 --hash-csv Z:/tmp/expected.csv
```
Exit code 0 = PASS, 3 = wrong pixels, 1 = setup error.

**Stop file and GPU1 in a VM** (`gpu1-vm.sh`, used by all three runners): while `GPU_STOP` or
`GPU1_IN_VM` exists, nothing starts (exit 6: no Wine, no nvidia-smi, no bench call, the output folder
untouched). `GPU1_IN_VM` means GPU1 belongs to a virtual machine; if it appears during a run,
`run-wine.sh` stops the run within about a second (TERM, then KILL, then `wineserver -k` for the
prefix) and writes `GPU1_IN_VM.stopped` into its run folder; `afr-check.sh` and `bench-afr.sh` mark
the run INVALID and end with exit 6 (`bench-afr.sh` also ends the series when the bench says STOP).
Places: `$O2G_GPU_STOP_FILE`, else `GPU_STOP` above the guard's folder (`$O2G_GPU_GUARD`);
`$O2G_GPU1_IN_VM_FILE`, else `GPU1_IN_VM` next to the stop file. With no place known nothing is
checked and a note says so. The `GPU1_IN_VM` place is passed to the fork as `O2G_GPU1_IN_VM_FILE`, so
the fork also creates no second device while it exists. Test: `test_gpu1_vm.py` (fake wine,
gamescope, nvidia-smi and bench; `--mutate` checks that every mutant of the runners fails it).

**One GPU only** (`GPU1_VM_ONLY`: GPU1 is kept for a virtual machine for good): the place is
`$O2G_GPU1_VM_ONLY_FILE`, else `GPU1_VM_ONLY` next to the stop file, and it is passed to the fork,
which then runs in plain one-GPU mode (`O2G_AFR` ignored, GPU1 never enumerated or opened). While it
exists the runners refuse everything that needs GPU1 with exit 2 before anything starts or any folder
is made: `run-wine.sh` with `O2G_AFR` set (other than `0` or exactly `logical`), `afr-check.sh` in any
mode but `off` and `logical`,
`bench-afr.sh` with any run but `gpu0` and `cpu-off`, or with `GPU_SAMPLING` other than `none`.

**GPU samples** (`bench-afr.sh`, [nvml-policy.md](../../docs/nvml-policy.md)): `GPU_SAMPLING=none` (the
default) gives the bench `--no-nvml` (link and AER from sysfs only); `gpu0` lets the bench ask NVML about
GPU0 only; `5|2|1` asks GPU1 every N s, 2 and 1 only when `GPU_SAMPLING_CLEARED` next to the stop file
says that rate is cleared (`tools/afrtest/sampling_gate.sh`, exit 2 otherwise). `nvidia-smi` is never
called (it asks every GPU); `pre.csv` says "not measured".

**Descriptor heaps off**: `run-wine.sh` sets `DXVK_CONFIG="dxvk.enableDescriptorHeap = False"` unless
the caller sets `DXVK_CONFIG` (also to an empty value).

**Which DXVK ran** (`dxvk-info.sh`): after every `run-wine.sh` run, `dxvk-info.txt` in the run folder
holds `dll_version` and `dll_kind` (read from the DLL: `open2gpu-fork` when its version resource says
so), `log_version` (the `DXVK: v...` log line), `descriptor_heap` and `descriptor_buffer` (the first
device's `descriptorHeap` / `descriptorBuffer` feature lines in the d3d11 log; `unknown` when missing),
`binding_model` (the log's `Binding model:` line: what the device really uses) and `dxvk_config` (the
run's `DXVK_CONFIG`, `<unset>` when not set). Stock DXVK turns descriptor heaps off on some GPUs, so a
stock run and a fork run are compared only when these lines match; real-game runs set
`DXVK_CONFIG="dxvk.enableDescriptorHeap = False"` in both.

One command per check (runs the above and compares every frame's hash with `check-hashes.py`):
```sh
WINE=... WINEPREFIX=... DXVK_DLLS=<fork>/out/win64/bin OUT_DIR=/tmp/o2g-check \
./afr-check.sh afr 300 64 1280x720 [-- O2G_SPLIT=2:3]     # or: broadcast | logical | off
```
`logical` sets `O2G_AFR=logical`, the fork's logical owner mode: frame owners as in AFR, every frame
rendered and presented by GPU0, no second device; with `O2G_DETECT=1` it logs the reads AFR would make
of data only the other GPU has. It runs on one GPU, so it is allowed while `GPU1_VM_ONLY` exists.
`stepf-compare.py AFR_RUN LOGICAL_RUN` checks a logical run against a real AFR run of the same scene and
split: per-frame owner, cross count and bytes, work counters and first cross position, the crossing
resources, the summary, the work and first-cross-position lines; PASS, FAIL (what differs, first frames)
or NO DATA (exit 0/1/2). No GPU needed. Tests: `python3 -I tools/d3d11smoke/test_stepf_compare.py`
(`--mutate` for the mutants).

## Results on the project's test PC (2026-12-05, DXVK v3.2 built from source)

| Path | GPU | Size, loops | GPU ms/frame (avg / max) | Wall fps | Pixels | Hash |
|---|---|---|---|---|---|---|
| Wine (Proton 11) + our DLLs | GPU1 | 1280x720, 64 | 0.025 / 0.029 | 11195 | PASS | `6a9b123638951183` |
| Wine (Proton 11) + our DLLs | GPU1 | 2560x1440, 2048 | 2.632 / 2.640 | 378 | PASS | `1542b8199cf29783` |
| Native + our `.so` | GPU1 | 2560x1440, 2048 | 2.632 / 2.641 | 378 | PASS (10 of 10 repeats) | `1542b8199cf29783` |
| Native + our `.so` | GPU0 | 2560x1440, 2048 | 2.643 / 2.652 | 167 | PASS | `1542b8199cf29783` |

- GPU time per frame is the same on both cards; GPU0's wall rate is lower because GPU0 also runs
  the desktop (it was ~99 % busy), so our frames wait for GPU time.
- VRAM used: about 30 MB.
- One native run (of 13) crashed inside DXVK's texture init (`D3D11Initializer::InitDeviceLocalTexture`)
  right after a Wine/gamescope run ended; it did not repeat in 10 runs. Not explained.
- gamescope 3.17 sometimes segfaults while shutting down its headless session after the test
  has exited; `run-wine.sh` prints `d3d11smoke exit=N`, which is the real result.

### Open2GPU fork, P2 round 1 (2026-12-05, both GPUs visible, Wine unless noted, 1280x720)

The shader's alpha is now a constant 1.0 (was a tiny value from the loop result), so RGBA is exact;
`rgb_fnv1a` is unchanged from the table above.

| Run | Frames, loops | Result | Hashes |
|---|---|---|---|
| Offscreen, `O2G_AFR` unset / `=1` (Wine and native) | 300, 64 | PASS, identical | `rgb 6a9b123638951183`, `rgba 77ec386f8a620b83` |
| Swap chain, fork without O2G, frame CSV | 300, 64 | PASS; 300 CSV rows, frames 0..299 | same |
| Swap chain, `O2G_AFR=broadcast`, verify CSV | 300, 64 | PASS; 300/300 frames GPU0 = GPU1 = expected | same |
| Swap chain, broadcast, verify CSV | 120, 2048 (0.66 ms GPU) | PASS; 120/120 frames equal | `rgba 32fd77f14819fb83` |
| Swap chain, 2000 frames, no verify | 2000, 64 | off 2304 fps, second device idle 2350 fps, broadcast 2167 fps (avg of 2 runs each; the gaps are about the size of the run-to-run noise) | `rgba 39ee146974850d83` |

No frame pacer in these runs: they predate the fork's `O2G_PACER`, and headless presents are immediate.

GPU1 VRAM: up to +51 MiB with the idle second device, about +70 MiB in broadcast mode.
With `--hash-csv`, frame f's expected hash equals the fork's `hash_gpu0`/`hash_gpu1` for frame f.

Not covered yet: MSAA, deferred contexts, UAVs, compute, BC/3D textures, `ResizeBuffers`, vsync.

## Step F report from stored runs

`stepf-report.py RUN...` reads what a run with `O2G_DETECT=1` left in its folder: the `O2G: step F` lines and the summary line in `*_d3d11.log`, plus the `cross_count`/`cross_bytes` columns of `verify.csv` when they are there. It prints one Markdown section per run: summary, one table row per resource that crossed between GPUs (kind, size, format, bind flags, how it was read, frame read vs frame written), and a short reading. Use `--json` for scripts. Exit 1 if a run has no step F output. No GPU needed. Tests: `python3 -I tools/d3d11smoke/test_stepf_report.py`.
