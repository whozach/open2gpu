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

## Labels used in the docs

| Label | Meaning | Where |
|---|---|---|
| P0-P5 | The project's steps, from the link test (P0) to the Vulkan layer (P5) | [ROADMAP.md](ROADMAP.md) |
| F1-F5 | Steps of the synthetic two-GPU test (P1) | [P1-RESULTS.md](P1-RESULTS.md) |
| P1b-1 to P1b-4 | Checks after P1: automatic split, the low-cost case, latency, repeats of the F5 setups | [P1b-RESULTS.md](P1b-RESULTS.md) |
| L1-L4 | Link work: L1 frame stream test, L2 link dip to Gen2, L3 paired allocations, L4 showing GPU1's frames on GPU0 | [link-gen2-dip.md](link-gen2-dip.md), [link-paired-alloc.md](link-paired-alloc.md), [present-gpu0.md](present-gpu0.md) |
| W1-W15 | Work items and test runs of the DXVK fork (for example W11: first numbers, one GPU against AFR; W15: numbers on an idle pair) | [dxvk-afr-plan.md](dxvk-afr-plan.md) |
| Steps A-F | Build order of the DXVK fork: A two devices, B mirrored objects, C shared host memory, D AFR routing, E showing GPU1's frames on GPU0, F dependencies between frames | [dxvk-afr-plan.md](dxvk-afr-plan.md) |
| tee | The part of the DXVK fork that repeats the game's Direct3D 11 calls on a hidden second device on GPU1 and routes each frame | [dxvk-afr-plan.md](dxvk-afr-plan.md) |
| test PC | The one PC with two identical NVIDIA cards where the two-GPU numbers were measured | |

**GPU guard (optional, read-only).** A script that runs before and after a GPU
test and only reads: the kernel log, PCIe error counters and the driver's
health. It never resets a GPU. None ships with Open2GPU. The app uses one if you
name it in its settings; the bench runs without one only when told so.

## Words on the Results page (single-card checks)

These words come from the fixed plan of the single-card test of the Vulkan
layer with AFR off. The app's Results page uses them; the plan and the people
who run it are outside this repository. Nothing below is a result.

**The question these results answer ("AFR off").** Open2GPU's Vulkan layer sits
between a program and the graphics driver. With alternate-frame rendering (AFR)
switched off it is supposed to do nothing: the program should run exactly as if
the layer were not there. The Results page checks that, on one graphics card,
before anything is claimed about two cards. A pass says the layer costs nothing
we could measure in the programs we tested. It says nothing about AFR switched
on.

**Second card during these runs.** The test uses one card (GPU0). Each run
records whether the second card was in the machine and idle, or kept for a
virtual machine; the Results page shows that state as the runs recorded it, one
state per series. Runs that record different states are separate series.

**With the layer and without it (A and B).** Every test is run in two ways:
without the layer ("A") and with the layer loaded but AFR off ("B"). Everything
else is the same: program, settings, picture size, card. The only thing that
changes is whether the layer is loaded, and each run records proof of which
one it was (see "Layer-loaded check").

**Baseline (G3).** Ten runs of the test without the layer, one after another,
before any comparison. They show how much the machine's own timing jumps from
run to run on that day, with nothing of ours involved. If the baseline already
jumps by more than the effect we are looking for, the comparison cannot say
anything (see "Noise gate").

**Picture check (C0').** The same short scene is drawn with and without the
layer, and a fingerprint (a hash) of every finished frame is compared. If any
fingerprint differs, the layer changed a picture, and the result is a FAIL
whatever the speed was. It uses its own runs, kept apart from the speed runs,
because computing the fingerprints slows the scene down.

**Overhead check (G5).** The speed comparison: the same scene with and without
the layer, in pairs, at three frame sizes (light, medium and heavy frames of
about 6, 12 and 24 ms of work each). It measures whether the layer makes frames
take longer. The medium and heavy scenes decide the result; the lightest one is
shown for the record and only counts if its own noise gate passes.

**Pair, and the A B B A order.** A pair is one run without the layer and one
with it, back to back. The runs go in the order A B B A, then A B B A again, and
so on, so that a slow drift (the room warming up, the desktop getting busier)
hits both sides equally. Each pair gives one number: how much slower or faster
the run with the layer was than the run without it, in percent. Positive means
the layer made it slower.

**Noise.** Run-to-run differences that have nothing to do with what is being
tested: other programs, the desktop, power and clock changes. Two identical runs
never take exactly the same time.

**Noise gate (N0).** A check that the machine was quiet enough for the test to
mean anything. Take the slowest and the fastest of the ten baseline runs, and
again of the ten runs without the layer inside the comparison. The gap between
them, as a percentage of the middle value, must stay under the limit written in
the plan (currently 1% for the typical frame time and 3% for the slowest
frames). If it does not, that part of the result can be at best INCONCLUSIVE,
never PASS. A test that is noisier than the effect it looks for cannot show
that the effect is absent.

**Margin.** The largest extra cost we agree, in advance, to call "nothing":
currently 1% on the typical frame time and 3% on the slowest frames. It is
written down before the first run and is never raised to make a result pass.

**Cost band (shown as d(2) to d(9)).** The range in which the layer's cost very
probably lies. With ten pairs, put the ten numbers in order, throw away the
best one and the worst one, and keep the range of the other eight: that range
is the band. This simple rule is exact, needs no random numbers, and contains
the true typical cost in about 98 repeats out of 100. Made-up example: a band
of "0.1% faster to 0.2% slower" lies well inside a 1% margin; a band of "0.8%
slower to 2.4% slower" does not.

**PASS.** The picture check found no difference, the noise gate passed, and the
whole cost band lies below the margin. Meaning: with AFR off, in this test, on
this machine, the layer costs nothing we could measure. It is not a promise for
other programs, other machines or AFR switched on.

**INCONCLUSIVE.** The test could not tell. Usually the noise gate failed (the
machine was too noisy that day) or the cost band is too wide to rule a cost out.
It is not a failure of the layer and not a pass. We do not repeat the test until
it passes: a new try is allowed only after a written change aimed at the cause
(for example a quieter setup), made before it starts, and the earlier try stays
listed next to the new one.

**FAIL.** Either the layer changed a picture, or its cost is shown to be above
the margin (the whole band is above it), or a cost above the margin cannot be
ruled out (the top of the band is above it). A FAIL stands; nobody runs a
"better" series afterwards to replace it.

**NO VERDICT.** The test is incomplete or a run was invalid: for example another
program started during a run, a safety check refused it, or a result file is
missing. The reason is listed next to the run. If the reason is not about the
numbers, the test may start again as a new series. If runs are dropped, they are
dropped for such a reason only, never because of what they measured.

**Series.** One complete attempt at a test, with its own folder and its own list
of runs. Every series ever started is listed, including failed and abandoned
ones, and a claim has to name all of them. A result is a PASS only if every
complete series of it passed.

**Fixed in advance.** The test plan (what is run, how many times, the margins,
what counts as PASS) is written down and saved together with a checksum, a
short fingerprint of the file, before the first measured run. Later changes
must be listed with the date and reason, and a change made after results exist
can never turn a failure into a pass.

**Layer-loaded check.** A test with the layer is only valid if the system's own
log shows the layer was really loaded in those runs, and shows it was not loaded
in the runs without it. Otherwise "with" and "without" would be the same thing
and every test would pass by default. If the proof is missing, the run is
invalid.
