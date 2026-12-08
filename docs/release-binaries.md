# Binary releases: what one would need (not made)

Open2GPU publishes source only. No fork DLLs, no compiled Vulkan layer and no bundled app (AppImage with
Python and Qt) have been released. Whether one is ever made is decided separately; this list is the preparation, so
that nothing is missed if it ever is. The components and their licences are in [THIRD-PARTY.md](../THIRD-PARTY.md).

## Before any binary

- [ ] The decision to release this binary, and where it is published, is written down (who decided, when).
- [ ] `scripts/release-check.sh` passes on the exact commit: build, tests, app tests, docs, the private-data
      scan, the SPDX check and the source tarball with `SHA256SUMS`. It checks the source tarball only: no
      step of it builds, scans or tests a binary, so the binary checks below need their own script.
- [ ] The binary is built from that commit by a script in this repository, and the build log records the
      commit, the toolchain (name and version) and the build options.
- [ ] `SHA256SUMS` lists every file of the release. A 32-bit DLL set is a separate archive with its own
      hashes and its own (i686) runtime notice files.
- [ ] Each archive is opened after it is made and really holds `LICENSE`, `NOTICE`, `THIRD-PARTY.md` and the
      licence files listed below (a script lists the archive and fails on a missing file).
- [ ] No build path, build user or host name is inside a binary: built with `-ffile-prefix-map` (or the
      same option of the toolchain), and the binaries are searched for home paths and the build machine's
      names before release.
- [ ] Signing is decided and written in the release text: signed, or "not signed" (on Windows an unsigned
      file brings a SmartScreen warning).
- [ ] Nothing that may not travel is in it: no game file, no NVIDIA driver file (NVML included), no Wine or
      Proton, no Steam file, nothing from a user's machine (home paths, names, e-mail addresses).
- [ ] The release text carries the anti-cheat warning and says what Open2GPU is not (the README's sections).

## Fork DLLs (DXVK: `d3d11.dll`, `dxgi.dll`; vkd3d-proton: `d3d12.dll`, `d3d12core.dll`)

- [ ] Each fork's `LICENSE`/`COPYING` beside the DLLs, unchanged.
- [ ] `NOTICE` of this repository, and this repository's `LICENSE` (MIT): the DXVK `d3d11.dll` contains
      Open2GPU's own frame-link code (`src/o2g_link`, MIT).
- [ ] The licence text of every component compiled into the DLLs (THIRD-PARTY.md, "Compiled into the fork
      DLLs"), including a written-out notice file for the code whose notice lives only in source file
      headers (glslang-spirv's `SpvBuilder.*`, bc-decoder).
- [ ] `COPYING.MinGW-w64-runtime.txt` (the runtime is linked statically; the fork checkouts do not carry
      this file: take it from the toolchain's `share/mingw32/` folder or from upstream).
- [ ] LLVM's `LICENSE.TXT` (libc++, libc++abi, libunwind and compiler-rt are linked statically; the LLVM
      exception needs no notice, shipping the text anyway costs nothing).
- [ ] vkd3d-proton (LGPL-2.1-or-later): the complete corresponding source of exactly this build, from the
      same place as the DLLs (not only a link to upstream); every changed vkd3d-proton file carries a notice
      that it was changed and when (section 2b of the LGPL 2.1; not done yet: the changed files have
      code comments only); no terms that forbid changing the DLL or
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
- [ ] Qt's own third-party notices, PySide6/shiboken notices, Python's bundled notices: to check on the
      exact versions at build time, and their texts included.
- [ ] The AppImage runtime and any other bundled tool: its licence checked and its text included.
- [ ] No font is bundled today: the app asks for the Inter font and falls back to the system's font. If a
      font is ever bundled, its licence text goes with it (Inter: SIL Open Font License 1.1).
- [ ] `tools/app/packaging/appimage.sh` copies all of the above into the image.

## Compiled Vulkan layer (`.so`)

- [ ] This repository's `LICENSE` (MIT) and `NOTICE`: the layer is Open2GPU's own code.
- [ ] Its JSON manifest (`layer/VkLayer_open2gpu_afr.json`) in the same archive, with the library path it
      names matching where the `.so` is installed.
- [ ] The commit the layer reports (`O2G_SOURCE_COMMIT`, written at build time) is the release commit, not
      `unknown` (a build from the source tarball takes it from the tarball's `COMMIT` file).
- [ ] Vulkan-Headers under the MIT option: the MIT text with the binary.
- [ ] Built against the system's libraries only, nothing linked statically that is not listed in THIRD-PARTY.md.

## After

- [ ] The release and its `SHA256SUMS` are checked once more from the published copy (download, compare).
- [ ] THIRD-PARTY.md says which releases exist and what each contains.
