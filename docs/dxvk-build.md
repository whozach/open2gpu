# Building DXVK for Open2GPU (W1)

> This describes code in a fork that is not published yet.

Status: upstream DXVK **v3.2** (commit `1011dd97`, "Release 3.2") builds from source on the
project's test PC for Linux (DXVK-native `.so`) and for Windows 64-bit (DLLs, cross-compiled).
No root, no system packages installed.

The fork lives in its own checkout, `$HOME/Projects/dxvk-o2g`, branch `o2g/main`, local
only. It is not part of this repo. DXVK is zlib-licensed; the fork keeps `LICENSE` and every
file header unchanged.

## 1. Toolchain found on the build PC (Arch Linux)

| Tool | Version | Needed for |
|---|---|---|
| meson | 1.12.1 | both |
| ninja | 1.13.2 | both |
| gcc / g++ | 16.2.1 | native build |
| glslang (`glslangValidator`) | 16.6.0 | both (DXVK's built-in shaders) |
| SDL3 / SDL2 / GLFW dev files | 3.4 / 2.32 / 3.5 | native build (window-system back ends; all optional, at least one needed at run time) |
| llvm-mingw (user folder, not on PATH) | 20261202, clang 23.1.7, UCRT | Windows DLLs |
| system `mingw-w64-gcc` | **not installed** | not needed (llvm-mingw works) |
| system Wine | **not installed** | not needed (Proton's Wine is used for tests, see section 5) |

llvm-mingw comes from https://github.com/mstorsjo/llvm-mingw/releases (file
`llvm-mingw-20261202-ucrt-ubuntu-22.04-x86_64.tar.xz`), unpacked into a user folder. Its
`x86_64-w64-mingw32-gcc/g++` wrappers match the names in DXVK's `build-win64.txt`, so the
upstream cross file works unchanged. DXVK's README warns about win32-thread mingw builds;
llvm-mingw uses winpthreads and builds fine.

## 2. Get the source

```sh
cd "$HOME/Projects"
git clone --branch v3.2 --recurse-submodules https://github.com/doitsujin/dxvk dxvk-o2g
cd dxvk-o2g
git switch -c o2g/main
git remote rename origin upstream
git remote set-url --push upstream DISABLED-no-push   # guard: the fork is never pushed
printf 'build.*/\nout/\n' >> .git/info/exclude        # keep build output out of git status
```

Submodules pulled: `include/native/directx`, `include/spirv`, `include/vulkan` (1.4.363),
`subprojects/dxbc-spirv`, `subprojects/libdisplay-info`.

## 3. Linux (DXVK-native)

```sh
cd "$HOME/Projects/dxvk-o2g"
nice -n 10 meson setup --buildtype release --prefix "$PWD/out/native" -Dbuild_id=false build.native
nice -n 10 ninja -C build.native -j 12 install
```

Result (wall 1 min 03 s at `-j 12`, 24 threads):
`out/native/lib/libdxvk_{d3d8,d3d9,d3d10core,d3d11,dxgi}.so` plus headers in
`out/native/include/dxvk/` (a Windows-free copy of the D3D/DXGI headers for native apps).
Meson found WSI back ends SDL3, SDL2, GLFW, XCB and Wayland.

A native app must set `DXVK_WSI_DRIVER` (`SDL3`, `SDL2`, `GLFW`, ...); DXVK throws
"DXVK_WSI_DRIVER environment variable unset" otherwise (`src/wsi/wsi_platform.cpp`).

## 4. Windows 64-bit DLLs (cross build)

```sh
cd "$HOME/Projects/dxvk-o2g"
export PATH="$HOME/Projects/toolchains/llvm-mingw-20261202/bin:$PATH"
nice -n 10 meson setup --cross-file build-win64.txt --buildtype release \
  --prefix "$PWD/out/win64" -Dbuild_id=false build.win64
nice -n 10 ninja -C build.win64 -j 12 install
```

Result (wall 39 s): `out/win64/bin/{d3d8,d3d9,d3d10core,d3d11,dxgi}.dll`.
A 32-bit build uses `build-win32.txt` the same way (`i686-w64-mingw32-*` is also in
llvm-mingw); it is needed only for 32-bit games.

Rebuild after a change: `nice -n 10 ninja -C build.win64 install` (same for `build.native`).

## 5. Using the build

**Anti-cheat:** read the [warning](../README.md#warning) before you put these DLLs into any game. In short:

- A game with anti-cheat may refuse to start or kick you, not only ban you.
- This applies to single-player games with an online part too.
- Open2GPU is not tested with any game that has anti-cheat, and no anti-cheat vendor has approved it.
- Vanguard, Ricochet and EA Javelin have no Linux support; on Linux, use Open2GPU only with games without anti-cheat.

- **Proton/Wine:** put our `d3d11.dll` and `dxgi.dll` next to the game's `.exe` and set
  `WINEDLLOVERRIDES="d3d11,dxgi=n"`, or copy them into the prefix's
  `drive_c/windows/system32`. Proton Experimental ships its own DXVK (3.1.1-based); with
  Proton set `PROTON_USE_WINED3D=0` (default) and override as above, or point Proton at a
  custom DXVK later (packaging is the link builder's task).
- **Windows:** put the two DLLs next to the game's `.exe`.
- **Check which DXVK ran:** `DXVK_LOG_LEVEL=info DXVK_LOG_PATH=<dir>` writes
  `<exe>_d3d11.log` / `<exe>_dxgi.log`; the first line shows the DXVK version.

## 6. Proof run: a D3D11 program through our build (W2)

`tools/d3d11smoke/` in this repo: a tiny headless D3D11 program (offscreen render, no window,
no swap chain), built for Windows with llvm-mingw and for Linux against DXVK-native. Details
and the full result table: `tools/d3d11smoke/README.md`.

What is on the PC for running D3D11 titles (read-only look): Steam with **Proton
Experimental** (Wine 11, its own DXVK 3.1.1-based), Steam Linux Runtime, gamescope 3.17,
MangoHud. **No system Wine**, no Lutris/Heroic. Proton's `files/bin/wine` works as a plain
Wine with a private prefix; no install needed.

How it was run (headless, nothing on screen):
```sh
# private prefix, once (no display, so no Wine dialogs can appear)
env -u DISPLAY -u WAYLAND_DISPLAY WINEPREFIX=<prefix> WINEDEBUG=-all \
  WINEDLLOVERRIDES="mscoree=d;mshtml=d;winemenubuilder.exe=d" "<proton>/files/bin/wine" wineboot -i
# test, pinned to GPU1, inside headless gamescope
WINE="<proton>/files/bin/wine" WINEPREFIX=<prefix> DXVK_DLLS="$HOME/Projects/dxvk-o2g/out/win64/bin" \
  GPU_PCI=pci-<GPU1 id> tools/d3d11smoke/run-wine.sh --frames 300 --loops 2048 --size 2560x1440
```

Result: the DXVK log shows `DXVK: v3.2` / `Build: x86_64 clang 23.1.7` (our build, not
Proton's 3.1.1). 300 frames at 2560x1440: **2.63 ms GPU per frame, 378 fps, every pixel
correct, image hash `1542b8199cf29783`**. The native Linux build gives the same hash on GPU0
and GPU1, same GPU time.

Problems found on the way:
- With no display at all, Wine stalls during DXVK's Vulkan/DXGI start-up (also with Wine's
  `null` graphics driver). Fix: run inside `gamescope --backend headless`.
- Wine's `d3dcompiler_47` needs Proton's `lib/vkd3d/x86_64-windows/libvkd3d*.dll`, which plain
  `wine` does not put in the prefix; the run script copies them next to the exe.
- Wine's background services keep gamescope alive after the test; the script stops the
  prefix's wineserver. gamescope 3.17 then sometimes segfaults on shutdown (harmless).
- One native run of 13 crashed in DXVK's texture init; not reproduced in 10 repeats.

## 7. Not done / not checked

- No 32-bit build was made (not needed for the first titles).
- No debug build (`--buildtype debugoptimized`) yet; it will be needed for P2 work.
- The present path (swap chain) is not tested yet; d3d11smoke renders offscreen only.
- `DXVK_HUD` not used (no swap chain to draw it on); frame times come from the test's own
  timestamp queries and the DXVK log.
- Not checked on Windows.
