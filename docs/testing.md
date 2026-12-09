# Testing: render core and afrtest

What is tested, by which test, and what is not. Everything in sections 1-3
runs on the CPU only: no GPU and no Vulkan driver are used. The afrtest
command-line tests run with the Vulkan loader pointed at no driver, so a path
that reached device code would fail instead of touching a GPU.

## Run everything (CPU)

```sh
cmake -S tools/afrtest -B build/afrtest && cmake --build build/afrtest
ctest --test-dir build/afrtest          # 41 tests (7 mutation checks skipped): core, edge, soak, firewall, CLI, runner GPU sampling, fuzz, report (and its mutation check), docs, rehearsal, title profiles (loader, tool, mutation check), logical owners (and their mutation check), frame columns, frame ring (C++, Python, Python with in-place restarts), reader fuzz, submit trace (C++ and Python), split properties, platform layer, link teardown (incl. the host-relay link), link host relay, link health, single-GPU report and runner, D3D12 run environment (and its mutation check), D3D11 smoke one-GPU and VM rules, D3D10 and D3D12 smoke source and exe imports, Windows title dry run, Windows layer registry script
O2G_MUTANTS=1 ctest --test-dir build/afrtest -L mutants   # the 7 mutation checks (the first 4: ~23 min with -j2)
```

Run `O2G_MUTANTS=1 ctest -L mutants` before any change to a report, profile or runner. The mutation checks
(label `mutants`: `afrtest_report_mutants`, `o2g_profile_mutants`, `afrtest_single_report_mutants`,
`afrtest_single_runner_mutants`, `afrtest_runners_mutants`, `o2g_logical_owner_mutants`, `d3d12run_vkd3d_info_mutants`) break the code in copies and require the tests to fail on each; they take
minutes each, so the default run and CI skip them (`tools/ci/if-mutants.sh`: exit 77 unless `O2G_MUTANTS=1`).
Last full result, 2026-12-08: `afrtest_report_mutants` 46/46 caught, `o2g_profile_mutants` 51/51,
`afrtest_single_report_mutants` 62/62, `afrtest_single_runner_mutants` 29/29 (all four with `-j2`: 1348 s); after the runner's idle flag, `O2G_PRERUN`
and TERM changes, `afrtest_single_runner_mutants` 37/37; after runbook v8 (GPU1 tag, device pin),
`afrtest_single_report_mutants` 74/74 and `afrtest_single_runner_mutants` 52/52; `o2g_logical_owner_mutants` 36/36 and `d3d12run_vkd3d_info_mutants` 12/12 (2026-12-08, new); PREREG-1 amendment 3 (`guard.noise`): the new mutants alone, `afrtest_report_mutants` 9/9, `afrtest_single_report_mutants` 9/9, `afrtest_single_runner_mutants` 3/3, `afrtest_runners_mutants` 2/2 (2026-12-08).

| ctest name | Program | Time | What it checks |
|---|---|---|---|
| `o2g_core_tests` | `core/tests/core_tests.cpp` | ~2 s | behaviour of every core module (section 1) |
| `o2g_edge_tests` | `core/tests/edge_tests.cpp` | <0.1 s | bad, extreme and odd inputs (section 2), ~150,000 checks |
| `o2g_soak` | `core/tests/soak.cpp` | ~0.2 s | 10 simulated minutes, 4 runs (section 3) |
| `o2g_pacer_firewall` | `core/tests/pacer_firewall.sh` | <0.1 s | source check: pacing code reads no per-GPU time; the platform wait decides no time |
| `afrtest_pacer_cli` | `tools/afrtest/test_pacer_cli.sh` | <0.5 s | 33 pacer settings cases (flags and environment) |
| `afrtest_runners` | `tools/afrtest/test_runners.py` | ~20 s | the runners' GPU sampling policy ([nvml-policy.md](nvml-policy.md)): `run_f5.sh`, `run_p1b_common.sh` and `run-afr-compare.sh` run with the real bench code on the fake NVML library and a fake sysfs, a fake `nvidia-smi`, guard and afrtest, every call logged; the default run makes 0 NVML calls (0 to GPU1); rates `GPU_SAMPLING_CLEARED` has not cleared, and any NVML while the stop file exists, are refused with exit 2 and 0 calls; `GUARD_NVML` is 0 under `none`; the guard's query stays `GPU_SAMPLING` s from the sampler (34 cases); the two-GPU gate of `run_p1b_common.sh` (a pair idle flag of this boot, `idle-flag.sh check-pair`, `pair-refuse.sh PAIR_STAGE=full`, each asked once before the guard; a refusing or missing one refuses with exit 2) for it and the claim runners; a run whose guard writes `guard.noise` (PREREG-1 amendment 3) is noted and the series goes on; a timing series (`RUN_KIND` perf, the default) without `O2G_PRERUN` refused with exit 2 (correctness allowed); `O2G_TEST_PAIR_TOOLS=<testing-dir>/tools` also runs the gate against copies of the real tools. **Test-only:** `O2G_BOOT_ID_FILE` and `O2G_NOW_EPOCH` (a fixed boot id and clock) exist for these tests, and a real series runs on the real ones; the runner takes the testing folder (pair flag, `tools/idle-flag.sh`, `tools/pair-refuse.sh`) from the folder of `O2G_STOP_FILE`, so a series with `O2G_STOP_FILE` pointed at another folder reads that folder's flag and tools: out of scope, never done for a real series |
| `afrtest_runners_mutants` | `tools/afrtest/test_runners.py --mutants-only` | ~3 min | label `mutants`, skipped unless `O2G_MUTANTS=1`: 23 broken copies of the two-GPU gate in `run_p1b_common.sh` (flag kind, boot, age, future, the tools' answers, `PAIR_STAGE`, the words, `RUN_KIND`, `O2G_PRERUN`, the order after the marker check, a `guard.noise` run stopping the series or not noted); the pair-gate section of `test_runners.py` must fail on each |
| `afrtest_claim_pins` | `tools/afrtest/test_claim_pins.py` | ~40 s | PREREG-1 amendment 2 for the two claim runners (`run_pacer_compare.sh` part `repeat`, `run_split_claim.sh`): every run's afrtest command line carries the pinned values (2 frames in flight, warmup 30, ramp 1.5 s, no hashing, the pinned host ring, tick 165 Hz divisor 1, the arm's pacer and split, the cost's steps and frames); `RAMP_S`, `TICK_HZ` or `O2G_PACER_DIV` away from the pins refuses with exit 2 before any run; `PACER` and `O2G_PACER_HZ` in the environment cannot move the split runner's pins; no other afrtest flag (`--unshown`, `--latest-ready`, `--fixed-start`, `--max-fps`, `--spin-us`, `--submit-thread`, `--trace-submit`, ...) may appear in a claim run and `--print-config` must show those settings at 0; the pacer series runs split 2:3, the split series its arm's split; the two-GPU gate of `run_p1b_common.sh` stops both claim runners (and every other runner that sources it) before the first run for each of: no pair idle flag, a flag of another kind, boot or age (the runner's 3600 s cap also when the flag names more), a flag from the future, no `O2G_PRERUN`, a `GPU1_VM_ONLY` or `GPU1_IN_VM` marker, `idle-flag.sh check-pair` or `pair-refuse.sh` refusing or missing. A fake bench, guard and stop file; the real afrtest only for `--print-config` when built (touches no GPU) |
| `afrtest_single_runner_pins` | `tools/afrtest/test_single_runner_pins.py` | ~10 s | `run_single_gpu.sh --dry-run` for every cost and stage (G3, G5, C0'): the planned afrtest command is `--gpu gpu0 --pacer off`, the cost's steps, 2000 frames (C0': 300 with `--hash-every 1`), warmup 60, 2 frames in flight, ramp 1.5 s and no other flag; the arms differ in `OPEN2GPU_AFR=1` (arm B) only; ABBA order, `GPU_SAMPLING=none`, `GUARD_NVML=0`, the layer path in both arms; a moved environment (`GPU_SAMPLING=5`, `GUARD_NVML=1`, `O2G_PACER`, `OPEN2GPU_AFR`, `VK_INSTANCE_LAYERS`, `O2G_GPU0_PCI` naming another GPU) is refused. Nothing starts (dry run, stand-in tools, touches no GPU) |
| `d3d11smoke_gpu1_vm` | `tools/d3d11smoke/test_gpu1_vm.py` | ~30 s | `GPU_STOP` / `GPU1_IN_VM` in `run-wine.sh`, `afr-check.sh` and `bench-afr.sh` with a fake wine, wineserver, gamescope, nvidia-smi and bench: nothing starts while either file exists (exit 6, no call, output folder untouched); the fork gets `O2G_GPU1_IN_VM_FILE`; `GPU1_IN_VM` appearing mid-run stops the run within about a second, marks it INVALID and ends the series; while `GPU1_VM_ONLY` exists (one GPU) everything that needs GPU1 is refused with exit 2 before a folder is made and `bench-afr.sh` calls no `nvidia-smi`; `dxvk-info.sh` writes the DXVK version, fork marker, descriptor heap/buffer state, binding model and `DXVK_CONFIG` of every run (CRLF logs); `run-wine.sh` turns descriptor heaps off unless `DXVK_CONFIG` is set; `bench-afr.sh` follows `GPU_SAMPLING` (none: `--no-nvml`; gpu0; 5/2/1 through the sampling gate) and never calls `nvidia-smi`; `SMOKE_API=d3d10` runs `d3d10smoke.exe` with `d3d10core`, `d3d11` and `dxgi` overridden; `SMOKE_API=d3d12` runs `d3d12smoke.exe` with DXVK's `dxgi` and VKD3D-Proton's `d3d12` + `d3d12core` from `VKD3D_DLLS` (flat folder or the fork's build layout; unset: refused), `VKD3D_CONFIG` with `no_descriptor_heap`, the vkd3d log in the run folder and `vkd3d-info.txt` after the run; any other API is refused; `RUN_DRY=1` applies the same refusals (same exit codes), then lists exe, DLLs, overrides, `DXVK_CONFIG` and `O2G_*` and creates, copies and starts nothing (exit 1 when a file is missing) (73 checks; `--mutate`: 64 mutants of the runners, each must fail) |
| `d3d10smoke_static` | `tools/d3d11smoke/test_d3d10smoke.py` | <1 s | the D3D10 variant `d3d10smoke.cpp` without running it: device from `D3D10CreateDevice` (no D3D11 call), `vs_4_0`/`ps_4_0`, shader text, expected-hash and ramp functions and result line formats identical to `d3d11smoke.cpp`, `Map(WRITE_DISCARD)` and a draw every frame, full readback check; `build.sh` builds both bitnesses with `-ld3d10`; built exes (when present; `D3D10SMOKE_REQUIRE_EXE=1` requires them): PE machine, `D3D10CreateDevice` from `d3d10.dll`, no direct `d3d11.dll`/`d3d10core.dll` import (20 checks with both exes; `--mutate`: 10 mutants, each must fail) |
| `d3d12smoke_static` | `tools/d3d11smoke/test_d3d12smoke.py` | <1 s | the D3D12 variant `d3d12smoke.cpp` without running it: device from `D3D12CreateDevice` on the chosen adapter (no D3D11 call), `vs_5_0`/`ps_5_0`, shader text, expected-hash and ramp functions and result line formats identical to `d3d11smoke.cpp`; frame loop: two slots (fence waited before the allocator reset), one command list per frame on one direct queue, each frame's constants in its own 256-byte slice of a mapped upload buffer bound as a root CBV, a fence signal per frame, `Present` every frame with `--swapchain`, readback of the last frame; `build.sh` builds both bitnesses with `-ld3d12`; built exes (when present; `D3D12SMOKE_REQUIRE_EXE=1` requires them): PE machine, `D3D12CreateDevice` + `D3D12SerializeRootSignature` from `d3d12.dll`, no direct `d3d12core`/`d3d11`/`d3d10` import (27 checks with both exes; `--mutate`: 15 mutants, each must fail) |
| `layer_registry_win` | `layer/tests/test_layer_registry.py` | ~1 s | `layer/windows/layer_registry.py` (registers the Vulkan layer on Windows; [packaging.md](packaging.md)) on a fake `winreg` and a fake file system, never a real registry: the dry run (the default) makes no registry or file call; `--apply` sets exactly the manifest-path values as `REG_DWORD 0` in `SOFTWARE\Khronos\Vulkan\ImplicitLayers` (64-bit) and `SOFTWARE\WOW6432Node\...` (32-bit), HKCU or HKLM, in the 64-bit registry view, and keeps other programs' values; a missing DLL, a relative or drive-relative `--dir` or a non-`.dll` name writes nothing (exit 2); `--apply` off Windows exits 3; uninstall removes only its own values and manifests, never a key; `show` only reads; manifests match the Linux one except format 1.2.1, `library_path` `.\VkLayer_open2gpu_afr.dll` and `library_arch`; from the syntax tree: every write is in `apply_plan`/`RealFiles`, and `main()` calls `apply_plan` only after `if not args.apply: ... return` (67 checks; `--mutate`: 25 mutants, each must fail) |
| `dxvk_titles_win_run` | `tools/dxvk-titles/test_win_run.py` | ~3 s | the Windows dry-run runner `win_run.py` ([dxvk-test-titles.md](dxvk-test-titles.md)) on fake exes (PE32, PE32+, ARM64, no MZ, no PE) and a fake DLL set: per API the right DLLs of the exe's bitness (d3d9; d3d10 = d3d10core + d3d11 + dxgi; d3d11 = d3d11 + dxgi), heaps off unless `--dxvk-config`, `O2G_SINGLE_GPU=1` and never `O2G_AFR`, native mode copies nothing; refused: anti-cheat markers and Steam libraries (exit 3), no `--dry-run`, a missing, unlisted or changed DLL, no `SHA256SUMS`, a backup of an earlier run (exit 2); a game's own DLL backed up first, an existing `dxvk.conf` reported; nothing created or changed (37 checks; `WIN_RUN_REAL_DLLS=<fork output>` adds 2 on a real DLL set; `--mutate`: 18 mutants, each must fail) |
| `afrtest_args_fuzz` | `tools/afrtest/test_args_fuzz.py` | ~5 s | 3,652 command lines exit 0 or 2 cleanly |
| `afrtest_report` | `tools/afrtest/test_report.py` | ~1 s | pass/fail/incomplete verdicts of `p1b_report.py pacer` (T2: a tick frame shown for 1 tick where 2 is the median is no runt); the pre-registered claims of `claim-pacer` and `claim-split` ([acceptance-criteria.md](acceptance-criteria.md)) on synthetic pairs: supported at every cost, one pair against (sign test p = 0.188), an invalid pair dropped and listed, a replacement used, never more than 2, repeats after the first 5 valid pairs never read, a guard rail failing, the opposite claim, a config mismatch; `--verdict` (one fail-closed verdict per folder: supported, not all supported, no verdict on missing or invalid pairs, stray or unknown run folders, two series, an empty or missing folder, broken frame logs; simulated 7, with `--allow-simulated` 8); the four definitions (a missing exit code, the strict configuration check, latency p99 from `frames-detail.csv` and never a summary, the display 1% low over ceil(1%)); amendment 2: the display rate is the pre-registered 165 Hz even when the first tick run is invalid, a missing or unreadable `guard.rc`, an app exit code 137 under a bench exit 0, hashing, warmup, ramp and transport pinned, a pair differing in any other config key, the split series' pinned pacer, a latency of 0 or below, a frame twice in a frame log, a run marked `GPU1_IN_VM` or with `gpu1_in_vm` anything but false, GPU1 polled by NVML or its `gpu1_interval_ms` missing, not the number 0, or `run-meta.json` missing or broken; a real run naming the transport `simulated`); amendment 3: a run folder with `guard.noise` (also empty) is INVALID-noise, dropped and replaced like any invalid run; the line `Runs excluded as NVIDIA flip-timeout noise (guard.noise, amendment 3): N (labels)` is always printed and counts both arms of every pair examined, not the pairs after the 5th valid one; every `--verdict` line ends with `INVALID-noise runs: N`; the FIFO display model; the sign test's values |
| `afrtest_report_mutants` | `tools/afrtest/report_mutants.py` | ~8 min | label `mutants`, skipped unless `O2G_MUTANTS=1`: 55 broken copies of `p1b_report.py`'s pre-registered rules and `--verdict`; `test_report.py` must fail on each |
| `d3d12run_vkd3d_info` | `tools/d3d12run/test_vkd3d_info.py` | ~2 s | D3D12 runs ([tools/d3d12run](../tools/d3d12run/README.md)): `vkd3d-env.sh` adds `no_descriptor_heap` to `VKD3D_CONFIG` in every arm, keeps other flags, never twice (split at `,` and `;` as VKD3D-Proton does; a longer or shorter flag name is not it), sets `VKD3D_DEBUG=info` unless set and the log file in the run folder; `vkd3d-info.sh` reads the descriptor path from made-up logs (heap, descriptor buffer, descriptor sets, unknown, a missing log, Windows line ends), the fork marker and hash of a DLL, Proton's version file; `--compare` accepts two arms on the same non-heap path with the flag, and refuses different paths, the heap path, a missing flag, an unknown path, an empty file; two arms end to end |
| `d3d12run_vkd3d_info_mutants` | `tools/d3d12run/test_vkd3d_info.py --mutants-only` | ~10 s | label `mutants`, skipped unless `O2G_MUTANTS=1`: 12 broken copies of `vkd3d-env.sh` and `vkd3d-info.sh`; the test must fail on each |
| `afrtest_docs` | `tools/afrtest/test_docs.py` | <1 s | the user docs are real: every `O2G_*` name is read by the code, every option and command line parses (`--print-config` of afrtest and `o2g_simrun`, no Vulkan driver), documented values and defaults, the app's `env` dry run, links and anchors, quoted figures are in their cited result file, the numbers and definitions of [acceptance-criteria.md](acceptance-criteria.md) are the constants `p1b_report.py` uses |
| `afrtest_single_report` | `tools/afrtest/test_single_report.py` | ~45 s | the single-GPU overhead report `single_report.py` (C0' correctness by frame hashes, noise gate N0 on the G3 runs and on the G5 A-runs, O1-O3 with the exact interval [d(2), d(9)] of 10 pairs, no random numbers; verdict scenes 12 and 24 ms, 6 ms only when its own N0 passes; the overall claim needs C0' and both verdict scenes PASS): median, p99 and 1% low on known answers, the decision order, a simulated series written by `run_single_gpu.sh` with fake testing-folder tools (`single_rehearsal.py`; refused, exit 7; exit 8 with `--allow-simulated`), its numbers against an independent recomputation, every validity rule broken once (layer-loaded proof, VM state at start and end, marks, guard rc, guard.pre.rc and guard.post.rc, exit code, run kind, desktop tag, one build per series, config, frame count, missing or extra runs, costs, a missing verdict scene), noisy G3 and noisy G5 A-runs giving INCONCLUSIVE, 6 ms as a verdict scene; C0': a differing hash, a missing hash, unequal frame counts, fewer than 200 common frames, a cost without C0' runs, invalid C0' runs, a VM running (allowed), a second pair (every pair counts), gaps and stray names; fail-closed inputs: exit codes in the app's and bench's summaries, stop marks (timeout or STOP file, a timeout in run-meta, a guard watch rc other than 0), INVALID lines in any guard file, duplicate frames-detail rows, an all-zero hash, C0' runs from another build than the timing runs, G5 runs out of ABBA order or without start times; several series (each judged, the worst result counts); runbook v8: the GPU1 tag (`gpu1_present`/`gpu1_state` missing, unknown, mixed in a timing or a C0' run: NO VERDICT for the whole series; two series with different tags are each judged and the claim lists both), the device pin (`device_pci` missing, GPU1's address, or not the one in `app/summary.json` `gpus[0].pci`), the claim naming the tag and the device; PREREG-SINGLE amendment v9 (the rule of PREREG-1 amendment 3): a G3, G5 or C0' run with `guard.noise` (also empty) is INVALID-noise (no replacement, so that cost gets no verdict and the claim is INCONCLUSIVE), the line `Runs excluded as NVIDIA flip-timeout noise (guard.noise, amendment v9): N (labels)` is always printed (labels `<cost>/<stage>/<run>`, with the series name when there are several) and the claim ends with `INVALID-noise runs: N`; the broken-copy cases run in parallel (`O2G_TEST_JOBS`, default up to 8) |
| `afrtest_single_report_mutants` | `tools/afrtest/test_single_report.py --mutants-only` | ~14 min | label `mutants`, skipped unless `O2G_MUTANTS=1`: 83 broken copies of `single_report.py`, `test_single_report.py` must fail on each (a copy stops at its first failed check). Last full result: 74/74 caught, 2026-12-08; the 9 amendment-v9 mutants 9/9 |
| `afrtest_single_runner` | `tools/afrtest/test_single_runner.py` | ~45 s | the single-GPU G3/C0'/G5 runner `run_single_gpu.sh` with the fake testing-folder tools and fake afrtest of `tools/afrtest/single_fakes/` (o2g_simrun underneath): dry run (prints, runs nothing), the idle flag checked first (`idle-flag.sh check`, refused: exit 2), slot then and released last, per run refusal, guard pre, afrtest, guard watch, guard post; ABBA; `OPEN2GPU_AFR=1` in arm B only; what each run folder records (guard.pre.rc, guard.post.rc); every guard call with `GUARD_NVML=0`; the `c0` stage (RUN_KIND=correctness, `--frames 300 --hash-every 1`, allowed while a VM runs, a VM starting mid-run does not invalidate it); refusals before anything starts (environment, sampling, `GUARD_NVML` other than 0, missing settings or tools, usage, an existing stage folder); GPU_STOP, a game (busy, exit 4), a held slot, GPU1_IN_VM, guard pre and post, a failing run, O2G_PRERUN (a failing one; an empty one refuses the timing stages g3, g5, both, exit 2, not c0); a run whose guard writes `guard.noise` (g3 and c0): noted, kept, and the series goes on (PREREG-SINGLE amendment v9); a game starting mid-run (one TERM from the watch), a timeout (one TERM), a run that ignores its TERM (left alone, slot kept), the idle gap (`TERM_WAIT_S=2` here; the runner's default is 30 s); runbook v8: the GPU1 mode from the markers (pair: `idle-flag.sh check-pair`, single: `check`), pair mode refused without `GPU1_TOUCH_OK` holding the line `boot_id=<this boot>` (missing, another boot, a longer line, an unreadable boot id; single mode needs none), run-meta's `gpu1_present`/`gpu1_state`/`device_pci`/`device_name`, a series folder with another tag refused, `guard.gpu_mode` missing, unknown or changed (also mid-series) stops it, a run on another device, the summary and the `device 0:` line disagreeing, or a run exiting 0 without a device stops it, `O2G_GPU0_PCI` (format; GPU1's address refused); a TERM or INT to the runner, or a TERM to its process group as `run-queue.sh` sends it: afrtest (its own session) gets exactly one TERM, a STOP file, exit 3, the slot released, or kept while afrtest ignores the TERM |
| `afrtest_single_runner_mutants` | `tools/afrtest/test_single_runner.py --mutants-only` | ~14 min | label `mutants`, skipped unless `O2G_MUTANTS=1`: 60 broken copies of `run_single_gpu.sh`, `test_single_runner.py` must fail on each (a copy stops at its first failed check). Last full result: 52/52 caught, 2026-12-08; the 3 amendment-3 mutants 3/3 |
| `afrtest_rehearsal` | `tools/afrtest/test_rehearsal.py` | ~30 s | the end-to-end rehearsal on simulated timings ([rehearsal.md](rehearsal.md)): every runner of `GPU-PLAN.md` (pacer, acceptance, split claim, submit trace, F5, AFR compare) with `o2g_simrun` through the real bench runner; every run marked simulated; `--fixed-start` against `tick` /2 alone and a ring of 2 (12 and 22.5 ms frames: rate kept, queue wait gone); every reader (bench table, every `p1b_report.py` mode, `frame_log_analysis.py`, the frame ring, the app's Runs list, Live reader and report export) reads the folders; every report refuses them (exit 7) or, with `--allow-simulated`, computes the rules and gives no verdict (exit 8); both claim series give 5 valid pairs at every cost (no pair dropped under amendment 2's pins); one simulated run refuses a whole tree; no `nvidia-smi` call; the idle-flag check stops every runner |
| `afrtest_frame_columns` | `tools/afrtest/test_frame_columns.py` | <1 s | frame CSV format: older columns keep their names and positions, `copy_ns` appended; the overlay model, the app's live tail and run summary, the bench reader and `csv.DictReader` read the new and the old format (docs/frame-feed.md) |
| `o2g_frame_ring_tests` | `core/tests/frame_ring_tests.cpp` | <1 s | live frame ring: order, wrap, slow reader, torn and half-written slots, writer restart both ways (renamed new file; in place, the Windows way) with the slot count going 32, 16, 64, a header being set up waited out, a restart in the middle of a batch dropped, invalid files, writer and reader threads at full speed, 100 restarts while a reader polls (both ways), frame log publishing (docs/frame-feed.md) |
| `framefeed_ring_py` | `tools/framefeed/test_frame_ring.py` | <1 s | the Python ring reader on rings the C++ writer made, a header being set up, a new generation in place, and the CSV fallback |
| `framefeed_ring_py_in_place` | the same, `--in-place` | <1 s | the same with the writer restarting in place |
| `o2g_submit_trace_tests` | `core/tests/submit_trace_tests.cpp` | <1 s | `--trace-submit`'s core: a fake queue (2:3 AFR submit path, a 2 ms stall at every 1,021st submission per device, a 1.5 ms stall at every 700th sync-fd export); the slow calls in the trace are exactly the injected ones, with frame, device and submission number; submission counts per device and queue; off = no clock read; capacity and dropped count; 4 threads at once; the CSV |
| `afrtest_submit_trace` | `tools/afrtest/test_submit_trace.py` | <1 s | the fake run's `submit-trace.csv` through `frame_log_analysis.py trace`: every stall named, gaps of 1,021, export stalls told apart; broken trace files |
| `o2g_split_property_tests` | `core/tests/split_property_tests.cpp` | <0.5 s | automatic split on simulated GPUs, 60 random seeds (section 7) |
| `afrtest_reader_fuzz` | `tools/afrtest/test_reader_fuzz.py --cases 120` | ~1.5 s | every frame-log reader on broken input (section 6) |
| `o2g_platform_tests` | `core/tests/platform_tests.cpp` | ~0.1 s | the platform layer (section 9): the pacer's wait on a fake clock (late, early and exact timers, spin window, passed deadlines, 1,000 random deadlines: never early), counter-to-ns conversion, Windows timer due times, the real clock and timer, shared file mappings, host memory for GPU imports (page rounding, alignment, zeroed, the lock held or explained) |
| `o2g_profile_tests` | `core/tests/profile_tests.cpp` | ~1 s | per-title profiles ([title-profiles.md](title-profiles.md)): the shared case files (8 valid, 62 hostile, each rejected at its JSON path), SHA-256 known answers, round trips, the step F log reader on lines from a real detection run, the entry builder's decisions and refusals, the SIMULATED rule on run folders, size and depth limits, 20,000 mutated files and every truncation |
| `o2g_profile_cli` | `core/tests/test_profile_cli.py` | ~1 s | the `o2g_profile` tool on fake run folders: build, merge, evidence check, edited or missing logs, three kinds of SIMULATED marker (exit 7, nothing written), `O2G_TITLE_PROFILES`, usage |
| `o2g_profile_mutants` | `core/tests/profile_mutants.py` | ~4 min | label `mutants`, skipped unless `O2G_MUTANTS=1`: 51 broken versions of the loader and builder; the profile tests must fail on each |
| `o2g_logical_owner_tests` | `core/tests/logical_owner_tests.cpp` | <0.5 s | logical owner mode's core bookkeeping ([logical-owner-mode.md](logical-owner-mode.md), `core/afr/logical_owners.h`): owners (warm-up, 1:1, 2:3, 3:2; logical calls run on GPU0 only, its frames render on GPU0), the stale-read rule against a two-GPU content model (400 random call streams: exactly the reads of an old copy, per call and GPU), logical and AFR bookkeeping of the same stream (200 streams: the same cross lines, summary, work and position lines and per-frame counts; only the markers differ), the TAA history case (1:1: 118 of 120 frames cross, 2:3: 95, one per owner change), work counters and the first cross position (lower median, nearest-rank p90), detection off and broadcast, and the lines read back by `parseDetectionLog`: a logical log is refused, the same stream in AFR mode builds an entry |
| `o2g_logical_owner_mutants` | `core/tests/logical_owner_mutants.py` | ~40 s | label `mutants`, skipped unless `O2G_MUTANTS=1`: 36 broken versions of `core/afr/logical_owners.cpp`; the logical owner tests must fail on each. Last full result: 36/36 caught, 2026-12-08 |
| `o2g_link_unit` | `core/link/tests/teardown_unit.cpp` | <1 s | the link's teardown order on a fake Vulkan driver (not linked to libvulkan) |
| `o2g_link_health_unit` | `core/link/tests/health_unit.cpp` | <0.1 s | link health and the stop rule on a fake `/sys` tree and a fake NVML library (`tests/fake_nvml.cpp`; never the system's NVML): AER and replay counters, the NVML read interval, call counts, the NVML loader; the link state from the port above the GPU (`readLinkAt`, `LinkReader`: the maximum once, at most one read a second, never the GPU's own `current_link_*`); `GpuMonitor`: no NVML (not even loaded) by default, refused intervals, NVML calls per GPU and per interval ([windows-link.md](windows-link.md)) |

With `O2G_FORK_SRC=<DXVK build checkout>` the docs test also checks the
DXVK build's own environment reads.

By hand: `build/afrtest/core/o2g_soak --minutes 600` (10 simulated hours,
~11 s), `build/afrtest/core/o2g_tick_study` (pacing study tables,
`docs/tick-pacing.md`), `build/afrtest/core/o2g_wait_jitter` (wake-up jitter of
the pacer's wait on this machine, section 9).

## Release check (one command)

`scripts/release-check.sh` clones a commit (default `HEAD`) into a fresh
temporary folder and, from that clean checkout, builds afrtest, runs ctest,
the app tests, the bench tests, the docs test and `prepush-scan.sh --history`,
checks the licence tags (`scripts/spdx-headers.py`: every code file says
`SPDX-License-Identifier`) and `patches/` (`scripts/check-patches.py`),
writes a source tarball with `git archive` (with a `COMMIT` file holding the
full hash, which the layer build reads when there is no `.git`, and without
the `export-ignore` paths of `.gitattributes`: CI workflows, git files, test
results, private notes), fails if `LICENSE`, `NOTICE`, `THIRD-PARTY.md`,
`README.md` or `COMMIT` is missing from it, writes `SHA256SUMS` next to it,
and searches the unpacked tarball for private strings (home paths, e-mail addresses, patent or legal wording,
the local user and host name, and every entry of the private scan blocklist
if there is one). It prints PASS, FAIL or SKIP for each step, keeps each
step's log under `<out>/logs/`, and exits 1 if any step failed. Every step is
CPU only; while `GPU_STOP` is set it still runs, and it would refuse only a
step that needs a GPU (there is none). Options: `--ref`, `--out`, `--steps`
(see `--help`). Its own tests, with planted leaks:
`python3 tools/ci/test_release_check.py`.

## Patch series of a fork

`scripts/export-fork-patches.sh --repo DIR --base COMMIT --out DIR` writes a
fork branch's own commits (base..head) as numbered `git format-patch` files,
with `series`, `BASE`, `README.txt` and `SHA256SUMS`. It refuses (exit 1,
nothing left behind) a merge in the range, a base that is not an ancestor, any
author or committer that is not a GitHub noreply address (so upstream history
is never exported), and a home path, e-mail address or private blocklist entry
in a commit message or an added line. Then it applies the series to a
temporary clone at base and requires exactly head's tree. Read-only on the
fork; `--upstream` and `--license` go into `README.txt`. Its tests, on
synthetic repositories: `python3 tools/ci/test_export_fork_patches.py`.

Published series live in `patches/<fork>/` (`patches/README.md`: the folder
convention, with the upstream `LICENSE` next to each series).
`scripts/check-patches.py` checks them: a known fork and its licence (DXVK
zlib, vkd3d-proton LGPL-2.1-or-later) in `README.txt` and `LICENSE`, no other
files, `SHA256SUMS`, `series` and `BASE` consistent, every patch a
zero-commit `format-patch` file by a GitHub noreply author, and no home path,
other e-mail address or blocklist entry in a patch header or added line. An
empty `patches/` passes; `release-check.sh` runs it. Its tests, on series
exported from a synthetic fork: `python3 tools/ci/test_check_patches.py`.

## App and bench tests in CI

`tools/ci/app-tests.sh` runs the app tests (`python3 -m test.run`) and the
bench tests with Qt offscreen, temporary home folders and the Vulkan loader
pointed at no driver; `PYTHON=<venv>/bin/python` picks the interpreter.
`.github/workflows/app-tests.yml` runs it on Ubuntu 24.04 with PySide6 6.12
from pip in a fresh venv, with the network cut off for the tests. With
`O2G_REQUIRE_QT=1` (the default in the script) a Qt library that cannot load
fails the run: without it, a missing `libEGL` or `libxkbcommon` would skip
every Qt test and still pass. Any skip other than the render build's source
(`O2G_FORK_SRC` not set) or `desktop-file-validate` fails it too.
`O2G_REQUIRE_QT=0` is for a machine without Qt.

The NVML policy tests of both tools ([nvml-policy.md](nvml-policy.md):
`test_bench.py` `NvmlPolicy`, `test_app.py` `TestGpuNvmlPolicy`) compile the
fake NVML library (`core/link/tests/fake_nvml.cpp`) with the system C++
compiler and load it through `$O2G_NVML_LIBRARY`; without a compiler they
skip, which fails `app-tests.sh` (no skip is allowed in the bench tests).

## Compilers and sanitizers

`tools/ci/cpu-matrix.sh [variant ...]` builds core + afrtest into
`build/matrix/<variant>` and the Vulkan layer into
`build/matrix/<variant>/layer`, and runs both ctests for each of: `gcc`, `clang` (Release,
`-Wall -Wextra`), `gcc-asan`, `clang-asan` (AddressSanitizer +
UndefinedBehaviorSanitizer, leaks checked, any report fails the test),
`gcc-tsan`, `clang-tsan` (ThreadSanitizer, run with address randomization off
for the process). The layer's loader test and the probe test
(`tools/layerprobe`) run only where bubblewrap is installed (otherwise ctest
reports them skipped) and not under TSan (the system loader is not
instrumented). The sanitizer variants also run
`o2g_tick_study` and a 120-minute `o2g_soak`. `gcc` and `clang` build with `_FORTIFY_SOURCE=2`, as
distribution compilers do by default, and also run the include check
(`tools/ci/include-check.sh [CXX] [BUILD_DIR]`): every source and every header
of core, afrtest and the layer compiled alone, and `tools/ci/include_lint.py`, which fails when a file uses a
standard name (`std::invalid_argument`, `uint64_t`, `std::move`, ...) without
including its standard header itself or through a project header. Relying on
one standard header to bring in another builds with one standard library and
fails with another (the CI runner's gcc 13 and clang 18). `.github/workflows/cpu-tests.yml`
runs the same script, one variant per job.

`tools/ci/win-cross-check.sh <llvm-mingw>/bin [wine]` cross-builds the core
parts without Vulkan, seven CPU test programs and two tools for Windows,
syntax-checks the Vulkan parts and afrtest, and, with a Wine binary, runs the
tests headless with graphics DLLs disabled, the Python ring reader on rings
the Windows writer made, and the wait jitter table
([portability.md](portability.md)).
`tools/ci/win-layer-check.sh <llvm-mingw>/bin` cross-builds the Vulkan layer
as `VkLayer_open2gpu_afr.dll` and checks the link: every symbol resolved, the
exports equal to `layer/src/exports.map` and `exports.def`, only system DLLs
imported (no Vulkan loader, no NVML), no warnings. Nothing loads the DLL.

Under a sanitizer the memory rules (soak, frame log) measure the live heap
from the sanitizer's allocator instead of RSS, because RSS there includes the
sanitizer's own growing memory (`core/tests/mem_probe.h`).

ThreadSanitizer checks the frame ring (writer and reader threads, restarts
both ways while a reader polls) and the submit trace's threads. afrtest's
submit thread and `KeepAlive` need a Vulkan device and do not run in these
tests.

## 1. Behaviour (`o2g_core_tests`)

| Module | Test | Covered |
|---|---|---|
| `vk/instance.h` (PCI address) | `testPci` | parse, print and order of PCI addresses; bad forms rejected |
| `afr/router.h` | `testRouter` | fixed split patterns (1:1, 2:3, 4:5), evenly spread; a bad split string rejected |
| `metrics/frame_log.h` | `testStats`, `testFrameLogMemory` | percentiles, lows, cv, runts against hand values; 3,000,000 frames streamed with flat memory (+0 KiB) |
| `metrics/dist.h` | `testDist` | exact mode equals sorting; histogram mode within one bin |
| `afr/pacer.h` (`ema`) | `testPacer` | even spacing from unequal GPUs, never before ready, bounded hold, in order, no throughput loss |
| `afr/split.h` | `testSplit` | automatic split follows a load change and back; no flips in steady load; snapped shares keep a short period |
| `afr/show_pacer.h` | `testPacerChoice` | default is `tick` and never creates the `ema` pacer; `ema` equals `FramePacer`; `off`; names, environment, `O2G_PACER_HZ` |
| `afr/tick_pacer.h` | `testPacerChoice` | first-frame grid and clock grid, one frame per tick |
| divisor, `frame_limits.h`, `latest_ready.h` | `testTickVariants` | `O2G_PACER_DIV` parse and period; unshown limit; start cadence (first start free, then one period after the previous actual start, early start refused, bad period and overflow) and its queue model (12 ms frames, 165 Hz / 2: same 82.5 fps, every interval one tick, p99 latency lower by more than 5 ms); latest-ready shows the newest ready frame, drops older ones, out-of-order ready |
| inputs rule | `testPacerFirewall`, `testTickVariantsFirewall` | release times identical under 3 GPU labelings and 3 per-GPU time sets fed to the split, for tick (both grids), off, divisor 1/2/3, unshown limit, latest-ready, start cadence |

## 2. Edge cases (`o2g_edge_tests`)

| Area | Cases |
|---|---|
| Split options | gpuCount 0; headroom 0 / >1 / NaN / inf; wrong share count; shares 0 / negative / NaN / inf; updateEvery 0; minSamples 0; minShare <0, >=0.5, NaN; maxStep, deadband, snapMargin out of range; window below minSamples |
| Split inputs | one GPU; bad GPU index; zero and negative costs (ignored); one GPU never reporting; costs 1 ns vs 10^12 ns vs INT64_MAX (shares stay finite and in bounds); 50 random rounds x 3,000 frames of mixed zero / negative / huge / normal costs, 2 or 3 GPUs, random snap and headroom; fixed 2:3 routes exactly 200:300; snapping with 3 GPUs and with period 1 |
| Dist | empty; NaN and +-inf dropped and counted (exact and histogram mode); +-1e300, zeros, tiny values; all-zero intervals; exact vs histogram on 200,000 values (p1..p99.9 and 1% low within 0.1%) |
| Frame stats | 0, 1, 2 frames; identical times; times going backwards; int64 extremes; a 1 h gap; FrameLog range, backwards record, close twice, unwritable path |
| Tick pieces | divisor: 13 bad strings, every divisor x 7 refresh rates; refresh 0 / <1 / >1000 / NaN / inf; tick pacer with negative times, ready before the phase, 1 h jumps, 400 days of uptime; latest-ready with empty ticks, far-future frames, skipped frame numbers, negative grid; unshown limit N = 1 and counter wrap |

Bugs these found (fixed in the same commit): `updateEvery = 0` divided by
zero; `minShare >= 0.5` was undefined behaviour in a clamp; NaN headroom and
infinite shares were accepted; a NaN frame time broke the sort in `Dist`; an
infinite refresh rate gave a 0 ns tick period.

## 3. Long run (`o2g_soak`)

Two simulated GPUs through the real split controller, pacer, unshown limit
(3) and frame log, with a desktop burst on the display GPU (+40% for 2 s)
every 30 s. Four runs: tick and ema, above refresh (about 180 fps of GPU work)
and below (about 120 fps). Rules per run: resident memory grows < 1 MiB after
minute 1; no frame lost or out of order; (tick) every show time on the grid;
no drift (second-half means of fps within 0.2% and of latency p50 within
0.5 ms of the first half; every minute's fps within 0.5%); the split moves at
most twice per burst (down and back) and every minute's average share is within
0.01.

600 simulated minutes (by hand): 3.6-5.9 M frames per run, memory +0 to
+808 KiB, 0 lost, 0 off the grid, fps half-means within 0.006%. The integer
tick period (6,060,606 ns) runs 6 us per 10 min (360 us per 10 h) behind an
ideal 165 Hz clock; on a real swapchain the display's vblank sets the tick.

## 4. afrtest command line

- `test_pacer_cli.sh`: 33 cases for `--pacer`, `--tick-hz`, `--tick-phase`,
  `--tick-div`, `--unshown`, `--latest-ready` and the `O2G_PACER*`
  environment, against the `--print-config` line.
- `test_args_fuzz.py`: every option alone with valid values (exit 0), invalid
  values (exit 2) and a missing value (exit 2); every pair of options; 3,000
  random command lines with garbage and stray words. All exit 0 or 2, no
  crash. Bugs it found (fixed): a missing value took the next option as the
  value (`--gpu --print-config`) and went on to device creation; hex
  `--tick-hz 0x40` was accepted; an empty or malformed `--split` was only
  checked after device creation; numbers with trailing text were accepted.
- The real command lines of the GPU runners (`run_pacer_compare.sh` all
  parts, `run_p1b_snap_accept.sh`, the burn load, the memory check) were
  checked with a stand-in bench runner that only runs `--print-config`.

## 5. Reports and runners

- `test_report.py`: `p1b_report.py pacer` on synthetic run folders: PASS on
  good data (exit 0), FAIL on one differing hash (C0), on a tick run off the
  grid (T1), on tick 5% slower than ema (T4) (exit 1), INCOMPLETE with a
  missing cost (exit 2); the advisory tick-rate line names refresh / N and says
  it is never applied.
- Runner dry runs with a stand-in bench and guard (by hand, see
  `tools/afrtest/GPU-PLAN.md`): every run guarded, the stop file and guard
  results end a series.

## 6. Frame-log readers on broken input (`afrtest_reader_fuzz`)

Inputs, made from a valid `frames.csv` and `frames-detail.csv`: cut at a
random byte, random binary, NUL bytes, invalid UTF-8, a 2 MB line with no
newline, a 100,000-digit number, NaN / inf / 40-digit / negative / float /
empty values in random cells, one timestamp for every frame, time running
backwards, header only, empty file, a column missing, CRLF, a byte-order mark,
5,000 columns, rows shorter or longer than the header, 1,000 blank lines; for
the reports also broken `summary.json` files (cut, NaN and inf, wrong types, a
list, binary, empty).

| Reader | Passes when |
|---|---|
| app overlay model (`FeedParser`, `OverlayModel`) and `FeedTail` (4 KiB and 4 MiB reads) | no exception; a partial line is never held past one read chunk |
| app live tail and run summary (`FramesTail`, `frame_summary`) | no exception |
| bench reader (`read_frames`) | no exception other than `ValueError` (its documented "not a frame log") |
| frame feed (`CsvTail`, `FrameFeed`, `RingReader` on a CSV) | no exception |
| `p1b_report.py`, all 6 modes | no traceback; exit 0, 1 or 2 (broken input = 2, "INCOMPLETE", naming the file) |
| `frame_log_analysis.py submits`, `late` and `trace` (`trace` on broken `submit-trace.csv` files) | no traceback (broken rows are skipped and counted; a missing column exits 2) |

`--cases N --seed S` for longer runs; 300 cases and seeds 1-4 at 200 cases
pass. Crashes this found (fixed in the same commit): a GPU index of 10^39 made
the overlay's share list allocate until out of memory; a row without
`frame` or `present_ns` reached the overlay model as `None`; `FeedTail` kept an
unbounded partial line; the bench reader leaked the csv module's field-size
error and inf overflow, and the bench runner would have lost a whole run's
results on an unreadable frame file (now a note in `run-meta.json`);
`p1b_report.py` gave tracebacks on cut or non-object JSON and missing fields;
`frame_log_analysis.py` on missing columns, empty or non-integer cells and
empty logs.

## 7. Split controller properties (`o2g_split_property_tests`)

A closed loop on simulated GPUs: the split controller routes each frame, the
frame runs for its GPU's current cost, the cost goes back to the controller,
and the tick pacer shows the frames in order. Per seed: random options
(headroom, window, update interval, step, dead band, minimum share 0.02-0.3,
continuous or snapped to 1/3 .. 1/12), 2 GPUs (every 5th seed 3), and a random
cost curve (1-40 ms per GPU, drift, noise, desktop bursts on the display GPU,
slowdowns and speed-ups x0.3-4, a GPU that stops reporting, a GPU at 20-200x
its cost).

| Invariant | Checked |
|---|---|
| shares finite, sum 1, each within [minShare, 1 - minShare] (snapped: an allowed share) | every frame |
| one update moves a share by at most maxStep (snapped: one allowed step) | every change |
| no GPU waits more than ceil(1 / minShare) + 1 frames for a frame (3 GPUs: ceil(2 / minShare)), also while silent or very slow | every frame |
| frames per GPU follow the shares (within 1% + 2 frames) | per run |
| steady load: shares settle near the ideal split and stop moving | 10 runs x 36,000 frames |
| GPU1 x3 slower, then GPU0 x2 slower: the share moves away from the slow GPU and back after | same runs |
| a GPU silent for 17,000 frames, or hung (1 s frames): shares valid, back after | 4 runs |
| no feedback into pacing: show times on the tick grid, in order, and equal to a replay of the same ready times with every frame labelled GPU 0 | every frame |
| `minShare x gpuCount <= 1` enforced; the floor holds with 3 and 4 GPUs | options |

`--seeds N --frames N --verbose` for longer runs; 3,000 seeds (60 million
frames) pass. Worst wait seen, as a multiple of 1 / minShare: 1.33 with 2 GPUs,
1.57 with 3. Found and fixed: with 3 or more GPUs the minimum share was not
held (clamp, then normalize, pushed a GPU below it); shares now fill from the
floor up, which gives the same result as before with 2 GPUs.

## 8. Not covered on the CPU

| Part | Why | Covered by |
|---|---|---|
| afrtest frame loop on GPUs (submit, copy, wait, hash), `--latest-ready` and `--unshown` at run time | needs GPUs | GPU plan sections 2 and 2b; core logic is in sections 1-2 above |
| `afr/cpu_transport.h`, `core/link` (`FrameLink`, paired allocation, keep-alive) | needs two Vulkan devices | `o2g_link_test` (two GPUs, not in ctest) |
| `vk/device.h`, `vk/resources.h` (including the GPU clock calibration to `monotonicNs()`) | need a Vulkan device | afrtest and link test runs |
| the platform layer on Windows itself | no Windows machine in the tests | Wine runs (section 9); not the same as Windows |
| the bench runner (`tools/bench`) | another builder's tool | its own tests |

## 9. Platform layer (`o2g_platform_tests`, `o2g_wait_jitter`)

`core/platform/` holds what differs between Linux and Windows outside the
link: the clock (`CLOCK_MONOTONIC`; `QueryPerformanceCounter`), the pacer's
wait (`clock_nanosleep`; a high-resolution waitable timer) and shared file
mappings (`mmap`; `CreateFileMapping`). The wait sleeps on the system timer
until `--spin-us` before the show time and busy-waits the rest.

| Test | What |
|---|---|
| fake clock | a clock whose timer wakes exactly, 1.2 ms late, 0.3 ms early, or late beyond the spin window; deadline inside the spin window; deadline passed; 1,000 deadlines at 165 Hz with a timer off by -0.4 to +0.9 ms. The wait never returns before its deadline and reports exactly how late it returned; with 1 ms spin it is never more than one clock step late |
| conversions | counter ticks to ns exact against 128-bit math up to 2^62 ticks at 3.6 MHz to 3 GHz; Windows timer due times rounded so the timer never fires early |
| real clock | 200,000 reads never go back; 20 waits of 2 ms never return early; on Windows a raw `QueryPerformanceCounter` value (the calibrated-timestamp domain) converts to the same clock |
| file mappings | create, two views of one file, grow while mapped, never shrink, replace by rename, missing and invalid files |

`o2g_wait_jitter [--hz 165] [--frames 2000] [--spin-us 0,200,1000]` prints how
late the wait returned, how far off the timer woke and the share of time spent
busy-waiting, per spin setting. It is a measurement of the machine it runs on;
`win-cross-check.sh` runs it under Wine (the numbers there are Wine on a Linux
CPU, not Windows).
