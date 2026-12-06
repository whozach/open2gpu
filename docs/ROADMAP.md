# Roadmap

| Step | Goal | Done when | Status |
|---|---|---|---|
| P0 | Two-GPU link test | A small Vulkan program renders on GPU 2, hands the frame to GPU 1 through shared host memory, and shows it; copy time measured. | **Done.** Frames cross GPU1 to GPU0 byte-exact at 5.4-6.2 GB/s under load ([results](P0-RESULTS.md)).
| P1 | Synthetic AFR | A test scene alternates frames between both GPUs with even frame pacing, and is faster than one GPU. | **Done.** Synthetic scene, 2 GPUs: 1.65x one GPU at 12 ms/frame, 1% lows better, no runts, frames identical to single-GPU ([results](P1-RESULTS.md)).
| P2 | DXVK D3D11 AFR | A GPU-bound Direct3D 11 game runs through modified DXVK on both GPUs, with measured FPS and frame times against one GPU. | In progress: second D3D11 device and a both-GPUs correctness check work in the fork; frame splitting next.
| P3 | App and profiles | Desktop app: on/off per game, live per-GPU load and FPS overlay. | Not started.
| P4 | Direct3D 12 | A D3D12 game runs through VKD3D-Proton with the same two-GPU frame alternation, with measured FPS and frame times against one GPU. | Not started (after P2). |
| P5 | Native Vulkan | An implicit Vulkan layer applies two-GPU frame alternation to native Vulkan games. | Not started (after P2). |
| Later | More APIs and modes | OpenGL, split-frame rendering, Windows. | Not started. |
| Later (memory) | Split by pass/job | Each GPU renders different passes (for example shadows or post-processing on the second GPU) and holds only that pass's data, so a game can use more than one card's VRAM. Needs a feasibility note first. Speed comes first. | Not started.

## Scope and anti-cheat

The goal is all games: Direct3D 9/10/11 (DXVK), Direct3D 12 (VKD3D-Proton), native Vulkan (an implicit layer), later OpenGL, then Windows. Direct3D 11 comes first.

Games with anti-cheat are in scope, but only the legitimate way. This project never hides from, spoofs, bypasses or tampers with anti-cheat, and it is not tested with accounts of games whose anti-cheat does not allow it. The paths are: get the changes accepted upstream (DXVK, VKD3D-Proton, Proton), so they become part of the standard stack that anti-cheat already allows; ask the anti-cheat vendors for allowlisting or signing; or per-game opt-in by the developers. No anti-cheat game is launched with this build until a vendor or the game allows it.

**Warning (anti-cheat).** Open2GPU replaces or wraps graphics libraries (a modified DXVK and, later, other layers). Some anti-cheat systems treat modified graphics DLLs or extra layers as tampering, and your account may be banned. Use it at your own risk. Open2GPU does not hide from, spoof or bypass anti-cheat, and it still loads in games that have it: the decision is yours. If a game's rules or its anti-cheat vendor say third-party graphics layers are not allowed, don't use it there. There is no guard that blocks loading; upstream patches (DXVK, VKD3D-Proton, Proton) are written and submitted by a human, later.

Frame pacing: Open2GPU uses a fixed-tick pacer by default. A second pacer (`ema`, smoother) is available as an explicit opt-in setting and is off by default; it may be covered by a third-party patent. A lawyer has not reviewed this. Use it at your own risk.
