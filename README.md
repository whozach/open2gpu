# Open2GPU

**Open multi-GPU rendering for games: one game, two graphics cards.**

Most games can only use one GPU. Most "dual GPU" tools today only put side jobs
(like frame generation) on the second card. Open2GPU aims to make a game's
actual rendering run on **both** cards, without SLI/NVLink bridges and without
the game supporting multi-GPU itself.

> **Status: early prototyping.** On a synthetic test scene, two GPUs reach up to about 1.65x one GPU (split 2:3, 12 ms of GPU work per frame, compared with the cleaner of the two cards; 1.37-1.47x at 3 ms per frame and no gain at 1.5 ms, where 1% lows get worse). All two-GPU numbers were measured with the opt-in `ema` pacer; the default `tick` pacer has no two-GPU measurement yet ([docs/P1-RESULTS.md](docs/P1-RESULTS.md)). They come from one test machine and have not been repeated on another. No game runs on both GPUs yet.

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

**Warning: games with anti-cheat.** Open2GPU replaces or wraps graphics libraries (a modified DXVK and, later, other layers). Anti-cheat systems may treat modified graphics DLLs or extra Vulkan layers as tampering. The game may refuse to start, remove you from a match, or your account may be banned. This also applies to single-player games that have an online or multiplayer part. Open2GPU does not hide from, spoof or bypass anti-cheat. The desktop app refuses to launch a game when it finds known anti-cheat files next to it, and has no switch to turn that off; it goes by file and folder names, so it can miss one, and a game that is not refused is not known to be safe. The libraries themselves do not check: if you copy them into a game by hand, nothing stops them from loading, and the risk is yours. We have not tested Open2GPU on any game with anti-cheat, and no anti-cheat vendor or game publisher has approved it. If a game's rules or its anti-cheat vendor say third-party graphics layers are not allowed, don't use it there; check the game's terms first. On Linux, use Open2GPU only with games that have no anti-cheat: some anti-cheat systems (for example Vanguard, Ricochet and EA Javelin) do not support Linux or Proton at all, and others (Easy Anti-Cheat, BattlEye) work in Proton only when the game's developer has turned that on. Use it at your own risk.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) (build, tests, rules for changes) and
[docs/architecture.md](docs/architecture.md) (how the parts fit).

## License

[MIT](LICENSE) for the Open2GPU code in this repository. The forks keep their upstream licenses: DXVK zlib,
vkd3d-proton LGPL-2.1-or-later; see each fork's `LICENSE`. Patches of fork files (`patches/`) are under the
license of the files they change. Third-party software and its licenses: [THIRD-PARTY.md](THIRD-PARTY.md).

Not affiliated with NVIDIA, AMD, Khronos, Valve or Microsoft; product names belong to their owners. SLI and
NVLink are trademarks of NVIDIA Corporation.
