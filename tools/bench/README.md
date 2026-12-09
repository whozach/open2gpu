# o2g-bench: benchmark runner

Runs a command (test program or game), samples **both GPUs at 10 Hz** through NVML, reads the frame times,
and writes a summary in the shared format ([docs/metrics.md](../../docs/metrics.md)). `compare` turns two summaries
(for example 1 GPU vs AFR) into a speedup with a noise check. Every "faster than one GPU" claim should come
with two `summary.json` files and the `compare` output.

**Language: Python 3.11 or newer, standard library only.** NVML is called through `ctypes`, so there is nothing to install
(no venv, no pip, no network), and the runner is not in the frame path, so C++ would buy nothing. The same
approach is used by the 1-GPU baseline harness, and both use the same statistics definitions.

Requirements: Linux, NVIDIA driver (`libnvidia-ml.so.1`), `python3` >= 3.8. Optional: `nvidia-smi` (lists
which processes hold VRAM), `mangohud` (game frame times), `gamescope` (headless games), Mesa's
`VK_LAYER_MESA_device_select` (GPU pinning).

## Commands (run from `tools/bench`)

```bash
./o2g-bench gpus                                   # index, PCI address, free VRAM, current/max PCIe link
./o2g-bench selftest                               # unit tests + 2 synthetic end-to-end runs (no GPU work)
./o2g-bench selftest --afrtest ../../build/afrtest/afrtest --gpu 1   # plus one short real headless GPU run on the GPU named
python3 -m unittest discover -s tests -t .         # unit tests only (pytest -q tests works too)

# our own test program writes METRICS frames to {FRAMES} (or to $O2G_FRAMES_CSV)
./o2g-bench run --label afr-1gpu --gpu 1 --scene afrtest --resolution 2560x1440 -- \
    ../../build/afrtest/afrtest --gpu gpu1 --frames 600 --out {APPDIR}
./o2g-bench run --label afr-2gpu --mode afr --scene afrtest --resolution 2560x1440 -- <AFR command>
./o2g-bench compare bench-runs/*-afr-1gpu bench-runs/*-afr-2gpu

# a game: MangoHud log, headless gamescope (nothing on screen), skip 20 s of loading, stop after 60 s
./o2g-bench run --label game-gpu1 --gpu 1 --frames mangohud --skip-seconds 20 --duration 80 -- \
    gamescope --backend headless -W 1920 -H 1080 -w 1920 -h 1080 -- <game command>
```

Each run writes `bench-runs/<time>-<label>/` (or `--out DIR`):

| file | content |
|---|---|
| `summary.json` | METRICS.md summary (below) |
| `summary.txt` | the table printed at the end |
| `gpu.csv` | GPU samples, METRICS.md columns `t_ns,gpu,util_pct,mem_used_mib,pcie_tx_kbs,pcie_rx_kbs,pcie_gen,pcie_width,power_w` then `clk_gr_mhz,temp_c` |
| `frames.csv` | frame times normalised to METRICS.md `frame,present_ns,gpu` (whatever the source was) |
| `stdout.log` | the command's output (nothing goes to the terminal or the screen) |
| `run-meta.json` | timing and environment; `o2g-bench summarize RUNDIR --skip-seconds N` re-cuts a run without re-running it |
| `app/` | `{APPDIR}`: give this to the program as its output folder (afrtest writes its own `summary.json`, so it must not share the run folder) |

### Options of `run`
| option | meaning |
|---|---|
| `--gpu all\|0\|1\|<pci>` | `all` (default) changes nothing. An index or PCI address pins every Vulkan app, DXVK and gamescope to that GPU with `DRI_PRIME=pci-…` + `MESA_VK_DEVICE_SELECT_FORCE_DEFAULT_DEVICE=1` (Mesa device-select layer). Name filters cannot tell two identical cards apart; this can (verified by the baseline harness). |
| `--frames auto\|o2g\|gpuload\|mangohud\|plain\|none` | frame source; `auto` reads the header of `{FRAMES}` |
| `--frames-file PATH` | frame file if the program cannot write to `{FRAMES}` |
| `--skip-seconds N` | drop the first N s of frames and GPU samples (warm-up, loading) |
| `--duration N` / `--timeout N` | stop the command after N s (SIGINT, TERM, KILL to its process group) / kill a hung command (default 300 s) |
| `--hz N` | sample rate (default 10) |
| `--idle-seconds N` | sample N s before launch (default 1) to record background load as `idle_util_avg` |
| `--mode single\|afr`, `--scene`, `--resolution` | stored in `config`; mode defaults to `afr` when frames come from 2+ GPUs |
| `--gpu1-interval-ms N` | NVML sampling period of every GPU except GPU0. Default 0: **no NVML call to GPU1** (no handle, no query); its rows come from sysfs at `--hz` (PCIe link from the port above GPU1, read at most once a second; AER), and `summary.json` marks it `not_measured` (`run.gpu_nvml`). Below `--nvml-min-ms` (default 5000) refused before NVML loads. GPU0 keeps `--hz`. Rule: [docs/nvml-policy.md](../../docs/nvml-policy.md); `run.nvml_calls` counts NVML calls per GPU |
| `--nvml-min-ms N` | the shortest `--gpu1-interval-ms` allowed (default 5000; lower it only to a rate the after-reboot sequence cleared) |
| `--gpu1-pcie-counters` | with `--gpu1-interval-ms`: also NVML's PCIe traffic counters for GPU1 (off by default) |
| `--no-nvml` | NVML is never loaded: no `nvidia-smi`, no memory read at start, no process list. GPU data from sysfs only, every GPU at `--hz`: PCIe link gen/width (`pcie_gen`, `pcie_width`) and AER counters of the GPU and its root port (`aer_*` columns in `gpu.csv`; for GPU1 the port's only: its own `max_link_*` and `aer_dev_correctable` are read only with `O2G_GPU1_DEV_FILES=1`). `summary.json`: `run.gpu_data = "sysfs"`, `gpus.<i>.not_measured`, and the note "util/VRAM/power NOT MEASURED". Frame stats come from the program's own frame file; `--frames mangohud` is refused (MangoHud loads NVML itself). |
| `--guard PATH` / `--no-guard` | GPU guard around the run (see below); default `$O2G_GPU_GUARD`. Without a guard, `run` refuses unless `--no-guard` (or `O2G_GPU_GUARD=none`) is given on purpose |
| placeholders | `{RUNDIR}` `{APPDIR}` `{FRAMES}` `{GPUIDX}` `{PCI}` in the command are filled in; `O2G_FRAMES_CSV` and (when pinned) `O2G_GPU` are set in its environment |

### GPU guard
Every GPU run is wrapped by a guard script with the interface `GUARD pre DIR` / `GUARD post DIR`:
`pre` runs before NVML is opened and before the command starts; non-zero means the run is not started
(`run` exits non-zero, nothing touches a GPU). `post` runs after the command and the sampler have
stopped: 0 = fine, 2 = correctable PCIe errors only (logged, the series goes on), 3 or more = stop the
whole series and report (`run` exits 3; `run-afr-compare.sh` and `selftest` stop at once). A guard call
that takes longer than 120 s counts as rc 3. The guard writes its own files into the run folder;
`guard.pre.out` / `guard.post.out` keep its output and rc. `summary.json` has `run.guard`,
`run.guard_pre_rc`, `run.guard_post_rc`, and the notes say `guard rc=<n>`.

**Stop file:** while `GPU_STOP` exists, `run`, `selftest` and `run-afr-compare.sh` start no GPU run
(with or without a guard); a series checks it again before each run. Its place is
`$O2G_GPU_STOP_FILE` (or `$O2G_GPU_STOP`), else `GPU_STOP` in the folder above the guard's folder
(`<dir>/tools/guard.sh` -> `<dir>/GPU_STOP`). The runners never create or remove it.

**GPU1 in a virtual machine:** while `GPU1_IN_VM` exists (`$O2G_GPU1_IN_VM_FILE`, else next to
`GPU_STOP`) or `GPU1_VM_ONLY` next to it (GPU1 kept for a virtual machine for good), `run`, `selftest`
and `run-afr-compare.sh` start nothing, and `o2g-bench gpus` lists GPU0 alone: no NVML call names GPU1
(even with `--gpu1-nvml`) and no sysfs file of GPU1 is read. The tools never create or remove these files.

The busy check of `run-afr-compare.sh` reads process names from `/proc/<pid>/stat` only, not
`pgrep -f`/`ps`: reading another process's command line can block forever behind a process stuck
in the GPU driver.

## Frame-time sources, and which one for games
| source | from | GPU per frame | notes |
|---|---|---|---|
| `o2g` | our programs (afrtest, linktest, later the DXVK fork) write `frame,present_ns,gpu` (extra columns are ignored) | yes | CLOCK_MONOTONIC, same clock as the GPU samples, so the GPU window is cut to exactly the measured frames |
| `mangohud` | MangoHud 0.8.x log (`frametime` column, ms) | no | works for any Vulkan, DXVK or vkd3d-proton game; the runner sets `MANGOHUD=1` and `MANGOHUD_CONFIG=output_folder={APPDIR},autostart_log=<skip>,log_interval=0,log_duration=<duration>`. Do not add `no_display`: it also turns logging off. |
| `gpuload` | the baseline harness's `frame,t_ms,frame_ms` | no | so harness runs can be summarised and compared here |
| `plain` | one ms value per line | no | |

**MangoHud check on this PC** (vkcube in headless gamescope, through `o2g-bench run --frames mangohud`):
the reader got 536 of 600 frames (logging starts after 1 s; `autostart_log` is kept at >= 1 s), 60.0 FPS,
p99 16.73 ms. GPU order: MangoHud `gpu_list=0` reported 6.69 GB VRAM, 65% load, 117 W and NVML GPU0 read
6.84 GB, 65%, 117 W; `gpu_list=1` reported 0.49 GB and NVML GPU1 read 505 MiB, so the two orders match.
Without `gpu_list`, MangoHud reported GPU1 even when vkcube ran on GPU0, and `pci_dev=<GPU0 address>` did
not change that. MangoHud's frame times are per app and unaffected, but its GPU columns are only right
with an explicit `gpu_list`; the runner's per-GPU numbers come from NVML anyway. Pass extra MangoHud
settings with `--mangohud-config`, e.g. `--mangohud-config gpu_list=0`. gamescope may crash on exit
(exit code -11); the frames and samples are complete.

**For games: MangoHud**, because it is installed here, needs no change to the game, logs every frame, and runs
headless inside gamescope. DXVK itself has no frame-time file: in DXVK 3.2 the frame times exist only as the
on-screen `DXVK_HUD`, and `DXVK_LOG_LEVEL`/`DXVK_LOG_PATH` log messages, not frames (checked in the source).
**For our DXVK fork: the `o2g` CSV**, written at present time to `$O2G_FRAMES_CSV`, because only the fork knows
which GPU rendered each frame (MangoHud cannot see AFR, so `same_gpu_repeats` and `frames_per_gpu` need it).
Side note: DXVK 3.2 also reads `DXVK_FILTER_DEVICE_UUID`, which could pin one of two identical cards without the
Mesa layer (not tested).

## Summary fields (`summary.json`)
Frame fields are computed from the intervals between consecutive frames, after `--skip-seconds`.

| field | definition |
|---|---|
| `avg_fps` | intervals / sum of intervals |
| `p50_ms`, `p95_ms`, `p99_ms`, `max_ms` | linear-interpolated percentiles of the intervals |
| `fps_1pct_low`, `fps_0p1pct_low` | 1000 / mean of the slowest 1% (0.1%) of intervals, at least one interval |
| `interval_cv` | population stddev / mean of the intervals (AFR pacing; 0 = perfectly even) |
| `runts` | intervals < 0.5 × median (AFR micro-stutter: frames arriving in pairs) |
| `slow_frames` | intervals > 1.5 × median |
| `stutter_ratio` | (runts + slow_frames) / intervals |
| `frames_per_gpu`, `same_gpu_repeats` | from the `gpu` column; repeats = consecutive frames from the same GPU (0 for clean 2-GPU alternation) |
| `gpus.<i>` | `util_avg`, `util_max`, `pcie_tx_avg_mbs`, `pcie_rx_avg_mbs` (+ max), `mem_used_avg_mib`/`max`, `pcie_link_modal` and `pcie_link_seen` (e.g. `Gen4 x4`), `power_avg_w`, `sample_hz`, `idle_util_avg` (the second before launch), `vram_free_before_mib` |
| `config` | `mode` (single/afr), `gpus`, `resolution`, `scene`, `pin` |
| `driver` | NVIDIA driver version |
| `run`, `env`, `notes` | exit code, wall time, frame source, sampler CPU %, processes holding VRAM (names only), warnings such as a GPU already busy before launch |
| `simulated` | present and `true` only when the program wrote its frames from a model, not a GPU (`app/SIMULATED`, or `"simulated": true` in `app/summary.json`; [docs/rehearsal.md](../../docs/rehearsal.md)); `driver` then says `SIMULATED (no GPU)`, the first note says so, and `o2g-bench table` labels the run `(SIMULATED)` |

The command line is stored with the home folder replaced by `~`. `env.gpu_processes` lists process names of
other GPU users (only with `O2G_PROC_LIST=1`; off by default, because listing GPU processes can block
forever while a process is stuck in the driver): check it before publishing a result file.

## 1 GPU vs 2 GPUs with afrtest: `run-afr-compare.sh`
```bash
tools/bench/run-afr-compare.sh                      # from the repo root, after building afrtest
tools/bench/run-afr-compare.sh --size 1920x1080 --frames 300 --runs "gpu1 gpu0"
```
0. `GPU_SAMPLING=none|gpu0|5|2|1` (default `none`: no NVML at all) becomes `--no-nvml`, nothing (NVML for
   GPU0 only, GPU1 from sysfs) or `--gpu1-interval-ms N000 --nvml-min-ms N000` for every run (same names
   as the project's GPU sampling policy); `tools/afrtest/run_p1b_common.sh` does the same (no `gpu0`). `2` and `1`
   only when `GPU_SAMPLING_CLEARED` next to the stop file (`$O2G_SAMPLING_CLEARED` overrides the path) says
   the after-reboot sequence cleared that rate (missing = `5`); anything but `none` is refused while the
   stop file exists; both refusals exit 2 before any NVML call (`tools/afrtest/sampling_gate.sh`).
   `GUARD_NVML` is 0 with `none` and `gpu0` (the guard's query asks both GPUs), else 1 by default, with
   `GPU_SAMPLING` s kept between the guard's query and the bench's sampler; the script runs the guard
   itself around each bench run for that.
   Needs a guard: `--guard PATH` or `$O2G_GPU_GUARD`; `--no-guard` only on purpose. The calibration
   run and every measured run are wrapped in `pre`/`post`; post rc >= 3 stops the series (exit 6).
   `--gap-seconds N` (default 10) of idle time separates GPU runs.
1. Refuses to start while another GPU test is running (`--force` overrides).
2. Calibrates afrtest once on GPU1 (`--target-ms`, default 12) and passes that fixed `--steps`
   to every run, so all runs do the same work per frame.
3. Runs GPU1 alone, GPU0 alone and both GPUs (`--afr-args`, default `--gpus gpu0,gpu1`, plus e.g. `--split 4:5`) through
   `o2g-bench run`. The two-GPU run is skipped with a message while afrtest has no two-GPU mode.
4. Writes `results.md`: one table with avg FPS, lows, p99, interval CV, runts, load and
   pre-run load per GPU, and the speedup against the first run and the best single-GPU run.

`o2g-bench table RUN [RUN...]` makes that table for any set of run folders.

## Compare
`./o2g-bench compare BASE OTHER [OTHER...]` (summary files or run folders; the first is the baseline) prints
each metric with its change and `speedup = OTHER.avg_fps / BASE.avg_fps`. Changes under `--noise-pct`
(default 3%) are reported as "within noise": the baseline harness measured 0.1–0.6% avg-FPS and 1–2% 1%-low
spread across repeats on this PC. It warns when resolution, scene or driver differ. `--json` for scripts.

## Reading the numbers on this PC
- **Name the baseline GPU.** GPU0 drives the desktop and is often 70%+ busy before a test starts (`idle_util_avg`
  shows it); GPU1 sits in a Gen4 x4 slot. The same load ran at about 190 FPS on GPU0 and 307 FPS on GPU1 in the
  baseline harness.
- **Other GPU users show up in the samples.** A llama.cpp-server or a teammate's test on the same GPU raises `util`
  and `mem_used`; the summary notes llama.cpp-server when it holds VRAM, and `env.gpu_processes` lists the others
  (with `O2G_PROC_LIST=1`).
- **PCIe MB/s counts bus bytes, not payload.** The runner uses NVML's cumulative PCIe byte counters (rate over the
  whole 100 ms between samples; `run.pcie_source` = `counter`), falling back to NVML's 20 ms window reading
  (`window`) on drivers without them. With a known 16 MiB copy each way per frame on GPU1 (2725 MiB/s expected)
  it read 3154 MiB/s host-to-GPU (1.16×) and 3746 MiB/s GPU-to-host (1.37×), about the same overhead the harness
  found with the window method. Use it for order of magnitude and 1 vs 2 GPU comparisons. "MB/s" here is MiB/s.
- **The PCIe link changes speed.** GPU1 idles at Gen1 and reaches Gen4 under load; `pcie_link_seen` counts samples
  per link state during the measured window.

## Does sampling disturb the load?
Each GPU is sampled in its own thread at nice +10; a sample is a handful of NVML reads (about 0.5–1 ms of CPU,
more on a GPU whose link is idling). The self-test measured 10.0 samples/s per GPU and 3–5% of one CPU core for
the sampler (`run.sampler_cpu_pct` in every summary). The runner does no GPU work and opens no window; the
command's output goes to `stdout.log`.

## Files
`o2g-bench` entry point · `o2gbench/cli.py` commands · `o2gbench/nvml.py` NVML + sampler · `o2gbench/frames.py`
frame readers · `o2gbench/stats.py` statistics + compare · `o2gbench/report.py` tables ·
`o2gbench/selftest.py`, `o2gbench/synthload.py` self-test · `tests/` unit tests with fixed inputs in `tests/data/`.

## GravityMark

No GravityMark numbers, screenshots or result files are published or committed (project rule; local reference runs only). Run folders are ignored by git.
