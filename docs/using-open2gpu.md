# Using Open2GPU

Open2GPU aims to run one game's rendering on two graphics cards at once,
without an SLI/NVLink bridge and without the game supporting multi-GPU. It
uses alternate-frame rendering (AFR): one card renders a frame, the other
card renders the next, and finished frames from the second card are copied
over PCIe to the card the display is plugged into. Words used here are
explained in the [glossary](glossary.md).

**Status: early prototyping.** No game runs on both GPUs yet. What is
measured so far comes from a synthetic test scene (`tools/afrtest`), see
[P1-RESULTS.md](P1-RESULTS.md) and [P1b-RESULTS.md](P1b-RESULTS.md). The
Direct3D 11 path (a modified DXVK) and the desktop app are in progress
([ROADMAP.md](ROADMAP.md)); the modified DXVK is not released yet.

**Anti-cheat:** read the warning in the [README](../README.md#warning) before
using Open2GPU with any game that has anti-cheat. The pacing note in the
same section applies to the `ema` pacer below.

## What you need

| Need | Why |
|---|---|
| Linux with Vulkan 1.4 (the only version tested) | everything runs on Vulkan; Windows comes later |
| Two GPUs of the same vendor; NVIDIA first | the only setup tested so far is two identical NVIDIA cards |
| A display on one of the cards | that card ("GPU0", the display GPU) shows every frame; the other one ("GPU1") renders every other frame |
| A GPU-bound game | AFR adds GPU work per second; it cannot make the CPU faster (see [troubleshooting](troubleshooting.md#no-speed-up-cpu-bound-game)) |
| Wine or Proton for Windows games | Direct3D 11 games are meant to run through the modified DXVK under Wine (so far only our own test program has) |

Measured on the test PC: the second card sat in a PCIe Gen4 x4 slot, and that
was enough for 2560x1440 frames (2.55-2.59 ms per frame copy in the first AFR runs, about 2.6 ms in later repeats,
[P1-RESULTS.md](P1-RESULTS.md)). A slower slot or bigger frames have not been
measured.

## Try the synthetic test (no game)

```sh
cmake -S tools/afrtest -B build/afrtest && cmake --build build/afrtest
build/afrtest/afrtest --list                                  # the GPUs it sees
build/afrtest/afrtest --gpus gpu0,gpu1 --steps 584 --split 2:3 --print-config
build/afrtest/afrtest --gpus gpu0,gpu1 --steps 584 --split 2:3 --out afr-run
```

`--print-config` only prints the settings it would use and exits without
touching a GPU. `--steps` sets the scene's cost (584 steps was about 12 ms per
frame on the test PC's cards). Results go to `afr-run/summary.json` and
`afr-run/frames.csv`.

## Settings

Each setting is an environment variable. The desktop app sets them for you
from a game's profile (`tools/app`, [README](../tools/app/README.md));
`tools/app/open2gpu env <profile>` prints what a launch would set, without
launching anything (from the command line it does not look up the display's
refresh rate, so `O2G_PACER_HZ` shows only when the profile sets a tick rate).

| Setting | Read by | Values | Default | What it does | Why this default |
|---|---|---|---|---|---|
| `O2G_AFR` | DXVK build | unset or `0`, `afr` | unset (off) | `afr` renders frames alternately on both GPUs; unset is plain DXVK. (`1`/`device` and `broadcast` are developer test modes.) | Off unless you turn it on for a game; the app turns it on per profile |
| `O2G_SPLIT` | DXVK build; afrtest `--split` | `a:b`, 1..64 each (afrtest also `auto`) | DXVK build `1:1`; app profiles and the measured setup `2:3` | Frames per round for GPU0:GPU1; `2:3` gives the display GPU 2 of every 5 frames | The display GPU also draws the desktop; with `2:3` the second GPU sets the pace and spacing stayed even (interval cv 0.023-0.031 in the first runs, up to about 0.04 in the repeats, [P1-RESULTS.md](P1-RESULTS.md)). `auto` (afrtest only) follows the desktop load; it is measured but not the default ([P1b-RESULTS.md](P1b-RESULTS.md)) |
| `O2G_PACER` | DXVK build (with `O2G_AFR=afr`); afrtest `--pacer` | `tick`, `ema`, `off` | `tick` (afrtest with one GPU: `off`) | How finished frames are spaced out before they are shown. `tick`: on the display's refresh grid, one frame per tick. `ema`: held to an even spacing estimated from recent frame times. `off`: shown as soon as ready | `tick` uses only the refresh rate and never shows two frames close together; `ema` is opt-in (see the [README note](../README.md#warning)) and is not part of the DXVK build yet; `off` gave 120-330 runts per run of 300-900 frames ([P1b-RESULTS.md](P1b-RESULTS.md), latency table) |
| `O2G_PACER_HZ` | DXVK build; afrtest `--tick-hz` | 1..1000 | afrtest: 165; DXVK build: none (the app sends the display's refresh rate or the profile's value) | The tick rate: your display's refresh rate | Without a rate the DXVK build's `tick` holds nothing and logs that it has no tick rate |
| `O2G_PACER_DIV` | afrtest `--tick-div` (not read by the DXVK build yet) | 1..8 | 1 | Tick at refresh / N (e.g. 165 / 2 = 82.5 Hz): even spacing at a lower frame rate | Off by default because it caps the frame rate; a user choice, nothing sets it automatically |
| GPU choice | afrtest `--gpus`, `O2G_GPU0` / `O2G_GPU1`; DXVK build `O2G_GPU1` | names `gpu0`, `gpu1`; a PCI address (domain:bus:device.function, as `lspci -D` prints it) | GPUs sorted by PCI address; the DXVK build takes the first other GPU of the same vendor | Which card is which. The two cards can have the same name, so they are told apart by PCI address | PCI order does not change between boots |

Other settings the app sets: `O2G_CROSS` (`link`, the default, or `staging`:
how frames cross between the cards) and frames in flight (DXVK's own
`dxgi.maxFrameLatency`, 1..4, default 2).

### Tick pacing: what to expect

From a CPU simulation, not yet measured on GPUs
([tick-pacing.md](tick-pacing.md)):

- When both GPUs together render at or above the refresh rate, `tick` shows
  exactly one frame per refresh: perfectly even, capped at the refresh rate,
  and the frame queue stays full (about 18 ms from start to screen at 165 Hz,
  against about 9 ms for `ema` at 300 fps of GPU work).
- Below the refresh rate every gap is a whole number of refreshes (one or two),
  so the 1% low drops to half the refresh rate (82.5 fps on 165 Hz) as soon as
  the GPUs fall under it. Average fps is the same as with `ema`.
- `O2G_PACER_DIV=2` makes it even again at half the refresh rate, at the cost of
  that cap.

### What the measurements say (synthetic scene, `ema` pacer)

All numbers: test PC, 2560x1440, the display GPU 62-90% busy with desktop work
before the runs ([P1-RESULTS.md](P1-RESULTS.md), [P1b-RESULTS.md](P1b-RESULTS.md)).

- With split `2:3`, two GPUs gave 1.63-1.66x the frame rate of the second card
  alone and 1.87-2.25x the display card alone, at 6-24 ms of GPU work per
  frame, with better 1% lows and no runts.
- Two GPUs add latency: at 12 ms per frame and 2 frames in flight, 28.9 ms
  from submit to shown against 24.1 ms for one GPU
  ([P1b-RESULTS.md](P1b-RESULTS.md)).
- Light frames gain less: with split `2:3` the 1% lows were worse than the
  second card alone somewhere between 4.5 and 6 ms of GPU work per frame, and
  with the automatic split between 3 and 4.5 ms (one GPU above about 250 fps;
  measured at 3, 4.5 and 6 ms only). See
  [troubleshooting](troubleshooting.md#the-4-ms-rule-very-high-frame-rates).
- The `tick` pacer, now the default, has no GPU results yet.

## Turning it off

- By hand: unset `O2G_AFR` (or set it to `0`); the DXVK build then renders on
  one GPU like plain DXVK.
- In the app: switch the game's profile off. The app then sets no `O2G_*`
  variable and does not load the DXVK build at all (Wine uses its own
  Direct3D); `tools/app/open2gpu env <profile>` shows this.
