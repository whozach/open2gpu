# afrtest (P1 synthetic AFR test)

Headless Vulkan program: renders a procedural raymarched scene offscreen (no
window, no swapchain) with a cost knob, and writes frame times in the shared
format (`specs/METRICS.md`). F2 = one GPU. Two-GPU AFR (F4) comes next.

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
```

- `--gpu` takes `gpu0`/`gpu1` (n-th GPU by PCI address) or a PCI address.
- `--steps N` is the cost knob: raymarch steps per pixel. Cost is linear in N
  (fixed loop, no early exit). `--target-ms X` finds N for X ms/frame first.
- The image depends only on the frame number, so frame N must hash the same
  on any GPU: `--hash-every K` reads back and hashes every Kth frame (adds a
  copy, do not use it for timing runs). `--dump-frame N` writes a PPM.
- VRAM: about 30 MiB at 2560x1440 with 2 frames in flight. `--vram-cap-mib`
  (default 1024) stops the run with a message instead of over-allocating.

Outputs in `--out`:

| File | Content |
|---|---|
| `frames.csv` | `frame,present_ns,gpu` (METRICS.md), measured frames only |
| `frames-detail.csv` | adds GPU begin/end, GPU ms, submit/done CPU times, hash |
| `summary.json` | avg_fps, p50/p95/p99, 1%/0.1% lows, stutter_ratio, interval_cv, runts, config, driver |

`present_ns` (headless) = the GPU end-of-frame timestamp mapped to
`CLOCK_MONOTONIC` through `VK_KHR_calibrated_timestamps`; without that
extension it falls back to the CPU time the completion was seen.
Per-GPU load and PCIe columns are left `null`; run under the bench runner
(`tools/bench`) or the baseline harness to sample them.
