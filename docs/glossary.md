# Glossary

Plain-word meanings of the terms used in the Open2GPU docs.

**AFR (alternate-frame rendering).** The two graphics cards take turns: one
renders a frame, the other renders the next. Each card holds its own copy of
the game's data, so you get more frames per second but not more video memory.
Open2GPU's first and current way of using two cards.

**Split (for example 2:3).** How the frames are shared out in AFR. `2:3` means
that of every 5 frames, the display card renders 2 and the second card 3. The
display card gets fewer because it also draws the desktop.

**Display GPU (GPU0) and second GPU (GPU1).** The display GPU is the card your
monitor is plugged into; every frame is shown from it. The second GPU renders
its share of frames and sends them over to the display GPU.

**Link.** How finished frames get from the second card to the display card:
over PCIe, through a shared area of system memory, with no bridge cable. On the
test PC it moved about 6 GB/s, and a 2560x1440 frame took about 2.6 ms to
cross in the AFR runs ([P1-RESULTS.md](P1-RESULTS.md)).

**PCIe Gen and width (for example Gen4 x4).** The speed of a card's slot
connection: the generation (Gen2, Gen3, Gen4, Gen5; each about twice the one
before) and the number of lanes (x4, x16). Gen4 x4 is about a quarter of
Gen4 x16.

**KeepAlive.** A tiny job sent to the second card every 1-2 ms so its driver
keeps the link at full speed instead of dropping it to save power while the
card is only lightly busy. Optional; measured to stop those slow-downs at a cost
of a few watts ([link-gen2-dip.md](link-gen2-dip.md)).

**Frame time.** How long one frame takes. 60 fps is 16.7 ms per frame,
165 fps is 6.1 ms.

**GPU work per frame (for example 12 ms per frame).** How long one card needs
to render one frame of the test scene on its own. Used in the measurements to
describe how heavy the scene is.

**1% low.** The frame rate of the slowest 1% of frames (the average of the
longest 1% of frame times, turned into fps). It shows stutter that the average
frame rate hides. Made-up example: 140 fps average with a 1% low of 60 feels
worse than 120 fps with a 1% low of 110.

**Runt.** A frame shown much sooner after the previous one than usual (less
than half the typical gap). It is on screen so briefly that it adds to the fps
count without making motion smoother; many runts look like stutter. AFR
without pacing makes runts because the two cards can finish close together.

**Interval cv.** How uneven the gaps between shown frames are: the spread of
the gaps divided by their average. 0 means perfectly even; the measured AFR
runs were about 0.02-0.03 with pacing ([P1-RESULTS.md](P1-RESULTS.md)).

**Pacer.** The part that decides when a finished frame is shown, so frames
from the two cards come out evenly spaced instead of in bunches. Open2GPU has
three choices: `tick`, `ema` and `off`.

**Tick (the `tick` pacer).** Frames are shown on the display's refresh beat:
at most one frame per refresh ("tick"), each on the first tick after it is
ready. It needs only the refresh rate. The default.

**`ema` pacer.** Holds early frames back so the gaps match an average of recent
frame times. Smoother than `tick` below the refresh rate in the simulation;
opt-in only (see the note in the [README](../README.md#warning)).

**Tick divisor.** Ticking at the refresh rate divided by a whole number (for
example 165 / 2 = 82.5 Hz) to get even gaps at a lower, capped frame rate.

**Frames in flight.** How many frames can be on their way (rendering, copying,
waiting) at once. More gives the cards more room but adds delay from input to
screen.

**Latency.** The time from a frame being started to it being on screen. AFR
adds some, because frames wait for each other to be shown in order.

**CPU-bound.** The processor, not the graphics card, limits the frame rate.
Two cards cannot help then.

**Headless.** Running without showing anything on a screen (how the tests run).

**Anti-cheat.** Software in some online games that checks the game's files and
loaded libraries. See the warning in the [README](../README.md#warning).
