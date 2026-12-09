# Roadmap

Status words: **Done** = measured and checked; **Test program only** = works on our own test program,
no real game; **Tested on the CPU** = tested on the CPU and offscreen with made-up GPU data, real-GPU use as the row says; **Fake driver only** =
tested on a stand-in driver, not on a real GPU; **Design** = written, not built. No percentages: what was
shown, on what, and what is missing.

| Step | Goal | Done when | Status |
|---|---|---|---|
| P0 | Two-GPU link test | A small Vulkan program renders on GPU1, hands the frame to GPU0 through shared host memory, and shows it; copy time measured. | **Done.** Frames cross GPU1 to GPU0 byte-exact at 5.4-6.2 GB/s under load ([results](P0-RESULTS.md)).
| P1 | Synthetic AFR | A test scene alternates frames between both GPUs with even frame pacing, and is faster than one GPU. | **Done.** Synthetic scene, 2 GPUs: 1.65x one GPU at 12 ms/frame (`ema` pacer; `tick` not measured yet), 1% lows better at 12 ms, no runts, every checked frame identical to single-GPU (frames 0-119 at 12 ms; every 60th frame in a 10-minute run) ([results](P1-RESULTS.md)).
| P2 | DXVK D3D11 AFR | A GPU-bound Direct3D 11 game runs through modified DXVK on both GPUs, with measured FPS and frame times against one GPU. | **Test program only.** In the DXVK fork (not published yet): a second Direct3D 11 device, AFR routing and the frame link work on our own smoke test (300 of 300 frames match the single-GPU picture). With GPU1 idle and GPU0 also drawing the desktop (3 runs per mode), that test program ran about 1.2x as fast as the faster card alone (2560x1440, no frame pacer yet). No real game has run on two GPUs. Real-game tests and the last safety gate are open and **paused** (see the README's "What works today, what is parked").
| P3 | App and profiles | Desktop app: on/off per game, live per-GPU load and FPS overlay. | **Tested on the CPU.** Desktop app: profiles, GPU states, live page, run reports. It launched our own test program on both cards once (2026-12-06); not repeated since. Not tried with a real game; launches that need two GPUs are **paused**.
| P4 | Direct3D 12 | A D3D12 game runs through VKD3D-Proton with the same two-GPU frame alternation, with measured FPS and frame times against one GPU. | **Fake driver only.** A D3D12 plan and code for the VKD3D-Proton fork (not published yet), tested on the CPU with a stand-in setup. Nothing has run on a real GPU or with a D3D12 game. |
| P5 | Native Vulkan | An implicit Vulkan layer applies two-GPU frame alternation to native Vulkan games. | **Fake driver only.** The Vulkan layer is tested against a stand-in driver. Nothing has run on a real GPU. |
| Later | More APIs and modes | OpenGL, split-frame rendering, Windows. | Not started. |
| Later (memory) | Split by pass/job | Each GPU renders different passes (for example shadows or post-processing on the second GPU) and holds only that pass's data, so a game can use more than one card's VRAM. A first feasibility note is written (not published). Speed comes first. | Not started.

## Scope and anti-cheat

The project aims to cover many games: Direct3D 9/10/11 (DXVK), Direct3D 12 (VKD3D-Proton), native Vulkan (an implicit layer), later OpenGL, then Windows. Direct3D 11 comes first. Only Direct3D 11 on our own test program has run; nothing else is tested.

Games with anti-cheat are a possible later target, but only the legitimate way, and none is tested for now. This project never hides from, spoofs, bypasses or tampers with anti-cheat, and it is not tested with accounts of games whose anti-cheat does not allow it. Possible paths, none confirmed: upstream acceptance (DXVK, VKD3D-Proton, Proton), a vendor's own process, or a per-game opt-in by the developers. No vendor has approved this. The desktop app does not launch a game where it finds anti-cheat (see the warning below for what that check covers).

**Warning (anti-cheat).** Open2GPU replaces or wraps graphics libraries (a modified DXVK and, later, other layers). Some anti-cheat systems treat modified graphics DLLs or extra layers as tampering, and your account may be banned. Use it at your own risk. Open2GPU does not hide from, spoof or bypass anti-cheat. The desktop app refuses to launch a game when it finds known anti-cheat files next to it, and has no switch to turn that off; it goes by file and folder names, so it can miss one, and a game that is not refused is not known to be safe. The libraries themselves do not check: if you copy them into a game by hand, nothing stops them from loading, and the risk is yours. If a game's rules or its anti-cheat vendor say third-party graphics layers are not allowed, don't use it there. Upstream patches (DXVK, VKD3D-Proton, Proton) are written and submitted by a human, later.

Frame pacing: Open2GPU uses a fixed-tick pacer by default. A second pacer (`ema`, smoother) is available as an explicit opt-in setting and is off by default; it may be covered by a third-party patent. A lawyer has not reviewed this. Use it at your own risk.
