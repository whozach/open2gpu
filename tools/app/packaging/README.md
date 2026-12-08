# Packaging notes (draft)

Nothing here is published. The files make a local package or a per-user install from this checkout.

| File | What it is |
|---|---|
| `open2gpu.svg` | The app icon (also shown in the window's rail). |
| `open2gpu.desktop.in` | Menu entry template; `@EXEC@` is replaced by the command that starts the app. |
| `PKGBUILD` | Draft Arch Linux package, built from this checkout (no download). |
| `appimage.sh` | Builds an AppDir from this checkout, and an AppImage when appimagetool and a runtime file are on the machine (`docs/packaging.md`, AppImage recipe). |
| `windows-dryrun.py` | Windows packaging dry run: lists the files a one-folder Windows build would hold, checks them (notices present, SPDX on every code file, text only, no home path or e-mail) and writes `MANIFEST.json`, `FILES.txt`, `SHA256SUMS` and `LICENSES.md` to a new folder outside the checkout. Builds, downloads and publishes nothing (`docs/app-windows.md` section 3). |

## Per-user install (no package, no root)

`tools/app/install.sh` puts a menu entry, the icon and `~/.local/bin/open2gpu` in the user's home, all
pointing at this folder. `install.sh --uninstall` removes exactly those three files (the command link only
if it points at this folder).

It refuses, and writes nothing, when: it runs as root; PySide6 is missing; something that is not a link
already sits at `~/.local/bin/open2gpu`; or this folder's path holds a quote, backtick, dollar sign, backslash
or newline (a menu entry cannot point at it reliably). `XDG_DATA_HOME` and `OPEN2GPU_BIN_DIR` move the
targets. It does not check `GPU_STOP`: it touches no GPU and starts nothing, and the app itself refuses GPU
runs while that file is set.

Tested in a temporary home (`test/test_backend.py`, `TestInstall`): the three files and their contents,
the menu entry validated, the command run through the link, uninstall, folders with spaces and `&`/`%`,
each refusal, and `PKGBUILD`'s `prepare` and `package` into a temporary package folder (no `makepkg`, no
install). The real home is checked to be unchanged.

## Arch package (draft)

```sh
cd tools/app/packaging
makepkg -f                    # makes open2gpu-app-<version>-1-any.pkg.tar.zst here
# to keep the checkout clean: BUILDDIR=/tmp/b PKGDEST=/tmp/out makepkg -f
```

Installing the result (`pacman -U`) needs root and is a system change: do it only on a machine where that
is wanted. Building does not install anything.

What the package contains:

- `/usr/lib/open2gpu/app`: `o2gapp/`, `qml/`, the icon and the `open2gpu` starter.
- `/usr/lib/open2gpu/bench/o2gbench`: the NVML sampler the app shares with the bench runner. The app finds
  it as the `bench` folder next to `app`, the same layout as `tools/` in the repo.
- `/usr/bin/open2gpu` (a link to the starter), `/usr/share/applications/open2gpu.desktop`, the icon in
  `hicolor/scalable/apps`, and the license.

Dependencies: `python` (3.11 or newer) and `pyside6`. Optional: `gamescope` (hidden runs and the smoke
test), `wine` or a Proton build (Windows games), `nvidia-utils` (live GPU data through NVML). The DXVK
build with two-GPU rendering is not part of this package; Settings points at it.

Rules for this draft:

- `pkgver` must equal `VERSION` in `o2gapp/brand.py`; `prepare()` stops the build otherwise, and a unit
  test checks it too.
- `url` stays empty until the project has a public home. No owner names, private paths or hosts here.
- User data is never in the package: profiles, settings and runs live in the XDG folders
  (`~/.config/open2gpu`, `~/.local/state/open2gpu`, `~/.local/share/open2gpu`) and survive removal.

Not done yet: a `-git` variant that builds from a tagged release, `.SRCINFO`, and a man page.
