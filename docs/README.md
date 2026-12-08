# Documentation

Every document in this folder, by what you want to do. Words and labels are explained in the
[glossary](glossary.md).

## Use it

- [using-open2gpu.md](using-open2gpu.md): what you can try today and how
- [tester-quickstart.md](tester-quickstart.md): your first 30 minutes as a tester with one card
- [troubleshooting.md](troubleshooting.md): when something does not work
- [health-check.md](health-check.md): the app's Health check page, row by row, and the first fix for each
- [app-faq.md](app-faq.md): the desktop app's messages and what to do
- [glossary.md](glossary.md): words and labels used in these documents
- [title-profiles.md](title-profiles.md): per-title profiles

## Measurements

- [P0-RESULTS.md](P0-RESULTS.md) (data: [p0-results.json](p0-results.json)): the two-GPU link test
- [P1-RESULTS.md](P1-RESULTS.md): synthetic alternate-frame rendering
- [P1b-RESULTS.md](P1b-RESULTS.md): robustness checks after P1
- [p1b-runt-and-stall.md](p1b-runt-and-stall.md): the one runt and the stall every 850 frames
- [link-gen2-dip.md](link-gen2-dip.md): GPU1 link dip to Gen2
- [link-paired-alloc.md](link-paired-alloc.md): paired allocations and memlock
- [metrics.md](metrics.md): the file formats every tool writes

## How it works (design notes)

- [architecture.md](architecture.md): the parts and how they fit
- [afr-design.md](afr-design.md): alternate-frame rendering in the render core
- [tick-pacing.md](tick-pacing.md): the default pacer with variable GPU time
- [present-gpu0.md](present-gpu0.md): showing GPU1's frames on GPU0
- [frame-feed.md](frame-feed.md): the live frame feed and copy time
- [link-aer-risks.md](link-aer-risks.md): link code that could stress the second card's PCIe link
- [nvml-policy.md](nvml-policy.md): which GPU is read, how and how often
- [logical-owner-mode.md](logical-owner-mode.md): step F detection on one GPU
- [p5-vulkan-layer.md](p5-vulkan-layer.md): the Vulkan layer for native Vulkan games
- [p5-gpu1-frame-content.md](p5-gpu1-frame-content.md): what the layer needs so GPU1 renders the real frame
- [app-design.md](app-design.md): the desktop app
- [overlay-design.md](overlay-design.md): the overlay

## The forks (not published yet)

- [dxvk-build.md](dxvk-build.md): building the DXVK fork
- [dxvk-map.md](dxvk-map.md): a code map of DXVK for the fork
- [dxvk-afr-plan.md](dxvk-afr-plan.md): the fork's plan, steps A-F and its test runs
- [dxvk-unmirrored.md](dxvk-unmirrored.md): what the tee does not handle yet
- [dxvk-test-titles.md](dxvk-test-titles.md): Direct3D 11 test titles and how to launch them
- [dxvk-real-game-plan.md](dxvk-real-game-plan.md): running a real Direct3D 11 title (plan)
- [d3d12-phase-p4.md](d3d12-phase-p4.md): Direct3D 12 through VKD3D-Proton

## Tests and plans

- [testing.md](testing.md): the render core's and afrtest's tests
- [acceptance-criteria.md](acceptance-criteria.md): criteria fixed before the runs
- [rehearsal.md](rehearsal.md): rehearsal on simulated GPU timings
- [ROADMAP.md](ROADMAP.md): the steps and where each one stands

## Windows and packaging

- [portability.md](portability.md): what the render core needs on Windows
- [windows-link.md](windows-link.md): the link on Windows
- [app-windows.md](app-windows.md): the app on Windows
- [packaging.md](packaging.md): packaging options on Linux
- [release-binaries.md](release-binaries.md): what a binary release would need (none is made)
