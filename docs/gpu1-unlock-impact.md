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
| `tools/afrtest/run_p1b_common.sh`, `run_f5.sh` (sources the first) | both markers next to `$O2G_STOP_FILE`. That variable is required: the run stops without it | refused (exit 2). A marker appearing mid-series stops the next run (exit 3) | runs. `GPU_SAMPLING=none` stays the default, so GPU1 gets no NVML call unless that rate is cleared | `test_runners.py`: `... while <marker> exists (flip)`, `... after <marker> is removed` |
| `layer/src/real_twin_gate.h` (real-GPU twin, checked at every `vkCreateDevice`) | `GPU_STOP`, both markers next to `$O2G_LAYER_REAL_OK_FILE` | no twin. The game's own device is unchanged | twin made at the next device creation, **only if** the OK file exists too (a second, separate key) | `layer_logic_test` (gate verdicts). `layer_steps_realtwin_test`: `... before the unlock`, `... removed`, `both markers`, `both markers removed` |
| D3D12 fork (vkd3d-proton, `libs/vkd3d/vkd3d_o2g_twin_device.h`, `o2g.c`) | the file named by `O2G_GPU1_IN_VM_FILE` (at twin creation, then every N presents). The file named by `O2G_GPU1_VM_ONLY_FILE` (at device creation). Only when the runner names them | `GPU1_IN_VM`: no twin. If it appears mid-run, the twin is destroyed and is not made again in that process. `GPU1_VM_ONLY`: plain one-GPU mode (`O2G_AFR` ignored, GPU1 never enumerated). Unreadable counts as present | AFR and the twin as asked, from the next process | `tests/o2g/o2g_twin_device_test.c` (created when absent, refused when present or unknown, watch). `o2g_hooks_test.c` `test_plain_one_gpu` (absent: AFR plus twin. Present or unreadable: off) |
| D3D11 fork (DXVK, `src/dxvk/dxvk_o2g_vm.h`) | the same two variables | the same: no second device. Plain one-GPU mode | as asked | `tests/o2g/vm_test.cpp`, `tests/o2g/run.sh` (`[afr]` without the file, `[]` with it) |
| Bench (`tools/bench/o2gbench/guard.py` `check_stop`: `o2g-bench run`, `selftest`, and `run-afr-compare.sh`) | `GPU1_IN_VM` (next to the stop file, or `$O2G_GPU1_IN_VM_FILE`). **`GPU1_VM_ONLY` is not read on main** | nothing starts. GPU list = GPU0 alone (sysfs scan stops at GPU0, NVML asked about GPU0 only) | both GPUs listed. NVML for GPU1 only with an explicit GPU1 interval of at least 5000 ms (default: none). GPU1's sysfs files are read (section 2) | `tools/ci/test_gpu1_unlock.py` (**new**: guard flip, one-GPU reader reads nothing of GPU1, the files read after the unlock). The `GPU1_VM_ONLY` case is skipped until the bench knows that file. `tools/bench/tests/test_bench.py` |
| App (`tools/app/o2gapp`: `launcher.py`, `live.py`, `checks.py`, `doctor.py`, `guide.py`, `diagnostics.py`) | `GPU1_IN_VM` (same place as the bench). **`GPU1_VM_ONLY` is not read on main** | every launch refused at planning, `run.sh` refuses if it appears later. Sampler opens for GPU0 alone. Banner "GPU1 is in a VM" | the running sampler opens both GPUs again **without a restart** and reads GPU1's sysfs files at every sample. NVML for GPU1 only if its interval setting is above 0 | `tools/app/test/test_gpu1_vm.py` (`test_sampler_never_asks_about_gpu1` covers set, gone, set again; `test_no_false_alert_when_the_file_goes`) |

The app and the bench count `GPU1_VM_ONLY` like `GPU1_IN_VM` on a separate change that is not on main.
With it, `test_gpu1_unlock.py` runs its `GPU1_VM_ONLY` case too, and it passes.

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

- **On main, the app and the bench ignore `GPU1_VM_ONLY`.** From the first boot with GPU1 on nvidia,
  they list GPU1 and read its sysfs files while that marker still exists. They make no NVML call to GPU1
  by default. Land the change that makes them read `GPU1_VM_ONLY` before that boot, or keep the app
  closed until the markers are removed.
- **What the sysfs reader reads of GPU1** (bench and app, both GPUs listed; from
  `test_gpu1_unlock.py`): GPU1's own `max_link_speed`/`max_link_width` once per session, its
  `aer_dev_correctable`, and its port's `current_link_speed`/`current_link_width` (at most once a second)
  and `aer_dev_*` at every sample. By the Linux PCI sysfs code (not re-checked here), the link files are
  read from config space each time: the `max_link_*` reads touch GPU1 itself, the `current_link_*` reads
  its port. The AER files are kernel counters. If GPU1 is to get no sysfs polling beyond the guard, the
  reader has to skip GPU1's own files after the unlock too.
- **Every Vulkan program sees two identical GPUs.** The Vulkan loader's device-ID filter cannot tell
  them apart (same device ID). Our runners pin GPU0 by PCI address (`--pci=0000:01:00.0`). A game
  through the forks uses the device the translation layer picks. Which one is first is not checked here.
- **`nvidia-smi --query-gpu=...` without `-i`** asks both GPUs. Use `-i 0000:01:00.0` until NVML on
  GPU1 is cleared.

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
