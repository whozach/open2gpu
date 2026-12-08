# linktest: P0 two-GPU link test

Headless Vulkan program (no window, no swapchain) that moves frames from GPU1
to GPU0 through shared pinned host memory and measures it. Results:
[docs/P0-RESULTS.md](../../docs/P0-RESULTS.md).

## Build (from a clean checkout, repo root)

Needs: C++17 compiler, CMake ≥ 3.20, Ninja, Vulkan headers + loader, `glslc`.

```sh
cmake -S tools/linktest -B build/linktest -G Ninja
ninja -C build/linktest
```

## Run everything (what produced docs/p0-results.json)

```sh
tools/linktest/run_p0.sh build/linktest build/p0-run   # ~4-5 min, many short runs
```

Each case runs in a fresh process. Output: one JSON per case,
`*.csv` GPU samples, and `*.frames.csv` per-frame copy logs in
`build/p0-run/`, merged into `build/p0-run/p0-results.json`.

## Single commands

```sh
B=build/linktest/linktest
$B info                                   # M1: GPUs, driver, PCIe link, free VRAM
$B import --case=host                     # M2: one host allocation imported into both GPUs
$B import --case=host-refused --refuse-on=1   # refused import, then do later allocations still work?
$B import --case=dmabuf-sysmem --dir=10   # export on GPU1, import on GPU0 (cases: opaque-vram,
                                          #   opaque-sysmem, dmabuf-vram, dmabuf-sysmem; --same = control)
$B bw --fmt=rgba8 --mode=pipelined --seconds=4             # M3: max rate
$B bw --fmt=rgba16f --rate=82.5 --copy-csv=frames.csv      # M3: paced, per-frame log
$B bw --fmt=rgba8 --load=gpu1 --csv=samples.csv            # M4: with a burn load on GPU1
$B sync --method=syncfd                   # M5: cpu-fence | cpu-timeline | cpu-spin | syncfd | opaque-timeline | none
$B sync --method=syncfd --work=40         #     GPU1 work ~10 ms: proves GPU0 really waits
$B bda [--prealloc=16]                    # M5: same buffer device address on both GPUs
$B coherency                              # M5: shared host memory without flush/invalidate
$B copyin --sizes=65536,1048576,14745600 --per-copy-link --stop-file=<testing>/GPU_STOP \
          --out=run/copyin.json             # P0 gap: host memory -> GPU1's own memory
```

`copyin` (`src/copyin.h`, `src/copyin.cpp`; the direction the P0 matrix did
not measure): one host region imported into GPU1, copies with
`vkCmdCopyBuffer` into device-local buffers the host cannot map, on GPU1's
copy-engine queue (`--queue=gfx`: its graphics queue). Options: `--sizes`
(1 to 8 sizes, 4096 B to 64 MiB each; or `--bytes`), `--seconds` per size
(the whole run 20 s at most), `--slots=2` (1 to 3 copies in flight),
`--rate=0` (max) or copies/s, `--verify-every=32` (a pattern copied in and
back and checked), `--per-copy-link` (GPU1's link generation from the port
above it at each submit and when the copy is seen done), `--stop-file`
(one file or a comma list; refused before opening Vulkan while one exists;
the copies end if one appears), `--csv` (default `copyin.csv` next to `--out`). Writes
`copyin.json` (format `o2g-copyin` version 1, direction `host_to_gpu1`) and
`copyin.csv` (`rep,size_bytes,copy_ms,cpu_ms,gen_at_submit,gen_after_copy,checked,bad_bytes`;
`copy_ms` from GPU timestamps, the copy alone). No NVML call. Run it on the
real GPU only through `run-copyin.sh` (guard before and after, refuses
while `GPU_STOP` exists or without a two-GPU idle flag `IDLE_PAIR_READY` of
this boot (not the single-GPU flag's copy, at most `max_age_s` old;
`docs/gpu1-unlock-impact.md`) or when `<testing dir>/tools/pair-refuse.sh`, if
it is there, says no (`PAIR_STAGE=full`); `--dry-run` prints
what it would do). Fewer than two GPUs visible is a refusal (exit 2).
`run-copyin.sh` also refuses (exit 2, nothing started, no run folder) while
`GPU1_IN_VM` or `GPU1_VM_ONLY` exists in the testing folder or fewer than
two GPUs are bound to the nvidia driver (the names in `$DRVDIR`, default
`/sys/bus/pci/drivers/nvidia`), and gives linktest both `GPU_STOP` and
`GPU1_IN_VM` as stop files. The guard's game watch runs beside the run (a
game that starts: `guard.invalid`, one TERM to the run, `guard_watch=3`,
exit 1). Tests without a GPU, built with the layer
(`layer/CMakeLists.txt`): `copyin_test.cpp` on the layer's test driver,
`run_copyin_test.sh` with stand-ins, and `copyin_analysis_check.sh` when
CMake gets `-DO2G_COPYIN_ANALYZER=<analysis tool>`.

Common options: `--out=file.json`, `--gpu0=BB:DD.F --gpu1=BB:DD.F` (or env
`O2G_GPU0` / `O2G_GPU1`). By default the GPUs are sorted by PCI address
(first = GPU0, the display card), never by Vulkan enumeration order.

`bw` options: `--fmt=rgba8|rgba16f`, `--mode=pipelined|serial`,
`--path=hostptr|memcpy`, `--rate=0` (max) or copies/s, `--seconds`
(≤ 20), `--slots=3`, `--load=none|gpu0|gpu1`, `--verify-every=32`,
`--w=2560 --h=1440`, `--csv` (GPU samples, [docs/metrics.md](../../docs/metrics.md) format),
`--frames-csv` (METRICS frame format), `--copy-csv` (per-frame copy times;
the link generation columns only with `--per-frame-link`, which reads the
link state of the port above GPU1 twice per frame).

GPU sampler and NVML (`bw`; docs/link-aer-risks.md items 1 to 3): by
default no NVML call reaches either GPU. The sampler writes one row per GPU
every `--monitor-ms=1000` with the link state read from the PCIe port above
the GPU (at most once a second; never the GPU's own link registers).
`--nvml-gpu0-ms` / `--nvml-gpu1-ms` (default 0 = none) give a GPU NVML
samples (memory, utilisation, power; `--pcie-counters` adds the PCIe
throughput counters); intervals below `--nvml-min-ms=5000` are refused.
`info`, `import` and `bw` take free VRAM from `VK_EXT_memory_budget`;
`--nvml-at-start` asks NVML instead. `bw` results record the sampler's
settings and `nvml_calls`, `info` results `nvml_calls`.

## Safety

- Headless only; nothing is drawn on screen.
- Checks free VRAM first and exits with a message (exit code 3) if a GPU has
  less than the need + 256 MiB. A bandwidth run uses < 200 MB per GPU.
- Runs are short (default 4 s, max 20 s). `--load` runs a compute burn on
  one GPU for the run + 1.5 s.
- `import --case=opaque-vram` across GPUs maps memory the driver gets wrong;
  the test only reads it.

## Files

- `src/main.cpp` CLI, JSON, stats, `info`
- `src/import.cpp` M2 import matrix
- `src/bw.cpp` M3/M4 bandwidth + load generator
- `src/sync.cpp` M5 sync, device address, coherency
- `src/copyin.h`, `src/copyin.cpp` host -> GPU1 copy-in; `run-copyin.sh` its guarded run;
  `copyin.cmake`, `copyin_test.cpp`, `run_copyin_test.sh`, `copyin_analysis_check.sh` its tests
- `shaders/` pattern ("render" stand-in), burn load, device-address read
- `../../core/link/` reusable pieces: GPU pick by PCI + device setup
  (`link_vk`), host-pointer import (`host_shared`), NVML/sysfs sampler (`gpu_monitor`)
