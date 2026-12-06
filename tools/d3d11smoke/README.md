# d3d11smoke

Tiny headless Direct3D 11 test used to prove a DXVK build works (Open2GPU W2) and, later, to
check AFR output frame by frame.

What it does: creates a D3D11 device on a chosen DXGI adapter, renders N frames of a
fullscreen pixel shader into an offscreen RGBA8 texture (no window, no swap chain), updates a
constant buffer every frame with `Map(WRITE_DISCARD)`, measures GPU time per frame with
timestamp queries, reads the last frame back and checks every pixel. RGB depends only on pixel
position and frame index, so the printed FNV-1a hash is the same on every GPU and every
correct build.

## Build

```sh
# Windows exe (needs a mingw-w64 C++ compiler on PATH, e.g. llvm-mingw in a user folder)
./build.sh win64
# Linux, against DXVK-native (the folder with include/dxvk and lib/)
DXVK_NATIVE_PREFIX=<dxvk-native install> ./build.sh native
```

## Run

Wine/Proton (hidden inside headless gamescope; see `run-wine.sh` for the variables):
```sh
WINE=<proton>/files/bin/wine WINEPREFIX=<private prefix> DXVK_DLLS=<dxvk>/out/win64/bin \
GPU_PCI=pci-<id of the GPU> ./run-wine.sh --frames 300 --loops 2048 --size 2560x1440
# first run: add --dump-dxbc 'Z:<dir>' to save the compiled shaders for the native build
```

Native Linux:
```sh
DXVK_WSI_DRIVER=SDL3 SDL_VIDEO_DRIVER=offscreen ./bin/d3d11smoke --dxbc <dir> \
  --frames 300 --loops 2048 --size 2560x1440
```

Options: `--list` (adapters only), `--adapter N`, `--size WxH`, `--frames N`, `--loops N`
(shader cost), `--dump-dxbc DIR` (Windows only), `--dxbc DIR` (load shaders).
Exit code 0 = PASS, 3 = wrong pixels, 1 = setup error.

## Results on the team PC (2026-12-05, DXVK v3.2 built from source)

| Path | GPU | Size, loops | GPU ms/frame (avg / max) | Wall fps | Pixels | Hash |
|---|---|---|---|---|---|---|
| Wine (Proton 11) + our DLLs | GPU1 | 1280x720, 64 | 0.025 / 0.029 | 11195 | PASS | `6a9b123638951183` |
| Wine (Proton 11) + our DLLs | GPU1 | 2560x1440, 2048 | 2.632 / 2.640 | 378 | PASS | `1542b8199cf29783` |
| Native + our `.so` | GPU1 | 2560x1440, 2048 | 2.632 / 2.641 | 378 | PASS (10 of 10 repeats) | `1542b8199cf29783` |
| Native + our `.so` | GPU0 | 2560x1440, 2048 | 2.643 / 2.652 | 167 | PASS | `1542b8199cf29783` |

- GPU time per frame is the same on both cards; GPU0's wall rate is lower because GPU0 also runs
  the desktop (it was ~99 % busy), so our frames wait for GPU time.
- VRAM used: about 30 MB.
- One native run (of 13) crashed inside DXVK's texture init (`D3D11Initializer::InitDeviceLocalTexture`)
  right after a Wine/gamescope run ended; it did not repeat in 10 runs. Not explained.
- gamescope 3.17 sometimes segfaults while shutting down its headless session after the test
  has exited; `run-wine.sh` prints `d3d11smoke exit=N`, which is the real result.

Not covered yet: swap chain / present path, MSAA, deferred contexts, UAVs.
