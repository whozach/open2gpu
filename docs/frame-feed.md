# Frame feed: live transport and copy time (render core)

What the core gives the app's overlay model (`tools/app/o2gapp/overlay.py`,
[overlay-design.md](overlay-design.md), "Data model"): one record per shown
frame, while the game runs, with the copy time when it is measured. Design
note; only the copy-time column below is built so far.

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

## Live transport (proposal, not built)

Today the app tails the frame CSV while the game writes it (`FramesTail` in
`tools/app/o2gapp/live.py`). The DXVK build flushes every 16 frames, so the
panel is at most 16 frames plus one poll behind (about 0.1 s at 165 fps). That
is enough for an out-of-game panel and needs nothing new.

If lower delay is wanted later, the proposal is a ring of fixed-size records
in a memory-mapped file in the run folder, next to the CSV:

| Part | Choice | Why |
|---|---|---|
| Medium | a file in the run folder, mapped by both sides | works from the DXVK build inside Wine (a Windows file mapping of that file is a real mapping of the same file) and from native code; no socket, no server, nothing to connect to |
| Layout | header (magic, version, record size, slot count, write counter) + N slots of 64 bytes | the reader checks magic and version and ignores what it does not know |
| Record | the CSV columns as fixed 64-bit fields, plus a sequence number written last | the reader takes a slot only when its sequence number matches what it expects; a torn or overwritten slot is skipped and counted as lost |
| Writer | never waits: writes the slot, then the sequence number, then the write counter | the game's present path can never block on the panel |
| Reader | polls the write counter (for example every 50 ms) | no wake-ups inside the game |
| Size | 4,096 slots (256 KiB): about 25 s at 165 fps | a stalled panel loses old frames, never the game's |
| The CSV file | stays, unchanged | records and reports keep using it |

Open: who writes it in the DXVK build (its owner), whether the app needs less
than about 0.1 s of delay at all, and Windows builds (the same file mapping
works there).
