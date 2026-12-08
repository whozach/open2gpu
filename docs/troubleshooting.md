# Troubleshooting

Symptoms, what to check, and what is known. Every check below only reads
information; none changes a driver, kernel or system setting. Words are
explained in the [glossary](glossary.md); settings in
[using-open2gpu.md](using-open2gpu.md#settings). The app's Health check page, row by row, with the
first fix for each row: [health-check.md](health-check.md).

## Only one GPU is found

What to check:

- `vulkaninfo --summary` lists both cards (`GPU0:` and `GPU1:` under
  "Devices", same vendor). If only one shows, Vulkan does not see the second card at
  all; Open2GPU cannot use it.
- `build/afrtest/afrtest --list` prints `gpu0` and `gpu1` with their PCI
  addresses. The names follow PCI address order.
- `lspci -D | grep -i -E 'vga|3d'` shows both cards and their PCI addresses.
- For the DXVK build: its log names the GPU it picked as the second one. Set
  `O2G_GPU1` to the other card's PCI address if it picked the wrong one; both
  cards may have the same name, so the address is what counts.
- Only two NVIDIA cards have been tried. Mixed vendors are not supported; AMD
  and Intel pairs are untested.

## No speed-up (CPU-bound game)

Two GPUs split the GPU's work; they do nothing for the CPU. If the game is
limited by the CPU, the frame rate stays the same (or drops a little, because
there is more to manage).

What to check, with Open2GPU off (one GPU):

- GPU load: `nvidia-smi --query-gpu=index,utilization.gpu --format=csv -l 5`
  while the game runs. If the GPU running the game is well below 100% busy,
  the GPU is not the limit.
- Lower the game's resolution or render scale. If the frame rate does not go
  up, the CPU (or the game's frame cap) is the limit.
- A frame-rate cap or vsync in the game also hides any gain.

Not measured yet: no game has run on both GPUs. The 1.63-1.66x figures are
from a GPU-bound synthetic scene ([P1-RESULTS.md](P1-RESULTS.md)), measured with
the opt-in `ema` pacer; the default `tick` pacer has no two-GPU measurement yet.

## The second card's link runs at a low PCIe speed

Frames from the second card cross PCIe. On the test PC the second slot is
PCIe Gen4 x4 (a chipset slot, common on desktop boards); the copy of a
2560x1440 frame took about 2.1 ms there ([link-gen2-dip.md](link-gen2-dip.md)).

What to check:

- The link the card has right now:
  `cat /sys/bus/pci/devices/<pci-address>/current_link_speed` and
  `.../current_link_width` (and `max_link_speed` / `max_link_width` for what
  it can do). Or `nvidia-smi --query-gpu=index,pcie.link.gen.current,pcie.link.width.current --format=csv`.
- Idle cards drop to a low link speed on purpose to save power; look while a
  game or the test runs.

What is known (measured on the test PC):

- When the second card is only lightly busy (about 15-25%), its driver drops
  the link to Gen2 for windows of about 200 ms. A frame copy then took 8.1 ms
  instead of 2.06 ms, and those frames arrived late.
- With the card rendering every other frame of a 6-24 ms scene, it stayed at
  Gen4 x4 in every sample ([P1-RESULTS.md](P1-RESULTS.md)). Light scenes or
  menus could still trigger the drop.
- A tiny job every 1-2 ms on that card (`KeepAlive` in `core/link`) kept it at
  Gen4: 0 frames at Gen2 in the tests, for about 6-14 W more power (single runs). It is
  opt-in and not used by the game path yet.
- The two-GPU runs above used the `ema` pacer; `tick` was not measured on GPUs.
- A slot slower than Gen4 x4 has not been measured.

## The 4 ms rule (very high frame rates)

When one GPU already renders a frame in under about 4 ms (more than about 250
fps), two GPUs gave a higher average frame rate but worse 1% lows than one GPU
alone ([P1b-RESULTS.md](P1b-RESULTS.md), low-cost case):

| GPU work per frame | One GPU (second card): fps / 1% low | Two GPUs, split 2:3: fps / 1% low | Two GPUs, automatic split: fps / 1% low |
|---|---|---|---|
| 3 ms | 331.0 / 325.2 | 454.7 / 202.2 | 482.1 / 275.3 |
| 4.5 ms | 220.5 / 217.4 | 347.7 / 177.2 | 343.4 / 258.8 |
| 6 ms | 166.8 / 165.0 | 271.3 / 225.2 | 270.0 / 196.8 |

All rows: `ema` pacer (P1b); `tick` was not measured on GPUs. Measured at 3, 4.5
and 6 ms only, so "about 4 ms" is a bracket, not a measured threshold.

Why (measured): the slowest frames were all on the display card, which also
draws the desktop; at a few ms per frame each desktop burst there shows up as
a slow frame. Measured with the display card 85-90% busy with desktop work, so
the threshold moves with your desktop load.

What to do: for such games, one GPU is the better choice (switch the game's
profile off). An automatic switch is proposed, not built.

## 1% lows below the refresh rate with the `tick` pacer

With `tick` (the default) a frame is shown on a refresh tick. When both GPUs
together make fewer frames than the refresh rate, some frames wait one tick and
some two, so the gaps are uneven and the 1% low drops to about half the
refresh rate (82.5 fps on a 165 Hz display) while the average stays the same.
This is from a CPU simulation ([tick-pacing.md](tick-pacing.md)); `tick` has
not been measured on GPUs yet.

What to check:

- `O2G_PACER_HZ` (or the profile's tick rate) matches your display's refresh
  rate. A wrong rate makes every gap uneven.
- Whether the game runs below the refresh rate most of the time (its average
  fps against your refresh rate).

What you can choose (settings, not system changes):

- A lower tick rate: `O2G_PACER_DIV=2` ticks at half the refresh rate, which is
  even again but caps the frame rate there. In afrtest now; the DXVK build does
  not read it yet.
- The opt-in `ema` pacer spaces frames by recent frame times instead (smoother
  below the refresh rate in the simulation, 1% low 121.2 against 82.5 at 130
  fps of GPU work). Read the pacing note in the [README](../README.md#warning)
  first; the DXVK build does not include `ema` yet.

## Anti-cheat

Read the warning in the [README](../README.md#warning). Open2GPU does not hide
from or bypass anti-cheat.
