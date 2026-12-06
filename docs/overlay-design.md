# Overlay design note (S5)

Goal: while a game runs on Open2GPU, show FPS, frame pacing and the load of **each** GPU, so a player can see
that both cards work and that AFR is not stuttering. This note picks an approach; no overlay code yet.

## What it must show
1. FPS and a frame-time graph (pacing problems are the main AFR risk).
2. Per-GPU utilisation and VRAM for GPU0 and GPU1.
3. For AFR: which GPU rendered each frame, frame copy time across PCIe, PCIe link state of the second card.
4. Open2GPU on/off and mode (single, AFR).

Items 1–2 exist in standard tools. Items 3–4 only exist inside our render path (DXVK fork / AFR core).

## Options

| | MangoHud with our config | own Vulkan layer | out-of-game view (second screen / terminal) |
|---|---|---|---|
| FPS + frame-time graph | ✓ | ✓ | ✓ |
| both GPUs' load | ✓ | ✓ | ✓ |
| AFR data (GPU per frame, copy time) | — | ✓ | ✓ |
| visible in a fullscreen game | ✓ | ✓ | — |
| no extra draw work in the game | — | — | ✓ |
| no new Vulkan layer in the chain | — | — | ✓ |
| little code | ✓ | — | ✓ |

**A. MangoHud with an Open2GPU config.** MangoHud is installed (0.8.4) and already our frame-time logger. Its
config can list several GPUs (`gpu_list=0,1`) and show a frame-time graph, so items 1–2 need only a preset file.
It can also show text (`custom_text`) and the output of a command (`exec`), which could display a line from our
own stats file, but that is polled text, not per-frame data. It cannot know about AFR internals. It draws in the
game's own frame on the presenting GPU (GPU0), which costs a little GPU time there.

**B. Our own Vulkan layer.** Full control, and it could draw AFR data per frame. But it is a second layer next to
MangoHud and gamescope's WSI layer, it duplicates what MangoHud already does well, it adds draw work on GPU0
every frame, and layers are a common cause of game and anti-cheat trouble. Inside our DXVK fork we already own
present, so a separate layer is never needed for our own data.

**C. Out-of-game view.** The AFR core and the DXVK fork publish per-frame stats (frame, present_ns, gpu, copy
time) to a small shared-memory ring or Unix socket in the user's runtime folder; NVML gives per-GPU load. A
panel on another screen (the planned Open2GPU desktop app, the same layer-shell approach as the team's status
panel) or `o2g-bench watch` in a terminal draws it. Nothing is added to the game's frame, and it can show
everything including AFR pacing. It is not visible inside a fullscreen game on a single screen.

## Recommendation
1. **Now: A.** Ship an Open2GPU MangoHud preset (FPS, frame-time graph, `gpu_list=0,1` with load and VRAM).
   No code, and it doubles as our frame-time logger, so what testers see is what the runner measures.
2. **With AFR (P1/P2): C** for the AFR detail. Define a tiny per-frame stats record that the AFR core and the
   DXVK fork write (the same fields as the METRICS frame CSV plus copy time), show it in the desktop app on the
   second screen, and let `o2g-bench` read the same feed. This keeps the in-game cost at zero.
3. **Later, only if players need AFR data in-game on one screen:** draw a minimal text line from inside our
   DXVK fork at present (we own that code), still not a separate layer. **Do not build B.**

## Data model (first code step for option C)

Code: `tools/app/o2gapp/overlay.py` (model) and `tools/app/qml/OverlayPanel.qml` (panel). Nothing is drawn in
the game, no layer is loaded and no game process is touched: the model reads frame records and the panel is
an ordinary app item, shown on the app's Live page.

- **Input record** (`FrameRecord`): `frame`, `present_ns`, `gpu`, and optional `present_call_ns`, `gpu_done_ns`
  and a copy time (`copy_ns`, or `wait_copy_ns` as the AFR test programs write it). These are the frame CSV
  columns the render build writes today (`frame,present_ns,gpu,present_call_ns,gpu_done_ns`), so the same
  reader serves the CSV, the bench runner and a future live feed. `FeedParser` reads CSV lines; unknown columns
  are ignored, broken lines skipped.
- **Live feed today** (`FeedTail`): follows the run's growing frame CSV, the file the render build already
  writes. A last line without its newline waits for the rest; a file truncated in place or replaced by a new
  one (new inode) is read again from the start and the model is cleared; a missing file gives nothing yet.
  The app polls it with the Live page's frame reader (about 4 times a second), so the panel lags the game by
  up to a quarter second plus the build's write buffering.
- **Model** (`OverlayModel`): keeps the last 5 s of frames and gives a snapshot: mode (`off`, `waiting`,
  `single`, `afr`: AFR when frames from two GPUs are seen), split and pacer as configured, FPS, average frame
  time, 1 % low (from the 99th-percentile frame time), worst frame time, the last 240 frame intervals with the
  GPU of each frame, each GPU's share, copy time (average and maximum), GPU load and VRAM from the app's
  sampler, and `stale` when no frame arrived for 1 s. A value the feed does not carry is `None` and the panel
  says "not measured"; nothing is estimated.
- **Panel** (`OverlayPanel.qml`): header with the mode, FPS and frame figures, a bar per frame interval coloured
  by the GPU that rendered it (as many of the newest as fit at 3 px a bar), a share bar, the copy time and the
  GPU load. The header says "Waiting for frames", "No new frames" (amber border) or "Run ended"; with `GPU_STOP`
  set the GPU line says the readings are paused.
- **Tests**: model tests on synthetic frames (`overlay.fake_frames`: 2:3 split, slow frames, copy time, one GPU,
  stale feed, out-of-order records) and an offscreen render test (software Qt) that checks the bar colours follow
  the split and that a waiting panel draws no bars. Feed tests: half-written lines, truncation, replacement,
  missing file, broken lines; the app's Live overlay with a growing log, an ended run and `GPU_STOP`. CPU only.

Still to decide with the render-core owners: a lower-latency transport than the file (shared-memory ring or
Unix socket) and whether the build adds a copy-time column.

## Open points
- Checked: MangoHud's `gpu_list` index matches NVML's order on this PC (0 = the desktop GPU, 1 = the
  second card). Without `gpu_list`, MangoHud showed the second card even when the app ran on the first,
  and `pci_dev` with the full address did not change it, so the preset must set `gpu_list=0,1`.
  Still open: the overlay's own cost on GPU0, and whether both GPUs show at once with `gpu_list=0,1`
  (only one GPU per log was checked).
- The per-frame stats record format should be agreed with the render-core and DXVK owners before P1 AFR code
  writes it; suggestion: reuse the METRICS.md frame fields so the runner, the panel and CSV logs share one reader.
- Not checked: Windows (MangoHud is Linux-only; a Windows overlay would follow option C or the fork-drawn text).
