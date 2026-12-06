#!/usr/bin/env bash
# Install the Open2GPU app for the current user only (no root): a menu entry, the icon and a
# `open2gpu` command in ~/.local/bin. Everything points at this folder, so run it again if the
# folder moves. `./install.sh --uninstall` removes exactly those three files.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
data="${XDG_DATA_HOME:-$HOME/.local/share}"
bin="${OPEN2GPU_BIN_DIR:-$HOME/.local/bin}"
desk="$data/applications/open2gpu.desktop"
icon="$data/icons/hicolor/scalable/apps/open2gpu.svg"
link="$bin/open2gpu"

if [[ "${1:-}" == "--uninstall" ]]; then
  rm -f "$desk" "$icon"
  [[ -L "$link" ]] && rm -f "$link"
  echo "removed menu entry, icon and $link (profiles and runs are kept)"
  exit 0
fi

python3 -c 'import PySide6' 2>/dev/null || { echo "PySide6 (Qt 6 for Python) is needed: install your distribution's pyside6 package" >&2; exit 1; }
mkdir -p "$(dirname "$desk")" "$(dirname "$icon")" "$bin"
chmod +x "$here/open2gpu"
install -m 0644 "$here/packaging/open2gpu.svg" "$icon"
exec_path="$here/open2gpu"
sed "s|@EXEC@|\"${exec_path//|/\\|}\"|" "$here/packaging/open2gpu.desktop.in" > "$desk.tmp"
mv "$desk.tmp" "$desk"
ln -sfn "$exec_path" "$link"
command -v desktop-file-validate >/dev/null && desktop-file-validate "$desk"
echo "installed: menu entry 'Open2GPU', icon, $link"
