# Binary releases: what one would need (not made)

Open2GPU publishes source only. No fork DLLs, no compiled Vulkan layer and no bundled app (AppImage with
Python and Qt) have been released. Whether one is ever made is decided separately; this list is the preparation, so
that nothing is missed if it ever is. The components and their licences are in [THIRD-PARTY.md](../THIRD-PARTY.md).

## Before any binary

- [ ] The decision to release this binary, and where it is published, is written down (who decided, when).
- [ ] `scripts/release-check.sh` passes on the exact commit: build, tests, app tests, docs, the private-data
      scan, the SPDX check and the source tarball with `SHA256SUMS`.
- [ ] The binary is built from that commit by a script in this repository, and the build log records the
      commit, the toolchain (name and version) and the build options.
- [ ] `SHA256SUMS` lists every file of the release.
- [ ] Nothing that may not travel is in it: no game file, no NVIDIA driver file (NVML included), no Wine or
      Proton, no Steam file, nothing from a user's machine (home paths, names, e-mail addresses).
- [ ] The release text carries the anti-cheat warning and says what Open2GPU is not (the README's sections).

## Fork DLLs (DXVK: `d3d11.dll`, `dxgi.dll`; vkd3d-proton: `d3d12.dll`, `d3d12core.dll`)

- [ ] Each fork's `LICENSE`/`COPYING` beside the DLLs, unchanged.
- [ ] `NOTICE` of this repository.
- [ ] The licence text of every component compiled into the DLLs (THIRD-PARTY.md, "Compiled into the fork
      DLLs"), including a written-out notice file for the code whose notice lives only in source file
      headers (glslang-spirv's `SpvBuilder.*`, bc-decoder).
- [ ] `COPYING.MinGW-w64-runtime.txt` from mingw-w64 (the runtime is linked statically; the fork checkouts
      do not carry this file, it has to be added from upstream).
- [ ] vkd3d-proton (LGPL-2.1-or-later): the complete corresponding source of exactly this build, from the
      same place as the DLLs (not only a link to upstream); every changed vkd3d-proton file carries a notice
      that it was changed and when (section 2b of the LGPL 2.1); no terms that forbid changing the DLL or
      looking into it for debugging.
- [ ] DXVK (zlib): the DLLs say they are an altered version (the version resource "Open2GPU (DXVK fork)"),
      and the zlib notice stays in the source.
- [ ] Vulkan-Headers: used under the MIT option; the MIT text goes with the binary.

## Bundled app (AppImage with Python and PySide6/Qt)

- [ ] Python's PSF licence text.
- [ ] Qt and PySide6 under the LGPL-3.0: the licence text; a written offer, from us, for the source of the
      exact Qt and PySide6 versions bundled; the Qt libraries stay separate shared libraries that a user can
      replace; the release says it uses Qt.
- [ ] Every Qt module the app loads is available under the LGPL (not GPL-only): checked module by module
      (QtCore, QtGui, QtQml, QtQuick, QtQuick.Controls.Basic, QtQuick.Dialogs, QtNetwork).
- [ ] The AppImage runtime and any other bundled tool: its licence checked and its text included.
- [ ] `tools/app/packaging/appimage.sh` copies all of the above into the image.

## Compiled Vulkan layer (`.so`)

- [ ] Vulkan-Headers under the MIT option: the MIT text with the binary.
- [ ] Built against the system's libraries only, nothing linked statically that is not listed in THIRD-PARTY.md.

## After

- [ ] The release and its `SHA256SUMS` are checked once more from the published copy (download, compare).
- [ ] THIRD-PARTY.md says which releases exist and what each contains.
