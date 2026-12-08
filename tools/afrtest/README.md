# afrtest (P1 synthetic AFR test)

Headless Vulkan program: renders a procedural raymarched scene offscreen (no
window, no swapchain) with a cost knob, and writes frame times in the shared
format ([docs/metrics.md](../../docs/metrics.md)). One GPU, or two-GPU AFR (frames alternate
between the GPUs; the second GPU's frames are copied to the first).

## Build (from the repo root)

```sh
cmake -S tools/afrtest -B build/afrtest -G Ninja
cmake --build build/afrtest
ctest --test-dir build/afrtest/core      # GPU-free core unit tests
```

Needs: CMake >= 3.20, a C++17 compiler, Vulkan 1.3 headers/loader, `glslc`.

## Run

```sh
build/afrtest/afrtest --list                              # GPUs, sorted by PCI address
build/afrtest/afrtest --gpu gpu1 --target-ms 12 --out build/runs/x   # calibrate, then measure
build/afrtest/afrtest --gpu 07:00.0 --steps 600 --frames 600 --out build/runs/y
build/afrtest/afrtest --gpus gpu0,gpu1 --split 2:3 --steps 584 --out build/runs/afr  # two-GPU AFR
tools/afrtest/run_f5.sh build/f5      # 1 GPU vs AFR at 6/12/24 ms through tools/bench
```

AFR options:
- `--gpus A,B`: A is the display GPU (shows every frame), B's frames are copied to A.
- `--split a:b`: frames per GPU in each round (default 1:1). On a PC where A
  also draws the desktop, give it fewer frames (2:3 was best on the test PC).
- `--transport link|cpu`: core/link FrameLink (pinned host ring, copy
  engines, sync_fd; `--link-sync cpu` = CPU-wait fallback) or the CPU memcpy stand-in.
- `--pacer tick|ema|off`: frame pacing (default: `$O2G_PACER`, else `tick` for AFR,
  `off` for one GPU). `tick` shows frames on the display refresh grid (`--tick-hz`,
  default `$O2G_PACER_HZ`, else 165; headless the grid is a virtual display clock on
  `CLOCK_MONOTONIC`, `--tick-phase first` starts it at the first frame); `ema` is `FramePacer` (opt-in);
  `off` shows each frame when ready. Invalid values exit 2. See docs/afr-design.md section 5.
- `--print-config`: print the resolved pacer and exit without touching a GPU
  (`tools/afrtest/test_pacer_cli.sh` tests the setting this way).
- `--inflight N`: frames queued per GPU (default 3).
- Present (headless): frames are shown in order. A frame counts as shown at the
  paced time after it is complete on the display GPU. One GPU uses the same
  loop with the pacer off.
- Correctness: `--hash-every 1` hashes every shown frame on the display GPU.
  The same frame numbers must hash the same as a single-GPU run.

- `--gpu` takes `gpu0`/`gpu1` (n-th GPU by PCI address) or a PCI address.
- `--steps N` is the cost knob: raymarch steps per pixel. Cost is linear in N
  (fixed loop, no early exit). `--target-ms X` finds N for X ms/frame first.
- The image depends only on the frame number, so frame N must hash the same
  on any GPU: `--hash-every K` reads back and hashes every Kth frame (adds a
  copy, do not use it for timing runs). `--dump-frame N` writes a PPM.
- VRAM: about 45 MiB per GPU at 2560x1440 with 3 frames in flight, plus
  45 MiB on the display GPU in AFR. `--vram-cap-mib`
  (default 1024) stops the run with a message instead of over-allocating.

Outputs in `--out`:

| File | Content |
|---|---|
| `frames.csv` | `frame,present_ns,gpu` (METRICS.md), measured frames only |
| `frames-detail.csv` | adds GPU begin/end (rendering GPU), GPU ms, submit time, `done_ns` (complete on the display GPU), hash |
| `summary.json` | avg_fps, p50/p95/p99, 1%/0.1% lows, stutter_ratio, interval_cv, runts, frames, render ms and PCI address per GPU (`gpus[].pci`, e.g. `0000:01:00.0`: two cards of one model have the same name; `simulated` in o2g_simrun), copy and pacer-hold times, config, driver |

Per-GPU load and PCIe columns are left `null`; run under the bench runner
(`tools/bench`) or the baseline harness to sample them.
