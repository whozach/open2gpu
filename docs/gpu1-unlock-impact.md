# The second GPU's unlock: what each marker file switches

The second GPU (GPU1, `0000:07:00.0` on the test PC) was held for a virtual machine. Two marker files in
the testing folder (`<testing-dir>`, the folder above the GPU guard's own folder) say so:

- `GPU1_IN_VM`: a VM has GPU1 now. Nothing of ours touches GPU1.
- `GPU1_VM_ONLY`: GPU1 is kept for a VM on this machine. Two-GPU work is refused the same way.

The unlock goes in this order. First GPU1 is bound to the nvidia driver at a boot. Then read-only
checks of that boot pass. Only then is each marker removed, by whoever runs the machine. The tools never
create or remove these files. `GPU_STOP` is separate: the unlock does not change it, and every tool
below still refuses while it exists.

This page lists every place where removing a marker changes what happens, the test that proves both
directions, and what changes at the reboot itself, before any marker is removed. It uses the code of
main at the time of writing, plus the changes on this branch (marked **new**).

## 1. Places that read the markers

"Present" means the marker exists, or its state cannot be read. Each test runs in one folder: the marker
is set, the run is refused, the marker is removed, and the same command then runs. Nothing is remembered
between runs, and one-GPU runs work either way.

| Place | Reads | While a marker is present | After both are removed | Flip test (present refuses, removed allows) |
|---|---|---|---|---|
| `tools/layerprobe/run-stage.sh` | both markers, the nvidia driver folder (2 GPUs bound) | S2, S3, `--watch-port` and `--pci=<GPU1>` refused (exit 2, no run folder). S0 and S1 run on GPU0 | S2/S3 run when 2 GPUs are on the driver, the real-twin OK file exists **and (new)** `IDLE_PAIR_READY` is a two-GPU idle flag of this boot (section 3) | `run_stage_test.sh`: `flip-<marker>-on/off-S2/S3`, `flip-both`, `flip-left`, `pair-*` |
| `tools/linktest/run-copyin.sh` | both markers, the driver folder. linktest also gets `--stop-file=GPU_STOP,GPU1_IN_VM` (the copy ends if either appears mid-run) | refused (exit 2, nothing started) | runs when 2 GPUs are on the driver **and (new)** the two-GPU idle flag is valid | `run_copyin_test.sh`: `flip <marker> present/removed`, `pair flag *` |
| `tools/afrtest/run_p1b_common.sh`, `run_f5.sh` (sources the first) | both markers next to `$O2G_STOP_FILE`. That variable is required: the run stops without it | refused (exit 2). A marker appearing mid-series stops the next run (exit 3) | runs only through the two-GPU gates, asked once at the start of the series: a pair idle flag of this boot (`kind=pair-idle`, at most 3600 s old), `idle-flag.sh check-pair` and `pair-refuse.sh` (`PAIR_STAGE=full`); else exit 2, nothing started (section 2). `GPU_SAMPLING=none` stays the default, so GPU1 gets no NVML call unless that rate is cleared | `test_runners.py`: `... while <marker> exists (flip)`, `... after <marker> is removed`, the pair-gate section (`pair flag: ...`, `<marker> removed, ...`, the claim runners) |
| `layer/src/real_twin_gate.h` (real-GPU twin, checked at every `vkCreateDevice`) | `GPU_STOP`, both markers next to `$O2G_LAYER_REAL_OK_FILE` | no twin. The game's own device is unchanged | twin made at the next device creation, **only if** the OK file exists too (a second, separate key) | `layer_logic_test` (gate verdicts). `layer_steps_realtwin_test`: `... before the unlock`, `... removed`, `both markers`, `both markers removed` |
| D3D12 fork (vkd3d-proton, `libs/vkd3d/vkd3d_o2g_twin_device.h`, `o2g.c`) | the file named by `O2G_GPU1_IN_VM_FILE` (at twin creation, then every N presents). The file named by `O2G_GPU1_VM_ONLY_FILE` (at device creation). Only when the runner names them | `GPU1_IN_VM`: no twin. If it appears mid-run, the twin is destroyed and is not made again in that process. `GPU1_VM_ONLY`: plain one-GPU mode (`O2G_AFR` ignored, GPU1 never enumerated). Unreadable counts as present | AFR and the twin as asked, from the next process | `tests/o2g/o2g_twin_device_test.c` (created when absent, refused when present or unknown, watch). `o2g_hooks_test.c` `test_plain_one_gpu` (absent: AFR plus twin. Present or unreadable: off) |
| D3D11 fork (DXVK, `src/dxvk/dxvk_o2g_vm.h`) | the same two variables | the same: no second device. Plain one-GPU mode | as asked | `tests/o2g/vm_test.cpp`, `tests/o2g/run.sh` (`[afr]` without the file, `[]` with it) |
| Bench (`tools/bench/o2gbench/guard.py` `check_stop`: `o2g-bench run`, `selftest`, and `run-afr-compare.sh`) | `GPU1_IN_VM` (next to the stop file, or `$O2G_GPU1_IN_VM_FILE`) and `GPU1_VM_ONLY` next to it | nothing starts. GPU list = GPU0 alone (sysfs scan stops at GPU0, NVML asked about GPU0 only) | both GPUs listed. NVML for GPU1 only with an explicit GPU1 interval of at least 5000 ms (default: none). Of GPU1, only its port's files are read (section 2) | `tools/ci/test_gpu1_unlock.py` (**new**: guard flip for both markers, one-GPU reader reads nothing of GPU1, port-only reads after the unlock, GPU1's own files only with `O2G_GPU1_DEV_FILES=1`). `tools/bench/tests/test_bench.py` |
| App (`tools/app/o2gapp`: `launcher.py`, `live.py`, `checks.py`, `doctor.py`, `guide.py`, `diagnostics.py`) | `GPU1_IN_VM` (same place as the bench) and `GPU1_VM_ONLY` next to it | every launch refused at planning, `run.sh` refuses if it appears later. Sampler opens for GPU0 alone. Banner "GPU1 is in a VM" | the running sampler opens both GPUs again **without a restart**. GPU1 is listed (its class and vendor files, once per open) and then not read again: no link, AER or other file of it, unless `O2G_GPU1_SYSFS=1` (port link once per round). NVML for GPU1 only if its interval setting is above 0 | `tools/app/test/test_gpu1_vm.py` (`test_sampler_never_asks_about_gpu1` covers set, gone, set again; `test_no_false_alert_when_the_file_goes`) |

### Tools in the testing folder (not in this repository; listed because removing a marker changes them)

| Tool | Reads | After removal |
|---|---|---|
| `gpu-guard.sh` | `GPU1_IN_VM` (only to tag `vm_running`; never reads GPU1) | a two-GPU run needs the guard's pair mode (both ports watched, journal), not today's single mode |
| `single-gpu-refuse.sh` | `GPU1_IN_VM` (performance runs refused while it exists), GPU1 names in the arguments | `run-stage.sh` asks it before S2/S3 (`RUN_KIND=correctness`): it has to allow GPU1 in pair mode, or S2/S3 stay refused |
| `idle-flag.sh` | both markers (box mode refused) | it also writes a copy of the single-GPU flag as `IDLE_PAIR_READY` (`kind=single-gpu-idle`). **New:** `run-copyin.sh` and S2/S3 refuse that copy (section 3) |
| `gpu-sampling.sh` | `GPU1_IN_VM` (no NVML call at all while it exists) | its NVML modes would query GPU1. Keep `GPU_SAMPLING=none` until GPU1 NVML is cleared |
| `p2-game-measure.sh` | `GPU1_IN_VM` (nothing starts, GPU1's AER not read) | starts, and reads GPU1's AER files before and after each run |
| `quiet-gate.sh` | a `qemu-system-*` process, not the marker | unchanged |

## 2. What changes at the reboot, before any marker is removed

- **The app and the bench read `GPU1_VM_ONLY` as well as `GPU1_IN_VM`** (from the app/bench marker fix
  on). While that marker exists after the reboot, they list GPU0 alone and read no file of GPU1. That fix
  has to be on the code that runs at the first boot with GPU1 on nvidia.
- **What the bench's sysfs reader reads of GPU1** after the markers are gone (from
  `test_gpu1_unlock.py`): only its port's files (`0000:00:02.2` in the test tree): `max_link_*` once,
  `current_link_*` at most once a second, `aer_dev_*` at every sample. No file of GPU1 itself.
  `O2G_GPU1_DEV_FILES=1` adds GPU1's own `max_link_*` (a config-space read of GPU1, going by the Linux
  PCI sysfs code; not re-checked here) and `aer_dev_correctable`. The app's sampler reads less: GPU1 is
  listed and then not read at all unless `O2G_GPU1_SYSFS=1`.
- **Every Vulkan program sees two identical GPUs.** The Vulkan loader's device-ID filter cannot tell
  them apart (same device ID). Our runners pin GPU0 by PCI address (`--pci=0000:01:00.0`). A game
  through the forks uses the device the translation layer picks. Which one is first is not checked here.
- **`nvidia-smi --query-gpu=...` without `-i`** asks both GPUs. Use `-i 0000:01:00.0` until NVML on
  GPU1 is cleared.

- **Which refusal script decides.** `single-gpu-refuse.sh` stays the gate of the GPU0-only series and
  keeps refusing GPU1 words after the unlock. The two-GPU steps ask `<testing-dir>/tools/pair-refuse.sh`
  instead (gates: no marker and no `GPU_STOP`, the post-reboot reads of this boot OK, a pair idle flag
  of this boot, and for `full` also `GPU1_TOUCH_OK` of this boot):
  - `run-stage.sh` S2/S3: `PAIR_STAGE=full`. S0/S1 with `--pci=<GPU1>` (the first light step on GPU1
    alone): `PAIR_STAGE=touch`. Every other stage: `single-gpu-refuse.sh`. Without `pair-refuse.sh`,
    `single-gpu-refuse.sh` decides every stage, so GPU1 stays refused.
  - `run-copyin.sh`: `PAIR_STAGE=full`, asked after its own checks, with linktest's arguments plus
    `--gpus=gpu0,gpu1`. The copy always uses both GPUs, and its arguments need not name the second GPU
    (without that word `pair-refuse.sh` lets it through as a command that names no GPU1).
  - The P1 runners (`tools/afrtest/run_p1b_common.sh`, so every `run_p1b_*.sh`, `run_f5.sh`, `run_split_claim.sh`,
    `run_pacer_compare.sh`, `run_rss_check.sh`, `run_submit_trace.sh`): once, at the start of a series, before the
    guard, after the marker check: the runner's own check of `IDLE_PAIR_READY` (`kind=pair-idle`, `boot_id` of
    this boot, `created_epoch` at most 3600 s old or the flag's smaller `max_age_s`, not in the future), then
    `tools/idle-flag.sh check-pair` (what `run-queue.sh --pair` checks), then `pair-refuse.sh` with
    `PAIR_STAGE=full`, `RUN_KIND` (default `perf`) and the script's name and arguments plus `--gpus=gpu0,gpu1`.
    Unlike `run-stage.sh`, a missing tool refuses (every one of these runs uses both GPUs). The flag is read once,
    like `run-queue.sh --pair` without `--flag-each`: the guard and the marker and stop-file checks still run
    before every run. Because the gates are asked once, a timing series (`RUN_KIND` perf, the default) also needs
    `O2G_PRERUN` (the quiet gate before every run, set by `run-queue.sh --pair --quiet`, which also holds the slot
    lock and watches for a game); without it the runner refuses (exit 2), as `run_single_gpu.sh` does.
    `RUN_KIND=correctness` does not need it.
  - Tests: `run_stage_test.sh` (`refusal ...`, `pr-*`), `run_copyin_test.sh` (section 6), `test_runners.py`
    (pair-gate section; `O2G_TEST_PAIR_TOOLS=<testing-dir>/tools` also runs it against copies of the real tools;
    `--mutants-only`: 21 mutants of the gate).

## 3. New on this branch: the two-GPU idle flag

`IDLE_PAIR_READY` used to be enough just by existing. The single-GPU idle tool writes a copy of its flag
under that name (`kind=single-gpu-idle`, GPU0 only). Once the markers are gone, that copy would have
let a two-GPU copy run or S2/S3 start on an idle check of GPU0 alone. Both runners now read the flag,
and refuse unless:

- it exists and is not `kind=single-gpu-idle`;
- its `boot_id=` equals `/proc/sys/kernel/random/boot_id`. A flag without one, such as the old
  timestamp-only pair flag, is refused;
- its `created_epoch=` is at most `max_age_s=` seconds old (default 3600).

The flag writer for the pair should write `kind=<anything but single-gpu-idle>`, `boot_id=`,
`created_epoch=` and `max_age_s=`, the same fields as the single-GPU flag. Tests set
`O2G_BOOT_ID_FILE` and `O2G_NOW_EPOCH` to fixed values. S0 and S1 do not read this flag.

## 4. Unchanged by the unlock

`GPU_STOP` refuses everything as before. The guard runs before and after every GPU run. One run at a
time. The real-twin OK file is still needed for the layer's twin. `GPU_SAMPLING=none` is the runners'
default, and NVML on GPU1 needs its own clearance (`docs/nvml-policy.md`).
