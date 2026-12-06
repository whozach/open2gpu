# P1b: the one runt and the "every 850 frames" stall

Analysis of frame logs already recorded in P1b (no new runs). Tool:
`tools/afrtest/frame_log_analysis.py` (`submits`: long submit phases and
queue-submission counts; `late`: replays the `ema` pacer over a log). Both
questions turned out to have different causes.

## 1. The runt: one late wake-up of the present thread

Run: the P1b 10-minute quality run, AFR 2:3, 12 ms scene, `ema` pacer, an
image hash every 60 frames, 82,400 measured frames, 1 runt (frame 46152, shown
2.868 ms after the frame before it; the runt limit is half the median interval,
3.59 ms).

What the log shows (evidence):

- The replay of the `ema` pacer (same arithmetic and default options as
  `core/afr/pacer.cpp`) over the logged ready times gives a planned show time
  for every frame. Every logged present is at or after its plan: present minus
  plan is 0.055 ms at the median, 0.069 ms at p99, 0.174 ms at p99.9. So the
  replay matches the run.
- Frame 46151 (display GPU) was planned 4.71 ms after it was ready and shown
  5.34 ms after its plan: the latest present of the whole run (next: 2.37 ms).
  Its GPU side was normal (12.09 ms render, ready on time).
- In that build only `clock_nanosleep` runs between computing the plan and
  stamping the present, so the 5.34 ms is the thread waking up late: a CPU-side
  delay, not GPU work and not the pacer.
- The pacer never holds a frame longer than one target interval (8.4 ms there).
  Frame 46152 was ready and went out at its normal planned time, 2.87 ms after
  the late one: intervals 13.18 ms then 2.87 ms, average unchanged.
- A what-if replay that measures the next frame from when the late frame was
  really shown (not when it was planned) only moves the short interval one
  frame later (8.13 then 2.98 ms). With a bounded hold, a late wake-up of more
  than about half an interval always ends in one short interval, unless the
  pacer is allowed to add latency.
- It is not on the submit-stall cycle of section 2 (second-GPU submission
  count 55,382 at that point, 248 past a multiple of 1,021).

Still a guess: why the thread woke 5.3 ms late. No kernel log entry at that
time. Other processes used the second GPU at other times during the run
(disturbance notes of that run), none reported at that moment. Most likely the
scheduler did not run the thread on time (CPU contention). Not tested.

What it means for the default `tick` pacer: afrtest stamps a late present at
the late time, so the same wake-up in a `tick` run gives an off-grid interval
and a runt in the measurement (rule T2 of the GPU plan). On a real display the
frame would wait for the next refresh instead. The pacer report now splits
T2's runts into "right after a late wake-up" (the frame before woke more than
1 ms late, `sleep_late_ns`) and "other"; the verdict is unchanged.

## 2. The submit stall: tied to the number of submissions, not to time

Runs: every P1b run whose log has `submit_phase_ns` (time the present loop
spends recording and submitting new frames): two stall sessions (AFR 2:3, AFR
1:1, second GPU alone; 2,100 frames each), and the low-cost, repeat and split
series (1.5 to 24 ms per frame, splits 2:3, 1:1 and automatic, 2 to 4 frames in
flight, pacer on and off).

Counting queue submissions per GPU (one GPU alone: one per frame; AFR: a frame
of the second GPU is a render submit plus a copy-out submit on that GPU, and a
copy-in submit on the display GPU):

| Run | Long submit phases (frame submitted) | Second-GPU submissions at that point |
|---|---|---|
| second GPU alone, 12 ms (2 sessions) | 1017, 2038 | 1018, 2039 |
| second GPU alone, 1.5 and 3 ms | 1017, 2038-2039 | 1018, 2039-2040 |
| display GPU alone, 1.5 ms (2 sessions) | 1017, 2038 | (display GPU) 1018, 2039 |
| AFR 2:3, 1.5 / 3 / 12 ms | 850; 1695-1702 | 1022; 2036-2044 |
| AFR 1:1, 12 ms (2 sessions) | 1021; 2034-2043 | 1022; 2034-2044 |
| AFR automatic split, 1.5 / 3 / 6 ms | 797, 820, 823; 1571-1577 | 1022; 2036-2044 |

- In all 17 runs with at least 1,600 second-GPU submissions where submitting
  happens in the present loop, a submit phase ran more than 1 ms long at the
  1,016th-1,024th submission. In 4 control windows per run (500-508, 700-708,
  1,300-1,308, 1,500-1,508): 0 of 84. The 4 runs with `--submit-thread` do not
  show it in this column, because there the submits run on another thread
  that this column does not time.
- The same frame numbers repeat in two separate sessions with the same
  build: it is deterministic.
- It does not follow time (1.2 to 12.2 s into the run), frame cost, split,
  frames in flight, `--spin-us` or the pacer. It follows the count.
- "Every 850 frames" is this count seen through the 2:3 split: the second GPU
  gets 3 of 5 frames with 2 submissions each, 1.2 per frame, and 1,021 / 1.2 is
  about 850.
- Size: 1.4-2.3 ms (median 1.9 ms) the first time, up to 3.9-4.3 ms around the
  second.
- The display GPU's copy-in submissions do not seem to count: in AFR 2:3 the
  display GPU reaches about 1,020 submissions (render plus copy-in) at frame
  1,020 and nothing happens there. Alone, the display GPU stalls at its own
  1,018th submission like the second GPU.
- Effect on shown frames: none beyond normal jitter at 12 ms. The pacer's hold
  (about 4.7 ms) absorbs it: shown intervals around the stalls move by 0.6 ms
  or less. At 1.5 ms on one GPU it is one of the two longest intervals in the
  run (2.3 ms against a 1.5 ms median).
- The 10-minute run (older build, no submit-phase column, hashed every 60
  frames) agrees: away from the hash readbacks, the strongest period of the
  long submit gaps between 900 and 1,150 submissions is 1,020-1,021 (35 events
  in a 12-submission window against about 5 by chance). The gap column misses
  stalls that happen while the loop would have waited anyway, so this run
  cannot count every cycle.
- Other repeating events: one more in both AFR 2:3 sessions at frame 1427-1428
  (second-GPU submission 1,714) and one in one 1:1 session at frame 526. Not
  explained.

Still a guess: what in the driver does this. A table of about 1,024 entries per
GPU (minus a few used at start-up) that wraps or grows on the submission path
would match the count. We cannot see inside the driver, and which call holds
the time (`vkQueueSubmit2`, the sync-fd export or import, or the command
buffer reset) is not logged. Section 5 of the GPU plan proposes the run that
would tell.

## 3. What follows

- Neither finding is a pacer bug. The runt is the documented cost of a bounded
  hold after a late wake-up; the stall is absorbed by the hold at the measured
  frame costs.
- For GPU runs with `tick` (the default), read T2 together with the new "late
  wake-up" count before calling it a pacer failure.
- At very high frame rates (around 600 fps on one GPU) one hitch of about
  0.8 ms over the median is visible every ~1,020 submissions per GPU. At 3 ms
  per frame and above it is not distinguishable from other hitches in shown
  frames.
