# NVML and link-state reads: one rule for every tool

NVML queries go to the GPU's firmware, and a stalled firmware call sat at
both GPU1 hangs ([link-aer-risks.md](link-aer-risks.md), items 1-3 and 12).
Every tool in this repository that reads GPU state follows the rule below.
Where a tool needs a different default, the rule changes here first.

## The rule

1. **GPU0 and GPU1.** GPU0 is the NVIDIA GPU with the lowest PCI address (the
   display card). GPU1 is every other NVIDIA GPU. Tools list GPUs from sysfs
   in PCI order. They never list them from NVML handles by index.
2. **No NVML call to GPU1 by default.** No handle lookup and no query. NVML
   handles are looked up by PCI address, and only for GPUs NVML is allowed to
   ask.
3. **GPU1 gets NVML only when asked,** with an explicit per-tool option, at
   an interval of at least **5000 ms**. Shorter intervals are refused before
   NVML is loaded. The minimum drops (to 2 s, then 1 s) only after the
   after-reboot sequence has cleared that rate, and then only with an
   explicit option that names the new minimum. PCIe traffic counters stay off
   for GPU1 unless asked separately.
4. **Link state from sysfs, on the port above the GPU.**
   - The current speed and width come from the upstream port's
     `current_link_speed` / `current_link_width`. That is the same link seen
     from the chipset side, so the kernel's config read never crosses it.
   - The maximum is the GPU's `max_link_*` capped by the port's, read once
     per GPU. For GPU1 it is the port's alone.
   - GPU1: port files only. Its own `max_link_*` and `aer_dev_correctable`
     (reads of the GPU itself) are not read unless `$O2G_GPU1_DEV_FILES=1`.
     Finding it reads only `vendor` and `class`, values the kernel keeps.
   - At most one current-state read per GPU per second.
   - Never the GPU's own `current_link_*`.
   - NVML's link functions are used only where sysfs has no answer (Windows),
     and only for a GPU NVML is allowed to ask.
5. **Stop flag.** While the GPU stop file exists, no NVML call is made at
   all (the existing rule of each tool).
   **GPU1 in a virtual machine.** While `GPU1_IN_VM` exists (next to the stop
   file, or `$O2G_GPU1_IN_VM_FILE`), or `GPU1_VM_ONLY` next to it, GPU1 is
   handed to a virtual machine:
   tools list GPU0 alone (the sysfs scan stops at the first NVIDIA display
   device, so no file of GPU1 or of its port's link is read), no NVML call
   names GPU1 whatever the options say, and no run starts. The files are made
   and removed only by whoever runs the machine, never by the tools.
6. **Counted and tested.**
   - Each tool counts its NVML calls per GPU and reports them.
   - Each tool has a test that runs its default path against the fake NVML
     library (`core/link/tests/fake_nvml.cpp`, which counts calls per
     device). The test fails if any call reaches GPU1.

Not checked on a GPU: whether `nvmlInit` itself touches every GPU. A tool
that needs no GPU0 data does not load NVML at all.

## Where each tool stands

| Tool | Default | GPU1 NVML when asked | Link state | Test |
|---|---|---|---|---|
| `core/link` `GpuMonitor` (C++) | no NVML for any GPU (not even loaded) | `MonitorOptions::nvmlIntervalMs`, at least `minNvmlIntervalMs` (5000) | `LinkReader`: port above, max once, at most 1/s | `o2g_link_health_unit` (fake NVML, fake sysfs) |
| `tools/linktest` | no NVML; free VRAM from `VK_EXT_memory_budget` | `--nvml-gpu1-ms` (at least `--nvml-min-ms`, 5000), `--nvml-at-start` | port above; per-frame reads only with `--per-frame-link` | builds only (GPU tool) |
| `tools/bench` (`o2g-bench run`, `gpus`) | NVML for GPU0 at `--hz`; GPU1 from sysfs (link, AER) | `--gpu1-interval-ms` (at least `--nvml-min-ms`, 5000), `--gpu1-pcie-counters`; `gpus --gpu1-nvml` | `sysfs.SysfsGpus`: port above, max once, at most 1/s | `tests/test_bench.py` `NvmlPolicy`, `SysfsLink` |
| `tools/app` Live page (`live.GpuSampler`) | NVML for GPU0; GPU1 is listed when the sampler opens and then not read at all, no link or AER file either (its card says "Not read"; the GPU guard checks it before and after a game); `$O2G_GPU1_SYSFS=1` brings back the link from sysfs, once a second | `gpu1_nvml_ms` (at least 5000), one sample per interval; no switch in the app | through `o2gbench` | `test/test_app.py` `TestGpuNvmlPolicy`; `test/test_backend.py` `TestGpuCardRender` |
| runners `tools/afrtest/run_*.sh` (through `run_p1b_common.sh`), `tools/bench/run-afr-compare.sh` | `GPU_SAMPLING=none`: the bench gets `--no-nvml`, the guard `GUARD_NVML=0` | `GPU_SAMPLING=5`, or `2` / `1` when `GPU_SAMPLING_CLEARED` says that rate is cleared (`tools/afrtest/sampling_gate.sh`; refused with exit 2 otherwise and while the stop file exists) | through `o2gbench` | `tools/afrtest/test_runners.py` (real bench code on the fake NVML, fake `nvidia-smi` and guard: 0 calls by default) |
| `tools/d3d11smoke/bench-afr.sh` | `GPU_SAMPLING=none`: the bench gets `--no-nvml`; no `nvidia-smi` in any mode | `GPU_SAMPLING=5`, or `2` / `1` when cleared (`tools/afrtest/sampling_gate.sh`); `gpu0` = GPU0 only | through `o2gbench` | `tools/d3d11smoke/test_gpu1_vm.py` (fake bench and `nvidia-smi`, every call logged) |
| `tools/app` doctor, guide, diagnostics | no NVML; the diagnostics bundle reports the app's NVML calls per GPU (`gpu-sampling.txt`) | (none) | sysfs | `TestDiagnostics`, `TestGpuNvmlPolicy` |

`O2G_PROC_LIST=1` (the bench's GPU process list) runs `nvidia-smi`, which
asks every GPU. It is an explicit request that includes GPU1. It is off by
default.
