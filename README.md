# Open2GPU

**Open multi-GPU rendering for games: one game, two graphics cards.**

Most games can only use one GPU. Today's "dual GPU" tools only put side jobs
(like frame generation) on the second card. Open2GPU aims to make a game's
actual rendering run on **both** cards, without SLI/NVLink bridges and without
the game supporting multi-GPU itself.

> **Status: early prototyping.** On a synthetic test scene, two GPUs reach 1.65x one GPU with even frame pacing ([docs/P1-RESULTS.md](docs/P1-RESULTS.md)). No game runs on both GPUs yet.

## How it works (plan)

- **Hook:** a modified [DXVK](https://github.com/doitsujin/dxvk) (Direct3D → Vulkan) so Direct3D 11 games can use two GPUs. Direct3D 12 and native Vulkan come later.
- **Split:** alternate-frame rendering (AFR) first: GPU 1 renders one frame, GPU 2 the next. Split-frame and offloading work come later.
- **Link:** no bridge needed. Finished frames move between the cards over PCIe through shared system memory, then get shown on the display GPU with even frame pacing.

## Roadmap

See [docs/ROADMAP.md](docs/ROADMAP.md).

## Target platforms

1. Linux (Vulkan, Proton/Wine), NVIDIA GPUs first.
2. Windows.
3. Other vendors and mixed GPUs later.

## Known limits

- Second slots on most desktop boards are PCIe x4, so only small amounts of data
  can cross between the cards each frame.
- Effects that reuse previous frames (TAA, DLSS/FSR upscalers) are hard for AFR.
- CPU-bound games won't get faster.
- AFR adds frames per second, not memory. Each GPU keeps its own copy of the game's data, so usable VRAM stays the size of one card (two 16 GB cards are not 32 GB). Pooling memory over the second slot is not practical: that link is about 6 GB/s, local VRAM about 900 GB/s. Splitting work by render pass is a later idea, not planned yet.

## Warning

Frame pacing: Open2GPU uses a fixed-tick pacer by default. A second pacer (`ema`, smoother) is available as an explicit opt-in setting and is off by default; it may be covered by a third-party patent. A lawyer has not reviewed this. Use it at your own risk.

**Warning: games with anti-cheat.** Open2GPU replaces or wraps graphics libraries (a modified DXVK and, later, other layers). Some anti-cheat systems treat modified graphics DLLs or extra layers as tampering, and your account may be banned. Use it at your own risk. Open2GPU does not hide from, spoof or bypass anti-cheat, and it still loads in games that have it: the decision is yours. If a game's rules or its anti-cheat vendor say third-party graphics layers are not allowed, don't use it there.

## License

[MIT](LICENSE). Parts based on DXVK keep DXVK's zlib license.

Not affiliated with NVIDIA, AMD or Khronos. SLI and NVLink are trademarks of NVIDIA Corporation.
