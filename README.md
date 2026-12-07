# Open2GPU

**Open multi-GPU rendering for games: one game, two graphics cards.**

Most games can only use one GPU. Most "dual GPU" tools today only put side jobs
(like frame generation) on the second card. Open2GPU aims to make a game's
actual rendering run on **both** cards, without SLI/NVLink bridges and without
the game supporting multi-GPU itself.

> **Status: early prototyping.** On a synthetic test scene, two GPUs reach up to about 1.65x one GPU (split 2:3, 12 ms of GPU work per frame, compared with the cleaner of the two cards; 1.47x at 3 ms per frame, where 1% lows get worse). These runs used the `ema` pacer; the default `tick` pacer has no GPU results yet ([docs/P1-RESULTS.md](docs/P1-RESULTS.md)). No game runs on both GPUs yet.

## How it works (plan)

- **Hook:** a modified [DXVK](https://github.com/doitsujin/dxvk) (Direct3D → Vulkan) so Direct3D 11 games can use two GPUs. Direct3D 12 and native Vulkan come later.
- **Split:** alternate-frame rendering (AFR) first: GPU 1 renders one frame, GPU 2 the next. Split-frame and offloading work are later ideas, not scheduled.
- **Link:** no bridge needed. Finished frames move between the cards over PCIe through shared system memory, then get shown on the display GPU with frame pacing.

## Roadmap

See [docs/ROADMAP.md](docs/ROADMAP.md).

## Target platforms

1. Linux (Vulkan, Proton/Wine), NVIDIA GPUs first.
2. Windows (later).
3. Other vendors and mixed GPUs later.

## Known limits

- On the test PC the second slot is PCIe Gen4 x4 (many desktop boards are similar), so only small amounts of data
  can cross between the cards each frame.
- Effects that reuse previous frames (TAA, DLSS/FSR upscalers) are hard for AFR.
- CPU-bound games won't get faster.
- AFR adds frames per second, not memory. Each GPU keeps its own copy of the game's data, so usable VRAM stays the size of one card (two 16 GB cards are not 32 GB). Pooling memory over the second slot is not practical: that link measured about 6 GB/s, far below a card's own memory speed. Splitting work by render pass is a later idea, not scheduled; it needs a feasibility study first.

## Warning

Frame pacing: Open2GPU uses a fixed-tick pacer by default. A second pacer (`ema`, smoother) is available as an explicit opt-in setting and is off by default; it may be covered by a third-party patent. A lawyer has not reviewed this. Use it at your own risk.

**Warning: games with anti-cheat.** Open2GPU replaces or wraps graphics libraries (a modified DXVK and, later, other layers). Some anti-cheat systems treat modified graphics DLLs or extra layers as tampering, and your account may be banned. Use it at your own risk. Open2GPU does not hide from, spoof or bypass anti-cheat, and it still loads in games that have it: the decision is yours. If a game's rules or its anti-cheat vendor say third-party graphics layers are not allowed, don't use it there.

Also:

- A game with anti-cheat may refuse to start or kick you, not only ban you.
- This applies to single-player games with an online part too.
- Open2GPU is not tested with any game that has anti-cheat, and no anti-cheat vendor has approved it.
- Vanguard, Ricochet and EA Javelin have no Linux support; on Linux, use Open2GPU only with games without anti-cheat.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) (build, tests, rules for changes) and
[docs/architecture.md](docs/architecture.md) (how the parts fit).

## License

[MIT](LICENSE). Parts based on DXVK keep DXVK's zlib license.

Not affiliated with NVIDIA, AMD or Khronos. SLI and NVLink are trademarks of NVIDIA Corporation.
