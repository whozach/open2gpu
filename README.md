# Open2GPU

**Open multi-GPU rendering for games: one game, two graphics cards.**

Most games can only use one GPU. Most "dual GPU" tools today only put side jobs
(like frame generation) on the second card. Open2GPU aims to make a game's
actual rendering run on **both** cards, without SLI/NVLink bridges and without
the game supporting multi-GPU itself.

> **Status: early prototyping.** On a synthetic test scene, two GPUs reach up to about 1.65x one GPU (split 2:3: 2 of every 5 frames on the display card, 3 on the other; 12 ms of GPU work per frame; compared with the cleaner of the two cards, the one not also drawing the desktop; 1.37-1.47x at 3 ms per frame and no gain at 1.5 ms, where 1% lows, the frame rate of the slowest 1% of frames, get worse; all words in the [glossary](docs/glossary.md)). A pacer decides when each finished frame is shown. All two-GPU numbers on the synthetic scene were measured with the opt-in `ema` pacer (it evens the gaps out to an average of recent frame times; the Direct3D 11 test-program runs used no pacer); the default `tick` pacer (frames shown on the display's refresh beat) has no two-GPU measurement yet ([docs/P1-RESULTS.md](docs/P1-RESULTS.md)). They come from one test machine and have not been repeated on another. No game runs on both GPUs yet.

## How it works (plan)

- **Hook:** a modified [DXVK](https://github.com/doitsujin/dxvk) (Direct3D → Vulkan) so Direct3D 11 games can use two GPUs. Direct3D 12 and native Vulkan come later.
- **Split:** alternate-frame rendering (AFR) first: GPU0 renders one frame, GPU1 the next. Split-frame and offloading work are later ideas, not scheduled.
- **Link:** no bridge needed. Finished frames move between the cards over PCIe through shared system memory, then get shown on the display GPU with frame pacing.

The DXVK and vkd3d-proton forks are not published yet, and `patches/` is empty for now. What you can
build today: the render core, the link, afrtest, the desktop app, the Vulkan layer and the Direct3D 11
test program. Their CPU tests run without any GPU (see [CONTRIBUTING.md](CONTRIBUTING.md#test)). The
two-GPU parts (the link and afrtest's alternate-frame runs) need two usable GPUs and are parked; the
Direct3D 11 test program runs on one GPU with upstream DXVK, and on two only with the unpublished fork.

## Roadmap

See [docs/ROADMAP.md](docs/ROADMAP.md).

## What works today, what is parked

- **Works (measured on one test PC with two identical NVIDIA cards, 2026-12-05 and 2026-12-06):**
  alternate-frame rendering on a synthetic test scene, up to about 1.65x one GPU; the PCIe frame link;
  the same alternation on our own Direct3D 11 test program through the modified DXVK (picture identical
  to one GPU, about 1.2x the faster card alone, no frame pacer; GPU1 idle, GPU0 also drawing the
  desktop, 3 runs per mode).
- **Tested on the CPU:** the desktop app (tested offscreen with made-up GPU data; it launched our own
  test program on both cards once, 2026-12-06), the test suites, and the Vulkan layer and the Direct3D 12
  work on stand-in drivers.
- **Not done:** no real game runs on both GPUs; Direct3D 12 and native Vulkan have not run on a real GPU.
- **Parked:** two-GPU repeats, real-game runs on two GPUs and real-hardware tests of the Direct3D 12 and
  Vulkan parts are paused until two GPUs are available for testing again. The numbers above are past
  results and have not been repeated since.

## Documentation

- **Use it:** [using Open2GPU](docs/using-open2gpu.md), [troubleshooting](docs/troubleshooting.md),
  [app messages](docs/app-faq.md)
- **Test it with one card:** [your first 30 minutes as a tester](docs/tester-quickstart.md)
- **Words:** [glossary](docs/glossary.md)
- **Understand it:** [architecture](docs/architecture.md), [AFR in the render core](docs/afr-design.md)
- **Measurements:** [P1 results](docs/P1-RESULTS.md), [P1b results](docs/P1b-RESULTS.md),
  [file formats](docs/metrics.md)
- **Everything else:** [docs/README.md](docs/README.md) lists every document.

## Target platforms

1. Linux (Vulkan, Proton/Wine), NVIDIA GPUs first.
2. Windows (later).
3. Other vendors and mixed GPUs later.

## Known limits

**State of the project**
- **Only a test scene so far.** The two-GPU numbers in this repository come from a synthetic test scene
  and from short runs on 2026-12-05 and 2026-12-06 on one PC with two identical NVIDIA cards. **No game
  runs on both GPUs yet.**
- **Not repeated since.** Two-GPU runs have not been repeated since those dates, so changes made after
  them were checked on one GPU and on the CPU only. Treat any two-GPU number here as a past result, not
  a promise.
- **One pacer was measured.** Every two-GPU number on the synthetic scene was measured with the opt-in
  `ema` pacer. The default `tick` pacer has only simulated results so far.

**What two GPUs can and cannot do**
- **Alternate-frame rendering (AFR) only.** One GPU renders a frame, the other the next. Splitting one
  frame between the cards and offloading side jobs are ideas, not features.
- **More frames per second, not more memory.** Each GPU keeps its own copy of the game's data, so usable
  VRAM stays the size of one card (two 16 GB cards are not 32 GB). Pooling memory over the second slot is
  not practical: that link measured about 6 GB/s, far below a card's own memory speed. Splitting work by
  render pass is a later idea, not scheduled: a first feasibility note is written (not published), the
  work has not started.
- **The second slot limits the result.** On the test PC the second slot is PCIe Gen4 x4, so only small
  amounts of data can cross between the cards each frame.
- **Light frames can get worse.** When one GPU already renders a frame in about 3 to 4 ms or less, two
  GPUs can raise the average frame rate but lower the 1% lows (measured on the synthetic scene at 1.5, 3,
  4.5 and 6 ms per frame only; at 1.5 ms no gain and 1% lows at 0.39x). One GPU may then be the better
  choice.
- **Effects that reuse previous frames are hard.** TAA and DLSS/FSR upscalers depend on the last frame,
  which sits on the other card.
- **CPU-bound games do not get faster.**
- **No speed-up is promised.** The result depends on the game, resolution, frame rate and the second
  card's link.

Where it runs and what is not supported: see [What we do not support](#what-we-do-not-support).
Anti-cheat: see [Warning](#warning).

## Warning

Frame pacing: Open2GPU uses a fixed-tick pacer by default. A second pacer (`ema`, smoother) is available as an explicit opt-in setting and is off by default; it may be covered by a third-party patent. A lawyer has not reviewed this. Use it at your own risk.

**Warning: games with anti-cheat.** Open2GPU replaces or wraps graphics libraries (a modified DXVK and, later, other layers). Anti-cheat systems may treat modified graphics DLLs or extra Vulkan layers as tampering. The game may refuse to start, remove you from a match, or your account may be banned. This also applies to single-player games that have an online or multiplayer part. Open2GPU does not hide from, spoof or bypass anti-cheat. The desktop app refuses to launch a game when it finds known anti-cheat files next to it, and has no switch to turn that off; it goes by file and folder names, so it can miss one, and a game that is not refused is not known to be safe. The libraries themselves do not check: if you copy them into a game by hand, nothing stops them from loading, and the risk is yours. We have not tested Open2GPU on any game with anti-cheat, and no anti-cheat vendor or game publisher has approved it. If a game's rules or its anti-cheat vendor say third-party graphics layers are not allowed, don't use it there; check the game's terms first. On Linux, use Open2GPU only with games that have no anti-cheat: some anti-cheat systems (for example Vanguard, Ricochet and EA Javelin) do not support Linux or Proton at all, and others (Easy Anti-Cheat, BattlEye) work in Proton only when the game's developer has turned that on. Use it at your own risk.

## Reporting a problem

Open2GPU is early (see Status above), so please check these first:

1. Read [docs/troubleshooting.md](docs/troubleshooting.md): one GPU found, no speed-up, a slow PCIe link and
   other known cases are there.
2. In the app, open Help (F1) and use **Save diagnostics**, or run `tools/app/open2gpu diagnostics` from
   the repository folder (this command needs Python 3.11 but not PySide6). It writes a zip that has already
   been cleaned of home paths, user and host names and e-mail addresses. Read it before you attach it; if
   you find something private in it, tell us instead of posting it.
3. Open an issue on the repository's **Issues** tab and say:
   - what you did and what you expected;
   - what happened (error text, log lines);
   - the Open2GPU version or commit, the Linux distribution and the NVIDIA driver version;
   - the two GPU models and the slot of the second one, if you know it (for example "PCIe Gen4 x4");
   - whether it also happens with Open2GPU off (one GPU).

Please **do not** post your real name or e-mail, home folder paths, hardware serials, account names or game
files. Do not attach benchmark numbers from games whose terms forbid publishing them.

**Problems with DXVK or vkd3d-proton themselves** (a game that fails with the plain upstream build too)
belong to those projects. Do not report problems of Open2GPU's forks to them: the forks are not made,
supported or endorsed by DXVK or vkd3d-proton.

**Security problems:** do not open a public issue. Report them privately: on the repository's
**Security** tab, choose **Advisories**, then **Report a vulnerability**. See [SECURITY.md](SECURITY.md).

## What we do not support

- **Games with anti-cheat.** We do not test them and do not take reports from them (see Warning above).
  Open2GPU does not hide from, spoof or bypass anti-cheat, and we will not help with that.
- **Account bans, kicks or lost saves** from using Open2GPU in any game (see Warning above).
- **Pirated or cracked games.** We will not help with copies of games you do not own.
- **Mixed GPU vendors, AMD or Intel cards.** Only two identical NVIDIA cards on Linux have been tried.
  Nothing has been run on Windows.
- **Direct3D 12 and native Vulkan games.** Not working yet; Direct3D 11 through the DXVK fork comes first.
  No game runs on both GPUs yet.
- **Changing your system for you.** Open2GPU does not install drivers or change kernel settings. We will
  not ask you to turn off security features.
- **Finding a GPU handed to a virtual machine by itself.** On a test machine a second card can be held back
  for other use, for example passed through to a virtual machine; Open2GPU must then leave it alone. The
  app keeps away from such a card only while
  a marker file exists at a place it knows: `$O2G_GPU1_IN_VM_FILE`, or next to the stop file when a GPU
  guard is set in Settings (see [docs/app-faq.md](docs/app-faq.md)). Without it the app cannot tell and
  lists both cards.
- **SLI/NVLink bridges, overclocking, flashing or undervolting.** Not part of this project.
- **Guaranteed speed-ups.** Results depend on the game, resolution, frame rate and the second card's PCIe
  link (see Known limits). CPU-bound games get nothing.
- **Builds.** Only source is published here. Files from elsewhere that carry the Open2GPU name are not ours.
- **The forks as products.** They are experimental branches, not releases.

## Contributing

The app and the bench need Python 3.11 or newer. See [CONTRIBUTING.md](CONTRIBUTING.md) (build, tests,
rules for changes) and
[docs/architecture.md](docs/architecture.md) (how the parts fit).

## License

[MIT](LICENSE) for the Open2GPU code in this repository. The forks keep their upstream licenses: DXVK zlib,
vkd3d-proton LGPL-2.1-or-later; see each fork's `LICENSE`. Patches of fork files (`patches/`) are under the
license of the files they change. Third-party software and its licenses: [THIRD-PARTY.md](THIRD-PARTY.md).

Not affiliated with NVIDIA, AMD, Khronos, Valve or Microsoft; product names belong to their owners. SLI and
NVLink are trademarks of NVIDIA Corporation.
