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
| [vkd3d-proton](https://github.com/HansKristian-Work/vkd3d-proton) | LGPL-2.1-or-later | A fork branch with Open2GPU changes (Direct3D 12). Our changes to it are LGPL-2.1-or-later, like the files they change; the source of any build is offered with it. |

Patches of DXVK files are under zlib; patches of vkd3d-proton files are under LGPL-2.1-or-later. Each fork
keeps its upstream `LICENSE` and bundled licence files unchanged.

## Used at build time or run time (not shipped here)

| Software | Licence | How it is used |
|---|---|---|
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | Apache-2.0 or MIT | Build time: the layer and the render core include the system's Vulkan headers (`vulkan/vulkan.h`, `vulkan/vk_layer.h`). A compiled layer contains code from them. |
| Vulkan loader | Apache-2.0 | Run time: loaded from the system. |
| [PySide6 / Qt for Python](https://doc.qt.io/qtforpython/) | LGPL-3.0, GPL, or a commercial licence from The Qt Company | Run time: the desktop app uses the system's or the user's PySide6; it is not bundled. |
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

- Binary releases (fork DLLs, an AppImage that bundles Python or PySide6) are not covered here. They are
  not made; if they ever are, each needs its own notices and licence texts, and this file grows with them.
  What a binary release needs is listed in [docs/release-binaries.md](docs/release-binaries.md).
