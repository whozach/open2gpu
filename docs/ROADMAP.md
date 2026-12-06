# Roadmap

| Step | Goal | Done when | Status |
|---|---|---|---|
| P0 | Two-GPU link test | A small Vulkan program renders on GPU 2, hands the frame to GPU 1 through shared host memory, and shows it; copy time measured. | **Done.** Frames cross GPU1 to GPU0 byte-exact at 5.4-6.2 GB/s under load ([results](P0-RESULTS.md)).
| P1 | Synthetic AFR | A test scene alternates frames between both GPUs with even frame pacing, and is faster than one GPU. | **Done.** Synthetic scene, 2 GPUs: 1.65x one GPU at 12 ms/frame, 1% lows better, no runts, frames identical to single-GPU ([results](P1-RESULTS.md)).
| P2 | DXVK D3D11 AFR | A GPU-bound Direct3D 11 game runs through modified DXVK on both GPUs, with measured FPS and frame times against one GPU. | In progress: second D3D11 device and a both-GPUs correctness check work in the fork; frame splitting next.
| P3 | App and profiles | Desktop app: on/off per game, live per-GPU load and FPS overlay. | Not started.
| Later | More APIs and modes | Direct3D 12 (VKD3D-Proton), native Vulkan, split-frame rendering, Windows. | Not started.
| Later (memory) | Split by pass/job | Each GPU renders different passes (for example shadows or post-processing on the second GPU) and holds only that pass's data, so a game can use more than one card's VRAM. Needs a feasibility note first. Speed comes first. | Not started.
