# Shipping Open2GPU on Linux: packaging options

Status: a recommendation, plus two drafts in `tools/app/packaging/`: the Arch PKGBUILD and the
AppImage recipe (an AppDir is built and tested; no `.AppImage` file has been made). Nothing is published. Every outside claim names its source, or
says "unverified". Most sources are community pages, not official documentation, so a claim marked
"source" is still worth re-checking before a release.

## What has to be shipped

Open2GPU is several pieces, and each one has different needs:

| Piece | What it is | What it needs at run time |
|---|---|---|
| Desktop app (`tools/app`) | Python and PySide6, drawn by Qt's software renderer | Python 3.11+, PySide6, read access to sysfs, NVML (`libnvidia-ml.so.1`, part of the host driver) for live GPU load, permission to start games and their processes |
| Render build | A modified DXVK: Windows DLLs (`d3d11.dll`, `dxgi.dll`) | Copied or linked into the game's Wine or Proton setup (next to the game's `.exe`, or into the prefix). Packaging only has to put the files somewhere the app can find them. |
| Native Vulkan layer (planned, P5) | An implicit Vulkan layer: a `.so` plus a JSON manifest (on Windows a `.dll`, see [below](#the-vulkan-layers-file-names-and-registration-linux-and-windows)) | The Vulkan loader must find the manifest in a layer folder (for example `/usr/share/vulkan/implicit_layer.d`, or the same folder under `~/.local/share`). Inside a sandbox it must be inside that sandbox. On Windows it finds it through the registry. |
| Helpers | gamescope (hidden runs), Wine or Proton | They come from the system or from Steam; Open2GPU does not ship them |
| GPU access | Both GPUs, through the host NVIDIA driver | `/dev/nvidia*` and `/dev/dri/*`, and the user-space driver libraries that exactly match the kernel module |

## Options

| | Arch PKGBUILD (done, draft) | AppImage | Flatpak |
|---|---|---|---|
| App installed with a menu entry and icon | ✓ | — (the user runs the file; a separate tool can add a menu entry) | ✓ |
| Uses the host NVIDIA driver directly | ✓ | ✓ (unverified: drivers are normally not bundled) | — (needs a matching GL extension, see below) |
| Can install a system-wide implicit Vulkan layer | ✓ (`/usr/share/vulkan/implicit_layer.d`) | — (it cannot install files outside itself; a first-run step could copy a manifest into `~/.local/share/vulkan/implicit_layer.d`) | — (layers come as Flatpak extensions, and they work only for other Flatpak apps) |
| Can place the render build's DLLs into any game or prefix folder | ✓ | ✓ | — (only folders the sandbox was given) |
| Can start Steam's or a system Wine, and gamescope | ✓ | ✓ | — (they are outside the sandbox) |
| Reads sysfs and starts NVML | ✓ | ✓ | Partly (unverified) |
| Works on other distributions | — (Arch only) | untested: designed to (needs FUSE 2, or an extract-and-run fallback); not run on another distribution yet | untested: designed to; no run yet |
| Updates | pacman / the AUR | by hand, or a separate update tool | flatpak update |

### Arch PKGBUILD

This is done as a draft (`tools/app/packaging/PKGBUILD`). It installs the app under
`/usr/lib/open2gpu`, with a menu entry and an icon, and its tests run `package()` in a temporary
folder. It is native, so nothing stands between Open2GPU and the GPUs, the Vulkan loader or the
games. A later `open2gpu-layer` package can install the Vulkan layer's manifest into
`/usr/share/vulkan/implicit_layer.d`. That folder is where the Vulkan loader looks for system-wide
implicit layers (unverified here; see the Vulkan loader documentation). The render-build DLLs
could ship in `/usr/lib/open2gpu/dxvk/` for the app to point at. Publishing to the AUR is a
separate decision; nothing has been published.

### AppImage

One file that runs on most distributions. On the host it needs FUSE 2 (`libfuse2`; on Ubuntu
24.04 and later the package is `libfuse2t64`). Without FUSE it can run with
`--appimage-extract-and-run` (source: [AppImage docs, FUSE](https://docs.appimage.org/user-guide/troubleshooting/fuse.html),
[AppImageKit wiki](https://github.com/AppImage/AppImageKit/wiki/FUSE)).

AppImages normally use the host's graphics driver and do not bundle it. That is what Open2GPU
needs, because the driver's user-space libraries must match the kernel module (unverified: we
found no AppImage page that states this).

An AppImage cannot install a Vulkan layer system-wide. A first-run step in the app could copy the
layer manifest into the user's own layer folder, pointing at the `.so` inside the extracted
AppImage, but that path changes when the AppImage moves. A per-user install step is more robust
than running the layer from inside the image (design idea, untested).

Bundling Python and PySide6 makes the file large (estimate, not measured).

### Flatpak

This is the most sandboxed option, and the sandbox works against what Open2GPU does.

- **NVIDIA driver:** apps reach the NVIDIA driver through an `org.freedesktop.Platform.GL.nvidia-<version>`
  extension. Its version must match the host driver exactly. After a driver update, apps lose GPU
  acceleration until the matching extension is installed (sources:
  [Flathub forum](https://discourse.flathub.org/t/how-are-flatpak-graphics-drivers-handled/4668),
  [Fedora discussion](https://discussion.fedoraproject.org/t/nvidia-flatpak-opengl-error-after-every-driver-update/182187),
  [using host NVIDIA driver with Flatpak](https://tingping.github.io/2018/08/26/flatpak-host-extensions.html)).
  The app itself draws in software, but its live data uses NVML. Whether `libnvidia-ml` is inside
  that extension is unverified.
- **Vulkan layers:** they ship as `org.freedesktop.Platform.VulkanLayer.*` extensions (gamescope
  and MangoHud exist), and their branch must match the app's runtime version (sources:
  [Universal Blue forum](https://universal-blue.discourse.group/t/gamescope-with-flatpak-vs-layered/11319),
  [GOverlay README](https://raw.githubusercontent.com/benjamimgois/goverlay/main/README.md)).
  Such a layer applies only to Flatpak apps such as Flatpak Steam, not to games run by the host.
  We found no current, official description of how a layer is declared as an extension point
  (unverified).
- **Games, Wine, gamescope and prefixes** live outside the sandbox. The app would need broad
  filesystem access and permission to run host commands. That removes most of the point of the
  sandbox, and Flathub's review may not accept it (unverified).
- **sysfs and process control:** reading the PCI tree, and finding and stopping a game's process
  group, are limited inside the sandbox (unverified; not tried).

## AppImage recipe (built as an AppDir; the AppImage file itself not made here)

`tools/app/packaging/appimage.sh OUT_DIR` builds the app from the checkout into a new, empty folder.
It downloads, installs and publishes nothing.

```sh
tools/app/packaging/appimage.sh /tmp/o2g-appimage            # makes /tmp/o2g-appimage/AppDir
/tmp/o2g-appimage/AppDir/AppRun --version                    # Open2GPU <version>
/tmp/o2g-appimage/AppDir/AppRun                              # the window, as the AppImage would start it

# with appimagetool and an AppImage runtime file already on the machine (offline):
APPIMAGETOOL=/path/to/appimagetool APPIMAGE_RUNTIME=/path/to/runtime-x86_64 \
    tools/app/packaging/appimage.sh /tmp/o2g-appimage        # also makes Open2GPU-<version>-x86_64.AppImage
```

What the AppDir holds (the same layout as the Arch package, under `usr/`):

| Path | What |
|---|---|
| `AppRun` | The starter. It runs `usr/lib/open2gpu/app/open2gpu` with Python 3.11+ and PySide6 from the host (`python3` on `PATH`, or `$OPEN2GPU_PYTHON`). Without them it exits 127 and says what to install. A Python bundled at `usr/bin/python3` would be used first. |
| `open2gpu.desktop`, `open2gpu.svg`, `.DirIcon` | The menu entry (`Exec=open2gpu`), the icon it names and the icon link appimagetool expects at the top. |
| `usr/lib/open2gpu/app` | `o2gapp/`, `qml/`, the icon and the `open2gpu` starter. |
| `usr/lib/open2gpu/bench/o2gbench` | The NVML sampler the app shares with the bench runner. |
| `usr/lib/open2gpu/build-info` | Name, version, the source commit (`+changes` if `tools/app` or `tools/bench` had uncommitted edits), architecture, `python=host`. |
| `usr/bin/open2gpu`, `usr/share/...` | A link to the starter, the menu entry, the icon in `hicolor`, the license. |

The script stops with exit 1 if a file in the AppDir holds a personal path: the home folder, the checkout
folder, the user name as a path part or before an `@`, or the host name. It never writes over an existing
AppDir (exit 2). Python writes no bytecode into it (the starter turns bytecode off).

The AppImage step runs only when appimagetool is found (`$APPIMAGETOOL` or on `PATH`) and
`$APPIMAGE_RUNTIME` names a local runtime file: without `--runtime-file`, appimagetool downloads the
runtime (source: appimagetool's CLI reference, `--runtime-file` / `APPIMAGETOOL_RUNTIME_FILE`). It is called
as `ARCH=x86_64 VERSION=<version> appimagetool --no-appstream --runtime-file <runtime> AppDir <out>.AppImage`.
`ARCH` is needed because the AppDir holds no compiled library to guess it from. `--no-appstream`: there is
no AppStream metadata yet.

Tested (`test/test_backend.py`, `TestAppImage`, in a temporary home): the layout and the menu entry
(validated with `desktop-file-validate` when installed), no tests, caches or bytecode inside, no personal
path inside, the refusal when one is planted, `AppRun --version`, the window started through `AppRun`
offscreen with the stop file set and NVML replaced by a stand-in that refuses (no driver call), `AppRun`
without PySide6, and the appimagetool step with a stand-in tool (never called without a runtime file; the
exact arguments otherwise).

Not run here: appimagetool and `mksquashfs` are not installed on the build machine, so no `.AppImage`
file was made, and starting it through FUSE or `--appimage-extract-and-run` is untested. The image is
"thin": it needs the host's Python 3.11+ and PySide6. A self-contained image (Python and PySide6's own Qt
inside) needs a PySide6 wheel and a relocatable Python. Neither is on this machine offline, so that is a
later step, and its size is not measured.

## The Vulkan layer's file names and registration (Linux and Windows)

The layer has one name, `VK_LAYER_OPEN2GPU_afr`, and one switch, `OPEN2GPU_AFR=1` (off by
default; `DISABLE_OPEN2GPU_AFR=1` turns it off), on both systems. Only the library's file name
and the way the Vulkan loader finds the manifest differ.

| | Linux | Windows |
|---|---|---|
| Library file | `libVkLayer_open2gpu_afr.so` | `VkLayer_open2gpu_afr.dll` (no `lib`) |
| Manifest | `layer/VkLayer_open2gpu_afr.json`, format 1.0.0 | made from the Linux one by `layer/windows/layer_registry.py`: format 1.2.1, plus `library_arch` |
| `library_path` | bare file name: the loader opens it through the library search path, so a package puts the `.so` in a library folder (or writes an absolute path) | `.\VkLayer_open2gpu_afr.dll`: relative to the manifest's own folder (a bare name would be searched on the system path) |
| How the loader finds the manifest | a file in an `implicit_layer.d` folder (`/usr/share/vulkan/...`, `~/.local/share/vulkan/...`) | a registry value: name = the manifest's absolute path, data = DWORD 0 |
| 32-bit programs | not built yet; a 32-bit `.so` would need its own manifest file name in the same folder [unverified] | own folder `<dir>\32\` with a 32-bit DLL and `library_arch` "32", registered under `WOW6432Node` |

**Build name on Windows.** With a MinGW toolchain (GCC or llvm-mingw's clang), CMake puts a `lib`
prefix on shared libraries (its `Platform/Windows-GNU.cmake`; MSVC and clang-cl add none), so the
current target (`add_library(VkLayer_open2gpu_afr SHARED ...)`, no `PREFIX` set) would build
`libVkLayer_open2gpu_afr.dll`. A Windows build must set `PREFIX ""` on that target (`if(WIN32)`)
or the manifests' `library_path` will not match. The layer has not been built for Windows yet; the
source already exports its entry points with `__declspec(dllexport)` on `_WIN32`.

**Registry keys** (Khronos Vulkan-Loader, `docs/LoaderLayerInterface.md`, "Windows Layer
Discovery"):

| Programs | Key, under `HKEY_LOCAL_MACHINE` or `HKEY_CURRENT_USER` |
|---|---|
| 64-bit | `SOFTWARE\Khronos\Vulkan\ImplicitLayers` |
| 32-bit on 64-bit Windows | `SOFTWARE\WOW6432Node\Khronos\Vulkan\ImplicitLayers` |

`HKEY_LOCAL_MACHINE` needs administrator rights and covers every user. `HKEY_CURRENT_USER` needs
none, but the loader skips it for programs that run as administrator. When `VK_IMPLICIT_LAYER_PATH`
is set, the loader uses it instead of the registry (ignored for programs that run as
administrator).

**The script** `layer/windows/layer_registry.py` (Python 3.11+, standard library only):

```
layer_registry.py install   --dir "C:\Program Files\Open2GPU\layer" [--scope user|machine] [--arch 64|32|both] [--apply]
layer_registry.py uninstall --dir "C:\Program Files\Open2GPU\layer" [--scope user|machine] [--arch 64|32|both] [--apply]
layer_registry.py show
```

- Without `--apply` it only prints the plan: the manifest text and every registry value it would
  set or delete. Nothing is written. This is the default.
- With `--apply` it writes on Windows only (exit 3 elsewhere). It first checks that every DLL is
  in place; if one is missing it writes nothing (exit 2). `--dir` must be an absolute path with a
  drive or a share (exit 2 otherwise).
- It opens the keys in the 64-bit registry view, so the `WOW6432Node` value lands where 32-bit
  programs look, whichever Python (32- or 64-bit) runs the script.
- `uninstall` deletes only its own two values and the manifests it wrote. It never deletes a key,
  another program's value, or the DLLs. `show` only reads.

Status: tested on Linux only, with a fake registry and a fake file system
(`layer/tests/test_layer_registry.py`: the dry run makes no write call; the exact values
with `--apply`; refusals; uninstall; and, from the script's syntax tree, every write sits in one
function that `main()` reaches only after the dry-run branch has returned). It has never run on
Windows, and no registry has been written.

## Recommendation

1. **Now:** keep the Arch PKGBUILD as the reference package for the app. The test machine runs
   Arch, and the native package has no sandbox in the way.
2. **Next, for other distributions:** an AppImage of the app. It runs on the host driver, so the
   GPUs, Wine and the games are reachable. The Vulkan layer is installed per user by an explicit
   step in the app, and that step can also remove it.
3. **Not now:** Flatpak. It needs a matching NVIDIA GL extension, layers only reach Flatpak apps,
   and the games are outside the sandbox. Revisit it only for a Flatpak-Steam-only setup, as a
   `VulkanLayer` extension.
4. **Ship the render build (DXVK DLLs) as files.** For every option, the app points at them; the
   package does not copy them into game folders. That keeps the "never change Steam's files" rule
   in the app.

Every option stays unpublished until the project owner decides. Nothing in this note costs money.

## Sources

- [AppImage docs: FUSE](https://docs.appimage.org/user-guide/troubleshooting/fuse.html)
- [AppImageKit wiki: FUSE](https://github.com/AppImage/AppImageKit/wiki/FUSE)
- [Flathub forum: how Flatpak graphics drivers are handled](https://discourse.flathub.org/t/how-are-flatpak-graphics-drivers-handled/4668)
- [Fedora discussion: NVIDIA/Flatpak OpenGL error after every driver update](https://discussion.fedoraproject.org/t/nvidia-flatpak-opengl-error-after-every-driver-update/182187)
- [Using host NVIDIA driver with Flatpak](https://tingping.github.io/2018/08/26/flatpak-host-extensions.html)
- [Universal Blue forum: gamescope with Flatpak](https://universal-blue.discourse.group/t/gamescope-with-flatpak-vs-layered/11319)
- [GOverlay README (MangoHud VulkanLayer extension)](https://raw.githubusercontent.com/benjamimgois/goverlay/main/README.md)
