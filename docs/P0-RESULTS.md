# P0 results: two-GPU link test

Program: `tools/linktest` (headless Vulkan, no window or swapchain). Raw data: `docs/p0-results.json` (51 runs + 12 repeats).
Commands are in `tools/linktest/README.md`. Run date: 2026-12-05.

## Verdict: GO

A GPU1 → GPU0 frame path works with byte-exact data, and it carries far more than the target under load:

| Case (2560x1440, pipelined, under load) | Copies/s | GB/s | vs 82.5/s target |
|---|---|---|---|
| RGBA8, burn load on GPU0 | 394 | 5.82 | 4.8x |
| RGBA8, burn load on GPU1 | 389 | 5.74 | 4.7x |
| FP16, burn load on GPU0 | 184 | 5.43 | 2.2x |
| FP16, burn load on GPU1 | 210 | 6.18 | 2.5x |

Gate: "≥ ~4 GB/s or ≥ 82.5 copies/s with headroom, correct data, under load" is met with every working path.

Caveat that needs a design answer, not a STOP: GPU1's link drops to Gen2 for ~200 ms windows when GPU1 is only lightly busy. Copies in those windows take 8.1 ms instead of 2.06 ms (see "Link power management").

## Test machine

| | GPU0 (display) | GPU1 (second card) |
|---|---|---|
| Card | RTX 5070 Ti | RTX 5070 Ti |
| Slot / link | CPU, PCIe Gen5 x16 | chipset, PCIe Gen4 x4 max |
| Link before any Vulkan device is open | Gen5 x16 | **Gen1 x4** |
| Link during every copy run | Gen5 x16 | Gen4 x4 (Gen2 in some windows, see below) |
| Free VRAM at start | ~5.4–6.9 GB | ~2.2 GB |

Driver NVIDIA 620.85.02 (open kernel module), Vulkan 1.4.357, Linux 7.3. Both cards: copy-engine queue family (transfer only), 64-bit timestamps, calibrated timestamps, host-pointer alignment 4 KiB, different deviceUUID, same driverUUID.

Background load: an LLM server holds VRAM on both cards (not stopped). GPU0 also drives the desktop: it was **70–98 % busy from other apps during all runs**, so GPU0 numbers are with a busy GPU0, not an idle one. Each test used < 200 MB VRAM per GPU.

## M2: import matrix (fresh process per case, 16 MiB, byte-for-byte)

| Path | GPU1 → GPU0 | GPU0 → GPU1 | Same-GPU control | Notes |
|---|---|---|---|---|
| Host pointer: one mmap imported into BOTH GPUs (VK_EXT_external_memory_host) | **PASS** | **PASS** | – | Memory type HOST_VISIBLE + HOST_COHERENT on both. Checked GPU1 write → CPU and GPU0, GPU0 write → CPU, CPU write → both GPUs. |
| dma-buf, system memory | **PASS** | **PASS** | PASS | Importer gets HOST_CACHED + COHERENT. Exporter rewrite also seen (live sharing). |
| opaque fd, system memory | **PASS** | **PASS** | PASS | Works, but the Vulkan spec only guarantees opaque fds between devices with the same deviceUUID (ours differ). |
| dma-buf, VRAM | FAIL: `VK_ERROR_INVALID_EXTERNAL_HANDLE` (importer memoryTypeBits = 0) | FAIL (same) | PASS | Clean refusal. |
| opaque fd, VRAM | **FAIL: import returns VK_SUCCESS but 100 % of words are wrong** | FAIL (same) | PASS | Dangerous: silent wrong data. Never cross-import VRAM. We only read from it, never wrote. |

Refused host import (old 610.57.04 bug), re-tested on 620.85.02. A read-only mapping is refused with `VK_ERROR_OUT_OF_DEVICE_MEMORY`. **After that, every allocation on that same VkDevice fails**: 64 MiB VRAM and 4 MiB host import both return OUT_OF_DEVICE_MEMORY, and the normal host-pointer case also fails. The other GPU's device is not affected. A new VkInstance + VkDevice in the same process recovers. A new device in the same instance was not tested.

After every other case, both GPUs still allocated 64 MiB VRAM and a fresh 4 MiB host import.

## M3: bandwidth with no extra test load (pipelined = 3 slots in flight)

GPU1: a compute "render" writes a per-frame pattern into its image, then the copy engine copies image → shared host buffer. CPU waits for that, then the GPU0 copy engine copies host buffer → GPU0 image. Every 32nd frame (and the first) is read back from GPU0 and checked pixel by pixel. All runs: **0 bad frames**. Times in ms: p50 / p95 / max.

| Case | Copies/s | GB/s | GPU1 copy-out | GPU0 copy-in | Copy end-to-end | CPU (% of 1 core) |
|---|---|---|---|---|---|---|
| RGBA8 pipelined, max rate | 421 | 6.21 | 2.06 / 2.14 / 2.42 | 0.48 / 0.61 | 2.66 / 2.93 / 47.0* | 25 |
| RGBA8 serial, max rate | 323 | 4.76 | 2.06 / 2.07 / 2.43 | 0.49 / 0.61 | 2.60 / 2.79 / 3.70 | 17 |
| RGBA8 pipelined @ 82.5/s | 82.5 ✓ | 1.22 | 2.06 / 2.08 / 2.38 | 0.62 / 0.75 | 2.99 / 3.93 / 5.36 | 11 |
| RGBA8 serial @ 82.5/s | 82.5 ✓ | 1.22 | 2.06 / 2.08 / 2.10 | 0.63 / 0.71 | 2.87 / 3.77 / 5.31 | 9 |
| FP16 pipelined, max rate | 180 | 5.30 | 4.57 / 4.86 / 5.68 | 1.50 / 2.45 | 6.32 / 7.85 / 17.7 | 32 |
| FP16 serial, max rate | 145 | 4.26 | 4.13 / 4.15 / 4.19 | 1.33 / 1.63 | 5.57 / 6.27 / 7.87 | 20 |
| FP16 pipelined @ 82.5/s | 82.5 ✓ | 2.43 | 4.13 / 4.55 / 4.68 | 1.35 / 2.32 | 5.74 / 7.26 / 8.20 | 17 |
| FP16 serial @ 82.5/s | 82.5 ✓ | 2.43 | 4.13 / 4.15 / 4.17 | 1.34 / 2.39 | 5.59 / 6.96 / 8.04 | 15 |
| RGBA8 via CPU memcpy (no import), max | 325 | 4.80 | 2.35 | 0.84 | 7.32 / 9.41 / 12.7 | **109** |
| RGBA8 via CPU memcpy @ 82.5/s | 82.5 ✓ | 1.22 | 2.06 | 0.67 | 5.04 / 6.08 / 8.28 | 28 |

\* one outlier frame. Frame sizes: RGBA8 14.75 MB, FP16 29.5 MB. GB/s = 10^9 B/s.

- GPU1 copy-out per copy = **7.15 GB/s, 91 % of Gen4 x4's 7.88 GB/s**. The x4 link is the bottleneck. GPU0 copy-in is ~30 GB/s.
- Not measured here: host memory → GPU1 (copy-in on GPU1, the x4 link's other direction). The tool for it is `linktest copyin` with its guarded `tools/linktest/run-copyin.sh` (`docs/p5-gpu1-frame-content.md` section 12); built and tested without a GPU, not run.
- Repeats (3x each, separate processes) are tight: RGBA8 max 423 / 427 / 431 copies/s (6.24–6.36 GB/s). FP16 max 207 / 209 / 210 copies/s (6.11–6.20 GB/s). The lower FP16 matrix value (180) came while GPU0 was 98 % busy from other apps.
- Pipelining adds ~30 % throughput over serial, but at 82.5/s both reach the target with the same latency.
- The memcpy fallback works, but it costs a full CPU core at high rates and ~2 ms more latency. Use it only if imports are unavailable.

## M4: under load

A compute burn shader (~2 ms dispatches, 100 % util) runs on one GPU's second graphics queue while the copies run. "Load slowdown" = burn dispatches/s during the copy vs. alone.

| Case | Copies/s | GB/s | GPU1 copy-out p50/p95 | End-to-end p50/p95 | Load slowdown |
|---|---|---|---|---|---|
| RGBA8 max, load on GPU0 | 394 | 5.82 | 2.23 / 2.31 | 3.13 / 3.46 | 4.3 % |
| RGBA8 max, load on GPU1 | 389 | 5.74 | 2.22 / 2.30 | 3.12 / 3.82 | 15.6 % |
| RGBA8 @ 82.5, load on GPU0 | 82.5 ✓ | 1.22 | 2.06 / **8.10** | 2.89 / 8.82 | ~0 % |
| RGBA8 @ 82.5, load on GPU1 | 82.5 ✓ | 1.22 | 2.06 / 2.07 | 2.68 / 2.91 | 1.8 % |
| FP16 max, load on GPU0 | 184 | 5.43 | 4.48 / 4.63 | 6.10 / 6.47 | 4.3 % |
| FP16 max, load on GPU1 | 210 | 6.18 | 4.14 / 4.29 | 5.31 / 5.63 | 9.1 % |
| FP16 @ 82.5, load on GPU0 | 82.5 ✓ | 2.43 | 4.13 / 4.53 | 5.60 / 6.20 | 2.4 % |
| FP16 @ 82.5, load on GPU1 | 82.5 ✓ | 2.43 | 4.12 / 4.14 | 5.23 / 5.52 | 2.0 % |

- Copies barely slow under load: they run on the copy engines, not the graphics queue.
- At the real target rate (82.5/s) the load slows by only ~2 %. The 15.6 % at max rate on GPU1 includes our "render" stand-in shader, which shares GPU1 with the burn.
- PCIe during all copy runs: GPU0 Gen5 x16, GPU1 Gen4 x4 (sysfs, ~180 ms samples + a read at every submit). NVML PCIe counters agree: GPU1 TX ≈ 7.05 GB/s at max rate and ≈ 1.46 GB/s at 82.5/s (RGBA8, includes protocol overhead), GPU0 RX ≈ 8.1 / 1.8 GB/s.

### Link power management (the one real problem)

Per-frame log (link generation read at each submit, `--copy-csv`):

| Run (RGBA8 @ 82.5/s) | Frames at Gen2 | GPU1 copy at Gen2 | GPU1 copy at Gen4 |
|---|---|---|---|
| 4 s, no load | 0 / 330 | – | 2.06 ms |
| 4 s, load on GPU0 (+1.5 s warm-up) | 16 / 330 | 8.10 ms | 2.06 ms |
| 10 s, no load | **50 / 825 (6 %)** | 8.10 ms | 2.06 ms |
| 10 s, load on GPU1 | **0 / 825** | – | 2.06 ms |

When GPU1 does only copies (~17 % busy), its driver drops the link to Gen2 for ~200 ms windows, about every 2.3 s after ~4 s. 8.1 ms equals exactly 14.75 MB at Gen2 x4. With GPU1 busy it stays at Gen4. In AFR, GPU1 renders every other frame, so it should stay busy, but light scenes or menus could trigger the drop. At 82.5 copies/s RGBA8 still fits the 12.1 ms per-GPU budget (8.1 ms). FP16 at Gen2 (~16 ms) would not. Mitigations, not tested: keep GPU1 lightly busy; NVIDIA "prefer maximum performance" power mode (a driver setting, so it needs the owner's OK). P1 should log this with real AFR load.

## M5 (i): cross-GPU sync cost

How GPU0 learns that GPU1's copy finished. 290 handoffs each (after 10 warm-up), tiny copies, times from calibrated GPU timestamps mapped to CLOCK_MONOTONIC (calibration error ≤ 3 µs).

| Method | GPU1 done → GPU0 starts, p50 / p95 / max | Works? |
|---|---|---|
| CPU waits fence, then submits GPU0 | 23 / 38 / 373 µs | PASS |
| CPU waits timeline semaphore, then submits | 24 / 35 / 309 µs | PASS |
| CPU spin-polls timeline value | 2 / 32 / 687 µs | PASS (uses a full core) |
| **sync_fd** exported from GPU1, imported (temporary) into GPU0. GPU0 waits by itself, no CPU in the loop | 29 / 48 / 259 µs | **PASS** |
| opaque-fd timeline semaphore shared by both GPUs | 7 / 464 / 1050 µs | PASS (outside the spec's same-UUID guarantee) |

Proof that GPU0 really waits: GPU1 work made 10.1 ms long, 50 handoffs.

| Method | GPU0 started before GPU1 finished | Handoff p50 |
|---|---|---|
| no wait (negative control) | 50 / 50 (starts 10.1 ms early) | −10.12 ms |
| CPU timeline | 0 / 50 | 57 µs |
| sync_fd | 0 / 50 | 41 µs |
| opaque timeline | 0 / 50 | 12 µs |

Sync cost is ~0.02–0.06 ms per frame, which doesn't matter next to a 2–4 ms copy.

## M5 (ii): same device address on both GPUs (buffer device address capture/replay)

| Case | Result |
|---|---|
| 8 buffers (64 KiB–16 MiB) created on GPU1 with CAPTURE_REPLAY, replayed on GPU0 with the captured opaque addresses | **8 / 8 identical addresses, PASS** |
| Shader proof: on each GPU, a shader reads 16384 words through the SAME numeric address | each GPU reads its own data, 0 bad on both: **PASS** |
| Control: capture, free, replay on the same GPU | PASS |
| Same as row 1, but GPU0 first holds 16 normal 4 MiB address buffers | **0 / 8: `VK_ERROR_OUT_OF_DEVICE_MEMORY`** (address range taken) |

So mirrored buffers can share one GPU address. Every address-visible allocation must be made in lockstep on both GPUs with capture/replay (or from a reserved range), not mixed with ordinary allocations. This matters for DX12/bindless later.

## M5 (iii): coherency of the shared host buffer

The imported host memory is HOST_VISIBLE + HOST_COHERENT on both GPUs. 200 rounds × 8 MiB, no vkFlush/vkInvalidate calls (GPU barriers to the HOST stage kept, as the spec requires):

| Direction | Bad words |
|---|---|
| GPU1 writes → CPU reads the pointer directly | 0 |
| GPU1 writes → GPU0 reads | 0 |
| CPU plain stores → GPU0 reads | 0 |

## What this means for the design

1. **Frame path**: one pinned host buffer, our own 4 KiB-aligned anonymous mmap, imported into both GPUs. GPU1 copy engine writes the frame into it, GPU0 copy engine reads it, 2–3 slots pipelined. This path is legal under the Vulkan spec. dma-buf of system memory is a spec-legal second option.
2. **Never** cross-import VRAM (opaque fd returns success with garbage). **Never** import a pointer that could be refused: it breaks that VkDevice. Probe unknown pointers in a throwaway device or process.
3. **Sync**: sync_fd semaphores (GPU waits, no CPU), or a CPU timeline wait as fallback. Both cost ~25–60 µs.
4. **Latency**: copy end-to-end adds ~2.7–3.0 ms (RGBA8) or ~5.2–5.7 ms (FP16) to each GPU1 frame.
5. **Budget**: at 82.5 copies/s the final frame uses 1.22 GB/s (RGBA8) or 2.43 GB/s (FP16) of GPU1's ~7 GB/s. That leaves ~4.5–5.8 GB/s for anything else, such as one FP16 history buffer, but not G-buffers.
6. **GPU1 link power management** must be handled (see above).

## Not checked

- Images shared directly across GPUs. Only buffers are shared; images are copied to and from them.
- Present/swapchain on GPU0 (P0 is headless).
- Long soak (minutes, 100k frames), GPU hang/Xid behaviour, several processes at once.
- Windows, other GPU vendors, drivers other than 620.85.02.
- Where the wrong data in the opaque-fd VRAM import comes from (we only read it).
- Other ways a host import can be refused (misaligned, file-backed). Recovery with a new VkDevice in the same VkInstance.
- Whether the LLM server was computing during runs (its VRAM was resident). GPU0 was 70–98 % busy from desktop apps, so numbers for an idle GPU0 may be slightly better.
- NVML PCIe counters are ~20 ms windows sampled every ~180 ms, so they are approximate. Link gen is also read per frame.
- mlock of the shared buffer failed (8 MiB memlock limit). It isn't needed: the driver pins the pages on import.
- CPU % covers this process only.
