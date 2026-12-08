#!/usr/bin/env bash
# Build the Open2GPU app as an AppDir from this checkout, and as an AppImage when appimagetool and an
# AppImage runtime file are already on this machine. Nothing is downloaded, installed or published.
#
#   tools/app/packaging/appimage.sh OUT_DIR
#   APPIMAGETOOL=/path/to/appimagetool APPIMAGE_RUNTIME=/path/to/runtime-x86_64 tools/app/packaging/appimage.sh OUT_DIR
#
# OUT_DIR must be missing or empty; the script writes only there:
#   OUT_DIR/AppDir                          runnable as OUT_DIR/AppDir/AppRun (what the AppImage runs)
#   OUT_DIR/Open2GPU-<version>-<arch>.AppImage   only with appimagetool and a runtime file
# appimagetool downloads its runtime when it is not given one, so the AppImage step runs only with
# APPIMAGE_RUNTIME set (offline). The image is "thin": Python 3.11+ and PySide6 come from the host
# (docs/packaging.md, AppImage recipe). Exit 1 if the AppDir holds a personal path (home folder,
# checkout folder, user name or host name).
# SPDX-License-Identifier: MIT
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
tools=$(cd "$here/../.." && pwd)
repo=$(cd "$tools/.." && pwd)
out=${1:?usage: appimage.sh OUT_DIR}
arch=${ARCH:-x86_64}

if [[ -e "$out" && -n "$(ls -A "$out")" ]]; then
  echo "appimage: $out is not empty; give a new or empty folder" >&2
  exit 2
fi
mkdir -p "$out"
out=$(cd "$out" && pwd)
ver=$(sed -n 's/^VERSION = "\(.*\)"$/\1/p' "$tools/app/o2gapp/brand.py")
[[ -n "$ver" ]] || { echo "appimage: no VERSION in o2gapp/brand.py" >&2; exit 1; }

dir="$out/AppDir"
lib="$dir/usr/lib/open2gpu"
install -d "$lib/app" "$lib/bench" "$dir/usr/bin" "$dir/usr/share/applications" \
           "$dir/usr/share/icons/hicolor/scalable/apps" "$dir/usr/share/licenses/open2gpu"
# the same layout as the Arch package: app/ next to bench/ (the NVML sampler the app shares with the bench)
cp -r --no-preserve=ownership "$tools/app/o2gapp" "$tools/app/qml" "$lib/app/"
install -Dm644 "$here/open2gpu.svg" "$lib/app/packaging/open2gpu.svg"
install -m755 "$tools/app/open2gpu" "$lib/app/open2gpu"
cp -r --no-preserve=ownership "$tools/bench/o2gbench" "$lib/bench/"
find "$dir" -name '__pycache__' -prune -exec rm -rf {} +
find "$lib" -type f -name '*.py' -exec chmod 644 {} +
ln -s ../lib/open2gpu/app/open2gpu "$dir/usr/bin/open2gpu"

sed 's|@EXEC@|open2gpu|' "$here/open2gpu.desktop.in" > "$dir/open2gpu.desktop"
install -m644 "$dir/open2gpu.desktop" "$dir/usr/share/applications/open2gpu.desktop"
install -m644 "$here/open2gpu.svg" "$dir/open2gpu.svg"
install -m644 "$here/open2gpu.svg" "$dir/usr/share/icons/hicolor/scalable/apps/open2gpu.svg"
ln -s open2gpu.svg "$dir/.DirIcon"
install -m644 "$repo/LICENSE" "$dir/usr/share/licenses/open2gpu/LICENSE"
install -m644 "$repo/NOTICE" "$dir/usr/share/licenses/open2gpu/NOTICE"
install -m644 "$repo/THIRD-PARTY.md" "$dir/usr/share/licenses/open2gpu/THIRD-PARTY.md"

commit=$(git -C "$repo" rev-parse --short=12 HEAD 2>/dev/null || echo unknown)
if [[ "$commit" != unknown && -n "$(git -C "$repo" status --porcelain -- tools/app tools/bench 2>/dev/null)" ]]; then
  commit="$commit+changes"
fi
printf 'name=Open2GPU\nversion=%s\ncommit=%s\narch=%s\npython=host\n' "$ver" "$commit" "$arch" > "$lib/build-info"

cat > "$dir/AppRun" <<'EOF'
#!/bin/sh
# Starts Open2GPU from this AppDir (inside an AppImage: from its mount). Python 3.11+ with PySide6 comes
# from the host: python3 on PATH, or $OPEN2GPU_PYTHON. A Python bundled at usr/bin/python3 wins if present.
here=$(dirname "$(readlink -f "$0")")
py=${OPEN2GPU_PYTHON:-}
if [ -z "$py" ] && [ -x "$here/usr/bin/python3" ]; then py="$here/usr/bin/python3"; fi
py=${py:-python3}
if ! "$py" -c 'import sys, PySide6; sys.exit(sys.version_info < (3, 11))' 2>/dev/null; then
  echo "Open2GPU needs Python 3.11 or newer with PySide6 (Qt 6 for Python): install your distribution's" \
       "pyside6 package, or set OPEN2GPU_PYTHON to a Python that has it. Tried: $py" >&2
  exit 127
fi
exec "$py" "$here/usr/lib/open2gpu/app/open2gpu" "$@"
EOF
chmod 755 "$dir/AppRun"

if command -v desktop-file-validate >/dev/null; then desktop-file-validate "$dir/open2gpu.desktop"; fi

# no personal path may travel in the image: home, checkout, the user name as a path part or before an @,
# the host name (a bare user name such as "runner" or "root" is also an ordinary word, so not alone)
user=$(id -un)
host=$(uname -n)
pats=("$HOME" "$repo" "/$user/" "$user@")
[[ "$host" == localhost* ]] || pats+=("$host")
for p in "${pats[@]}"; do
  [[ -n "$p" && "$p" != / && "$p" != // && "$p" != @ ]] || continue
  hit=$(grep -rIlF -- "$p" "$dir" || true)
  if [[ -n "$hit" ]]; then
    echo "appimage: a personal path or name is in the AppDir:" >&2
    echo "$hit" | sed "s|^$dir/||" >&2
    exit 1
  fi
done
echo "appimage: AppDir ready: $dir (Open2GPU $ver, $commit)"

tool=${APPIMAGETOOL:-$(command -v appimagetool || true)}
if [[ -z "$tool" ]]; then
  echo "appimage: no AppImage file made: appimagetool is not installed (set APPIMAGETOOL)"
  exit 0
fi
if [[ -z "${APPIMAGE_RUNTIME:-}" || ! -f "${APPIMAGE_RUNTIME}" ]]; then
  echo "appimage: no AppImage file made: set APPIMAGE_RUNTIME to a local runtime file" \
       "(appimagetool would download one otherwise)"
  exit 0
fi
img="$out/Open2GPU-$ver-$arch.AppImage"
ARCH="$arch" VERSION="$ver" "$tool" --no-appstream --runtime-file "$APPIMAGE_RUNTIME" "$dir" "$img"
echo "appimage: $img"
