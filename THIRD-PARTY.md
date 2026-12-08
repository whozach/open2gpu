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
| [vkd3d-proton](https://github.com/HansKristian-Work/vkd3d-proton) | LGPL-2.1-or-later | A fork branch with Open2GPU changes (Direct3D 12). Our changes to it are LGPL-2.1-or-later, like the files they change. Section 2b of the LGPL 2.1 asks that every changed file carries a notice that it was changed and the date of the change: the changed files do not carry dated notices yet, and they must before any build is distributed (none is). The complete corresponding source of any build would be offered from the same place as the build. |

A change, and its patch, is under the licence of the file it touches: DXVK's files are zlib, vkd3d-proton's
own files LGPL-2.1-or-later, and a file of a bundled project keeps that project's licence (for example
dxil-spirv inside vkd3d-proton is MIT). Each fork keeps its upstream `LICENSE` and bundled licence files
unchanged.

## Compiled into the fork DLLs

This applies if and when the fork DLLs are distributed; none are (see
[docs/release-binaries.md](docs/release-binaries.md)). Checked on the build trees with a linker map of each
DLL (DXVK fork, DXVK 3.2 base: `d3d11.dll`, `dxgi.dll`; vkd3d-proton fork: `d3d12core.dll`, `d3d12.dll`;
64-bit; the 32-bit link lines were read, no map made). To be checked again on the exact commit of any
release.

| Component | In | SPDX | Upstream | Notice to ship with a binary |
|---|---|---|---|---|
| Open2GPU frame link (`src/o2g_link`, this project's code copied into the DXVK fork) | `d3d11.dll`, static | MIT | this repository | this repository's [`LICENSE`](LICENSE) |
| dxbc-spirv | `d3d11.dll`, `dxgi.dll`; `d3d12core.dll` (through dxil-spirv), static | MIT | [github.com/doitsujin/dxbc-spirv](https://github.com/doitsujin/dxbc-spirv) | its `LICENSE` |
| libdisplay-info (DXVK's copy; reads the display data, EDID) | `dxgi.dll` only, static | MIT | [github.com/doitsujin/libdisplay-info](https://github.com/doitsujin/libdisplay-info), a fork of [gitlab.freedesktop.org/emersion/libdisplay-info](https://gitlab.freedesktop.org/emersion/libdisplay-info) | its `LICENSE` |
| OpenVR API header (`include/openvr/openvr.hpp`; the runtime is loaded at run time if present, not shipped) | DXVK DLLs | BSD-3-Clause | [github.com/ValveSoftware/openvr](https://github.com/ValveSoftware/openvr) | its `LICENSE` (beside the header) |
| SHA-1 (Steve Reid, `src/util/sha1`) | DXVK DLLs, static | LicenseRef-PublicDomain | (from OpenBSD's `sha1.c`) | none needed |
| dxil-spirv | `d3d12core.dll`, static | MIT | [github.com/HansKristian-Work/dxil-spirv](https://github.com/HansKristian-Work/dxil-spirv) | its `LICENSE.MIT` |
| bc-decoder (LLVM bitcode reader, Baldur Karlsson; in dxil-spirv's `third_party`) | `d3d12core.dll`, static | MIT | bundled in dxil-spirv | the notice from the file header, written out |
| glslang SPIR-V builder (`SpvBuilder.cpp`, in dxil-spirv's `third_party`) | `d3d12core.dll`, static | BSD-3-Clause | [github.com/KhronosGroup/glslang](https://github.com/KhronosGroup/glslang) | the notice from the file headers, written out (no separate file in the tree) |
| MD5 (Alexander Peslyak, `libs/vkd3d-shader/3rdparty/md5`) | `d3d12core.dll`, static | LicenseRef-PublicDomain (with permissive fallback terms in the file header) | [openwall.info](http://openwall.info/wiki/people/solar/software/public-domain-source-code/md5) | none needed |
| LLVM runtimes of the llvm-mingw toolchain: libc++, libc++abi, libunwind, compiler-rt builtins | libc++, libc++abi and libunwind in `d3d11.dll`, `dxgi.dll`, `d3d12core.dll`; compiler-rt builtins in all DLLs; static | Apache-2.0 WITH LLVM-exception | [github.com/llvm/llvm-project](https://github.com/llvm/llvm-project), built by [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) | none required: the LLVM exception waives the notice for code embedded in a binary. LLVM's `LICENSE.TXT` may be shipped anyway |
| MinGW-w64 runtime (CRT startup and helpers: `dllcrt2.o`, `crtbegin.o`/`crtend.o`, `libmingw32.a`, `libmingwex.a`, UCRT stubs) | all DLLs, static | several notices, no single SPDX id (BSD-style mingw-w64 notice, getopt, gdtoa, parts of the math library and others; see the file) | [mingw-w64.org](https://www.mingw-w64.org/) | `COPYING.MinGW-w64-runtime.txt`, from the toolchain's `share/mingw32/` folder or upstream; the fork checkouts do not carry it |

Headers only (declarations, constants and inline code compiled in):

| Component | In | SPDX | Upstream | Notice to ship with a binary |
|---|---|---|---|---|
| Vulkan-Headers | both forks | Apache-2.0 OR MIT, used under MIT | [github.com/KhronosGroup/Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | the MIT text |
| SPIRV-Headers | both forks (and dxil-spirv's own copy) | MIT (Khronos; the exceptions listed in its `LICENSE` are not compiled in) | [github.com/KhronosGroup/SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers) | its `LICENSE` |
| mingw-w64 headers (Windows API, Direct3D) | both forks, Windows builds | mingw-w64 header notices (not checked file by file) | [mingw-w64.org](https://www.mingw-w64.org/) | see "Open points" |
| mingw-directx-headers (`include/native/directx`) | DXVK native (Linux) builds only; not in the Windows DLLs | as its `COPYING.MinGW-w64.txt` | [github.com/Joshua-Ashton/mingw-directx-headers](https://github.com/Joshua-Ashton/mingw-directx-headers) | its `COPYING.MinGW-w64.txt`, for a native build only |

Not in the DLLs: SPIRV-Cross and SPIRV-Tools (in dxil-spirv's tree, used only by its command-line and test
tools; no object of theirs is in the linker maps). No GCC runtime (libgcc, libstdc++) and no winpthreads:
the DLLs are built with llvm-mingw (clang, libc++), not GCC. The UCRT and the Windows system DLLs are
imported at run time, not shipped.

## Used at build time or run time (not shipped here)

| Software | Licence | How it is used |
|---|---|---|
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | Apache-2.0 or MIT; Open2GPU uses them under the MIT option | Build time: the layer and the render core include the system's Vulkan headers (`vulkan/vulkan.h`, `vulkan/vk_layer.h`). A compiled layer contains code from them; its MIT text goes with any compiled layer. |
| Vulkan loader | Apache-2.0 | Run time: loaded from the system. |
| [PySide6 / Qt for Python](https://doc.qt.io/qtforpython/) | LGPL-3.0, GPL, or a commercial licence from The Qt Company | Run time: the desktop app uses the system's or the user's PySide6; it is not bundled. If an AppImage ever bundles it: the LGPL-3.0 text, a written offer from us for the source of the bundled Qt and PySide6, Qt kept as replaceable shared libraries, only modules available under the LGPL, and a line saying the app uses Qt. |
| Python | PSF licence | Run time for the app, the bench runner and the scripts. |
| NVIDIA Management Library (NVML) | NVIDIA driver licence | Run time: read through the driver's library, when present, for GPU load and temperatures. Not shipped. |
| Wine / Proton | LGPL-2.1-or-later (Wine) | Run time: the app starts games with the user's Wine or Proton. Not shipped. |
| [gamescope](https://github.com/ValveSoftware/gamescope) | BSD-2-Clause, with parts under BSD-3-Clause and a ReShade licence (as listed by the Arch package) | Run time, optional: the app and the bench start the user's gamescope for hidden (headless) runs. Not shipped. |
| [MangoHud](https://github.com/flightlessmango/MangoHud) | MIT | Run time, optional: the bench can read a game's frame times from MangoHud's log (`--frames mangohud`). Not shipped. |
| [SDL3](https://github.com/libsdl-org/SDL) | zlib | Build and run time, optional: the native D3D11 test program's window (`tools/d3d11smoke/build.sh --swapchain`). Not shipped. DXVK's native SDL2 and GLFW window back ends are zlib as well (same row). |
| glslc ([shaderc](https://github.com/google/shaderc)) | Apache-2.0 | Build time: compiles the test programs' own shaders to SPIR-V. The output is Open2GPU's shader code; glslc is not shipped. |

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
  (some come from Wine or vkd3d), whether its AUTHORS file has to travel with a binary, the mingw-w64
  header files one by one (the runtime notice has a section on headers and IDLs imported from Wine), and
  which of the Qt modules the app loads are GPL-only.
- The changed vkd3d-proton files carry `Open2GPU:` code comments but no dated change notice yet; adding
  them is a step before any build is distributed.
