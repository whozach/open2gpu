# Paired allocations and memlock (P1 / L3)

Code: `core/link/paired_alloc.h`. Test: `o2g_link_test paired` and
`o2g_link_test memlock`. These run on their own raw VkDevices, a fresh pair per
case, the way DXVK would use the allocator.
Machine: two RTX 5070 Ti, driver 620.85.02.

## 1. Same device address on both GPUs: `allocatePairedChunk()`

How it works:
1. Allocate one memory block on the leader GPU with
   `DEVICE_ADDRESS | DEVICE_ADDRESS_CAPTURE_REPLAY`.
2. Read its opaque capture address.
3. Allocate the same size on the follower GPU with that capture address
   (replay).
4. Bind a whole-chunk buffer on each side and check that both device
   addresses are equal. If they differ, both sides are freed and the call
   fails.

The caller then binds its buffers at the same offsets on both GPUs.

The API takes `PairDeviceFns`, which is a `VkDevice` plus function pointers.
Fill it from any loader (DXVK's `vk::DeviceFn`), or use
`PairDeviceFns::load(phys, dev, vkGetDeviceProcAddr)` or
`pairDeviceFns(core::Device&)`.

Both devices need `bufferDeviceAddress` and
`bufferDeviceAddressCaptureReplay` enabled. `core::Device` does not enable the
second one yet; the test makes its own devices.

| Case | Result |
|---|---|
| A: 6 chunks (1-256 MiB), GPU1 leads, GPU0 replays. 8 buffers per chunk at offsets 0 / 256 B / half / end, with and without the capture/replay buffer flag | 6/6 paired, **48/48 buffer addresses equal** on both GPUs (= chunk address + offset) |
| F: same, GPU0 leads | 6/6, 48/48 |
| C: GPU0 first holds 16 × 4 MiB plain memory + 8 images (1024², RGBA8) | 6/6, 48/48 |
| D: GPU0 holds 16 × 4 MiB plain **device-address** memory (no capture/replay flag), plus one more 16 MiB before each pair | 6/6, 48/48 |
| E: churn, 60 random alloc/free steps, 1-64 MiB, up to 8 live pairs | 30/30 allocations paired |
| G: GPU0 holds 16 × 4 MiB of its **own capture/replay** memory (not replayed from GPU1). This is P0's failing case | 0/6: `VK_ERROR_OUT_OF_DEVICE_MEMORY` on the replay |
| G, plain 4 MiB allocation on GPU0 before the replays | OK |
| G, plain 4 MiB allocation on GPU0 **after** the failed replays (twice) | **OOM, both times**: the device can't allocate at all |
| G, after freeing GPU0's own capture/replay memory | plain allocation OK, 6/6 pairs, 48/48 |

The P0 result is now sharper. P0 said every address-visible allocation must be
paired. In fact, only **capture/replay** allocations conflict. Plain
device-address allocations on the follower do not.

A failed replay is dangerous. While the conflicting allocations live, **every**
later allocation on that VkDevice fails. Freeing them recovers the device.
Rules for DXVK (the DXVK builder):

- Make every allocation that needs the same address on both GPUs a
  `PairedChunk`, sub-allocated by DXVK's own allocator.
- Never make a capture/replay allocation on one GPU only.
- Ordinary allocations need no pairing: images, plain buffers, and buffers
  whose address only one GPU uses.
- Do not mix in other capture/replay users on the follower (for example a
  capture tool layer).

## 2. Host memory in both GPUs: `PairedHostHeap`

How it works:
- One anonymous read-write mmap of our own (never a pointer we don't own:
  a refused import breaks the device, P0).
- It is imported into both devices as one VkDeviceMemory each.
- It is sub-allocated first-fit, thread-safe, and freed blocks merge back
  together.
- Blocks have the same offset on both devices and one CPU pointer. The memory
  type is HOST_VISIBLE + HOST_COHERENT on both (type 2 here).
- Buffers bound to it need `VkExternalMemoryBufferCreateInfo{HOST_ALLOCATION}`.

Test: a 64 MiB heap with 3 blocks (3 MiB+17 B twice, 8 MiB at 64 KiB alignment).
GPU1 fills block A. GPU0 copies A → B. The CPU checks B: **0 bad words of
786,436**. After freeing, one block of the whole 64 MiB fits again, so the
free list merged correctly.

## 3. memlock (`ulimit -l` = 8 MiB, soft and hard)

| Pinned host import into BOTH GPUs | Result | Import time (both) | VmPin / VmLck |
|---|---|---|---|
| control: `mlock()` 64 MiB | **fails** ("Cannot allocate memory") | — | — |
| 16 MiB | OK, GPU1 write → GPU0 copy → CPU check of the last MiB: 0 bad | 2.2 ms | 0 kB / 0 kB |
| 64 MiB | OK, 0 bad | 7.0 ms | 0 / 0 |
| 256 MiB | OK, 0 bad | 29 ms | 0 / 0 |
| 1 GiB | OK, 0 bad | 125 ms | 0 / 0 |
| 4 GiB | OK, 0 bad | 492 ms | 0 / 0 |

The NVIDIA host-pointer import does **not** count against RLIMIT_MEMLOCK,
and it does not show up in VmPin, VmLck or `Mlocked` either. The 8 MiB limit
does not restrict the ring or DXVK's pools. 4 GiB was the largest size tried.
The real limit is RAM: pinned pages cannot be swapped.

Import cost is about 0.12 ms per MiB for both GPUs, so a 3-slot 4K FP16 ring
(~200 MB) takes ~25 ms. Do it at startup, not per frame.

## 4. Long run and leak check (L3d, 2026-12-06)

`o2g_link_test soak-ext --seconds=120 --paired-gib=3 --cycles=20`
(core/link/tests/soak_test.cpp). It uses two plain VkDevices on a GPU pair
with no games or other tests; GPU0 carried 86-91 % desktop load.

Steps:
1. Paired 256 MiB chunks on both GPUs (GPU1 leads) up to 3 GiB, then free.
2. A 1 GiB `PairedHostHeap` live, then freed.
3. A 120 s FrameLink stream (2560x1440 RGBA8, 82.5 frames/s) with KeepAlive.
4. 20 create/destroy cycles of FrameLink + KeepAlive + link images + 6 sends
   + a 256 MiB host heap + 4 x 64 MiB paired chunks.

Memory is VK_EXT_memory_budget heap usage of this process, plus
/proc/self/status and the mapping count.

| | Run 1 | Run 2 |
|---|---|---|
| Paired chunks at the same address | 12 / 12 | 12 / 12 |
| VRAM at paired peak, GPU0 / GPU1 | 3130 / 3075 MiB | 3130 / 3075 MiB |
| VRAM after free vs start | 0 / 0 MiB | 0 / 0 MiB |
| RSS with 1 GiB host heap live → freed | 268 → 1292 → 268 MiB | 268 → 1292 → 268 MiB |
| Stream frames, bad pixels (1238 checked) | 9858, 0 | 9859, 0 |
| Slow copies (> 3.16 ms) / low link gen | **2** / 0 | 0 / 0 |
| GPU1 copy p50 / p95 / max | 2.06 / 2.50 / 3.56 ms | 2.06 / 2.50 / 3.16 ms |
| End-to-end p50 / p95 | 2.67 / 3.15 ms | 2.64 / 3.16 ms |
| Cycles 20 vs cycle 1: VRAM, RSS | 0 MiB, 0 MiB | 0 MiB, 0 MiB |
| RSS end vs start | +25.8 MiB | +25.6 MiB |
| Result | FAIL (2 slow copies) | PASS |

- **No leak found.** VRAM returns exactly to the start value. 20 cycles add
  nothing. The +26 MiB RSS appears once, during the first stream (driver
  first use: threads, command pools), and does not grow after.
- **Run 1 had 2 slow GPU1 copies** of 9858 (3.2-3.56 ms against a 3.16 ms
  threshold) with the link at full speed. The cause was not found; run 2 had
  none.
- **Pinned host memory cannot be measured with VmPin/VmLck.** Both stay 0,
  because the driver's host-pointer import does not show there. RSS and the
  host heap's own accounting are used instead.
- Kernel log: no Xid, no uncorrectable AER, no other driver lines. One
  correctable AER (RxErr) on GPU1's root port came 0.5 s after run 2's
  process exited. It was only logged, since the rule stops runs at more than
  10 per hour.

## Not checked

- **Pinned pages as the driver sees them** (no per-process counter found).
- **The cause of run 1's two slow copies.**
- **Shader reads through the paired addresses.** Not repeated here; P0 M5
  proved it, with 0 bad words on both GPUs.
- **Images in paired chunks.** Images have no device address, so they don't
  need pairing.
- **Sparse / VA-reserve paths.**
- **Other drivers and Windows.**
- **Imports larger than 4 GiB.**
- **Which free brings back a device after a failed replay.** Freeing the
  conflicting allocations works; freeing other allocations was not tried.
- **Using it with `core::Device`.** That needs a
  `bufferDeviceAddressCaptureReplay` option there (the core builder's code). The host heap
  already works with `pairDeviceFns(core::Device&)`.

Raw output: `build/l3/paired.json`, `build/l3/memlock.json` (not committed).
