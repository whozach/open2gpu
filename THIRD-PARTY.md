# Third-party software and licences

Open2GPU's own code in this repository is under the [MIT licence](LICENSE). This repository contains no
copied or vendored third-party code: there is no `third_party/` or `vendor/` folder, and every code file says
`SPDX-License-Identifier: MIT` (checked by `scripts/spdx-headers.py`). The parts below are used, built
against or changed by Open2GPU, but they are not in this repository and keep their own licences. Their
licence texts are not copied here; read them at the links or in the installed packages.

## Upstream projects of the forks

Open2GPU changes two upstream projects in separate fork branches. Those changes are not in this
repository; they are published, if at all, as fork branches or as a patch series in `patches/`
(see [patches/README.md](patches/README.md)).

| Project | Licence | What Open2GPU does with it |
|---|---|---|
| [DXVK](https://github.com/doitsujin/dxvk) | zlib | A fork branch with Open2GPU changes (Direct3D 9/10/11). Changed and new files stay under DXVK's zlib licence; altered files are marked as altered. |
| [vkd3d-proton](https://github.com/HansKristian-Work/vkd3d-proton) | LGPL-2.1-or-later | A fork branch with Open2GPU changes (Direct3D 12). Our changes to it are LGPL-2.1-or-later, like the files they change; every changed file carries a notice that it was changed and the date of the change (section 2b of the LGPL 2.1); the complete corresponding source of any build is offered from the same place as the build. |

A change, and its patch, is under the licence of the file it touches: DXVK's files are zlib, vkd3d-proton's
own files LGPL-2.1-or-later, and a file of a bundled project keeps that project's licence (for example
dxil-spirv inside vkd3d-proton is MIT). Each fork keeps its upstream `LICENSE` and bundled licence files
unchanged.

## Compiled into the fork DLLs

Only relevant if the fork DLLs are ever released (none are; see [docs/release-binaries.md](docs/release-binaries.md)).
Read from the licence files and build files of the fork checkouts (DXVK 3.2 base, vkd3d-proton base) and
from strings in locally built DLLs; to be checked again on the exact commit of any release.

| Component | In | SPDX | Upstream | Notice to ship with a binary |
|---|---|---|---|---|
| dxbc-spirv | DXVK DLLs, static | MIT | [github.com/doitsujin/dxbc-spirv](https://github.com/doitsujin/dxbc-spirv) | its `LICENSE` |
| libdisplay-info | DXVK DLLs, static | MIT | [gitlab.freedesktop.org/emersion/libdisplay-info](https://gitlab.freedesktop.org/emersion/libdisplay-info) | its licence file |
| OpenVR headers (`openvr.h`) | DXVK (`dxvk_openvr.cpp`) | BSD-3-Clause | [github.com/ValveSoftware/openvr](https://github.com/ValveSoftware/openvr) | its notice |
| mingw-directx-headers | DXVK build (headers) | MinGW-w64 notices | in the DXVK tree, with `COPYING.MinGW-w64.txt` | `COPYING.MinGW-w64.txt` |
| SPIRV-Headers | both forks (headers) | Khronos MIT-style text | [github.com/KhronosGroup/SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers) | its `LICENSE` |
| Vulkan-Headers | both forks (headers) | Apache-2.0 OR MIT, used under MIT | [github.com/KhronosGroup/Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | the MIT text |
| dxil-spirv | vkd3d-proton DLL, static | MIT | [github.com/HansKristian-Work/dxil-spirv](https://github.com/HansKristian-Work/dxil-spirv) | its `LICENSE.MIT` |
| glslang SPIR-V builder (`SpvBuilder.*`, compiled by dxil-spirv) | vkd3d-proton DLL, static | BSD-3-Clause | [github.com/KhronosGroup/glslang](https://github.com/KhronosGroup/glslang) | the notice from the file headers, written out (no separate file in the tree) |
| bc-decoder (`llvm_*.h`, in dxil-spirv's `third_party`) | vkd3d-proton DLL, static | MIT | bundled in dxil-spirv | the notice from the file headers, written out |
| MinGW-w64 runtime (CRT) | all DLLs, linked statically | several permissive notices (see the file) | [mingw-w64.org](https://www.mingw-w64.org/) | `COPYING.MinGW-w64-runtime.txt` from upstream; the fork checkouts do not carry it |
| llvm-mingw compiler runtime (libc++abi, libunwind) | all DLLs, linked statically | Apache-2.0 WITH LLVM-exception | [github.com/mstorsjo/llvm-mingw](https://github.com/mstorsjo/llvm-mingw) | none required for code embedded in object form (the LLVM exception); listed for completeness |

Not compiled into the DLLs: SPIRV-Cross and SPIRV-Tools (bundled in dxil-spirv's tree, used only by its
command-line and test tools). The Windows DLLs are built with llvm-mingw (clang), not GCC, so no GCC runtime
is in them. The UCRT is a Windows system library, imported, not shipped.

## Used at build time or run time (not shipped here)

| Software | Licence | How it is used |
|---|---|---|
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | Apache-2.0 or MIT; Open2GPU uses them under the MIT option | Build time: the layer and the render core include the system's Vulkan headers (`vulkan/vulkan.h`, `vulkan/vk_layer.h`). A compiled layer contains code from them; its MIT text goes with any compiled layer. |
| Vulkan loader | Apache-2.0 | Run time: loaded from the system. |
| [PySide6 / Qt for Python](https://doc.qt.io/qtforpython/) | LGPL-3.0, GPL, or a commercial licence from The Qt Company | Run time: the desktop app uses the system's or the user's PySide6; it is not bundled. If an AppImage ever bundles it: the LGPL-3.0 text, a written offer from us for the source of the bundled Qt and PySide6, Qt kept as replaceable shared libraries, only modules available under the LGPL, and a line saying the app uses Qt. |
| Python | PSF licence | Run time for the app, the bench runner and the scripts. |
| NVIDIA Management Library (NVML) | NVIDIA driver licence | Run time: read through the driver's library, when present, for GPU load and temperatures. Not shipped. |
| Wine / Proton | LGPL-2.1-or-later (Wine) | Run time: the app starts games with the user's Wine or Proton. Not shipped. |

Not affiliated with NVIDIA, AMD, Khronos, Valve or Microsoft, nor with the DXVK or vkd3d-proton projects;
product names belong to their owners.

## Project artwork

| File | Where it comes from | Licence |
|---|---|---|
| `tools/app/packaging/open2gpu.svg` (the app icon, also the window and menu icon) | Written by hand as SVG code for this project, in the commit that added the app window (2026-12-06): a rounded square with two rounded bars and a bridge, in the app's own colours. No image generator, font, clip art, icon set or other picture was used or traced. | MIT, like the rest of the repository (the file says so). |

Not checked: whether a similar mark is registered by someone else (part of the project name check, not done
here).

## Open points

- Binary releases (fork DLLs, an AppImage that bundles Python or PySide6) are not made. The components a
  DLL would carry are listed above; what each kind of release needs is in
  [docs/release-binaries.md](docs/release-binaries.md).
- Not checked yet: the licence of every file in vkd3d-proton's own `libs/`, `include/` and `programs/`
  (some come from Wine or vkd3d), whether its AUTHORS file has to travel with a binary, and which of the Qt
  modules the app loads are GPL-only.
