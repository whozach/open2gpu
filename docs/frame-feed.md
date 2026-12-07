# Frame feed: live transport and copy time (render core)

What the core gives the app's overlay model (`tools/app/o2gapp/overlay.py`,
[overlay-design.md](overlay-design.md), "Data model"): one record per shown
frame, while the game runs, with the copy time when it is measured. The
copy-time column and the ring below are built and tested on the CPU; the DXVK
build does not write either yet.

## The record

The CSV line stays the record format everywhere: the file, the bench runner
and any live transport carry the same columns, so one reader serves all.

| Column | Meaning | Writers today |
|---|---|---|
| `frame` | frame number | all |
| `present_ns` | when the frame was shown (CLOCK_MONOTONIC) | all |
| `gpu` | GPU that rendered it (0 = display GPU) | all |
| `present_call_ns`, `gpu_done_ns` | present call returned / GPU finished (DXVK build) | DXVK build |
| `copy_ns` | copy to the display GPU: copy-out start on the rendering GPU to copy-in end on the display GPU, from GPU timestamps; empty = not measured | afrtest (new) |

Rules for the format:

- Columns are only ever added at the end. Readers go by column name; the three
  first columns never move (`tools/afrtest/test_frame_columns.py` checks this
  against the overlay model, the app's live tail and run summary, the bench
  runner and the reports, in the new and the old format).
- An empty field means "not measured" and is shown as such; nothing is
  estimated. Display-GPU frames have no copy, so their `copy_ns` is empty.
- `copy_ns` is for display only. Pacing never reads it: release times come
  from the display clock or the user, never from GPU-measured times (the pacer
  firewall test).

## Copy time (built)

- `FrameRecord.copyNs` (`core/metrics/frame_log.h`) is written as the last
  column of `frames.csv` and `frames-detail.csv`.
- `FrameTransport::copyNs(frame)` (`core/afr/transport.h`) returns it for a
  frame whose copy has landed; 0 when unknown. The link transport in afrtest
  reads the link's own per-copy timestamps (`FrameLink::timing`), the same
  numbers behind `transport_ms` in afrtest's summary. It never blocks the
  present loop: with `--submit-thread`, if a send is busy at that moment the
  frame is logged as not measured.
- afrtest fills it after the present, so it cannot delay a shown frame.
- Checked on the CPU: the log format (core test) and the readers (above).
  Not checked yet: real values on GPUs (needs a GPU run; compare the column's
  median with `transport_ms_p50` of the same run).
- The DXVK build writes its own frame CSV and does not have this column yet.
  The change there is the same idea: its link already times each copy; write
  that value as `copy_ns` at the end of each row. Left to the DXVK build's
  owner (that tree is not changed from here).

## Live transport: frame ring (built, CPU-tested)

Today the app tails the frame CSV while the game writes it (`FramesTail` in
`tools/app/o2gapp/live.py`). The DXVK build flushes every 16 frames, so the
panel is at most 16 frames plus one poll behind (about 0.1 s at 165 fps). The
ring removes that delay and does not depend on flushes.

| Part | Choice | Why |
|---|---|---|
| Medium | a file mapped by both sides (`--feed FILE` in afrtest, `FrameLog::openFeed`) | works from native code and, via a Windows file mapping of the same file, from the DXVK build inside Wine; no socket, no server |
| Layout | 64-byte header (magic `O2GFEED1`, version 1, record size 64, slot count, generation, write count) + N slots of 64 bytes | a reader checks magic, version, record size and size and refuses anything else |
| Record | sequence number, frame, present_ns, gpu, present_call_ns, gpu_done_ns, copy_ns, a bit mask of which optional values are set | unset values read as "not measured" |
| Writer | `core/metrics/frame_ring.h` `FrameRingWriter`; never waits: marks the slot "being written", stores the record, marks it complete, then bumps the write count | the present path never blocks on a reader |
| Readers | C++ `FrameRingReader`; Python `tools/framefeed/frame_ring.py` (`RingReader`, and `FrameFeed` with the CSV as fallback) | a record is taken only if its slot's sequence number is the expected one before and after the copy; torn or overwritten ones are counted as lost, never returned |
| Slow reader | a reader more than N records behind skips to the oldest record still there and counts the rest as lost | a stalled panel loses old frames, never the game's |
| Writer restart | Linux: a new file is built next to the old one and renamed over it; readers notice the new file and start over. Windows (a mapped file cannot be replaced there): the same file is set up again in place, grown if needed and never shrunk; the header's magic reads 0 meanwhile, then a new generation is stored and the magic last; readers wait out the 0, follow the new generation and drop a batch read while the header changed | a reader never maps a shrinking file |
| Size | 4,096 slots (256 KiB) by default: about 25 s at 165 fps | |
| The CSV file | stays, unchanged; `FrameFeed` uses it when there is no valid ring and switches to the ring when one appears, without repeating frames | records and reports keep using it |

Tests (ctest): `o2g_frame_ring_tests` (order and fields; wrap; a slow reader,
read + lost = written; a slot lapped while it is read and a slot caught half
written, both skipped; writer restart; empty, random, short and wrong-version
files refused; a writer and a reader thread at full speed with no torn record
returned, also under ThreadSanitizer; restarts both ways, also 100 in a row
while a reader polls; a header being set up; the frame log publishing to the
ring), `framefeed_ring_py` and `framefeed_ring_py_in_place` (the Python reader
on rings the C++ writer made, restarting by rename or in place, the same
cases, and the CSV fallback in the old and new column sets). The Windows build
of the ring runs the same tests under Wine ([portability.md](portability.md)). The pacer
firewall test fails if any pacing source refers to the frame log or the feed.

Open: the DXVK build's writer (its owner), the app switching its live page from
the CSV tail to `FrameFeed` (the app's owner), a run on Windows itself (the
Windows build of the ring passes its tests under Wine only).
