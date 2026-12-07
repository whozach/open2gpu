#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Install the Open2GPU app for the current user only (no root): a menu entry, the icon and a
# `open2gpu` command in ~/.local/bin. Everything points at this folder, so run it again if the
# folder moves. `./install.sh --uninstall` removes exactly those three files.
set -euo pipefail
# Writes only these three files in the user's home; reads no GPU and starts nothing, so GPU_STOP does
# not matter here (it stops GPU runs, which the app itself refuses while the file is set).
here="$(cd "$(dirname "$0")" && pwd)"
data="${XDG_DATA_HOME:-$HOME/.local/share}"
bin="${OPEN2GPU_BIN_DIR:-$HOME/.local/bin}"
desk="$data/applications/open2gpu.desktop"
icon="$data/icons/hicolor/scalable/apps/open2gpu.svg"
link="$bin/open2gpu"
exec_path="$here/open2gpu"

if [[ ${EUID:-$(id -u)} -eq 0 ]]; then
  echo "run this as your own user, not root: it installs for one user only" >&2
  exit 1
fi

if [[ "${1:-}" == "--uninstall" ]]; then
  rm -f "$desk" "$icon"
  # only our own link: a link or file of the same name that points elsewhere stays
  if [[ -L "$link" && "$(readlink "$link")" == "$exec_path" ]]; then rm -f "$link"; fi
  echo "removed menu entry, icon and $link (profiles and runs are kept)"
  exit 0
fi

case "$exec_path" in
  *[\"\`\$\\]*|*$'\n'*)
    echo "this folder's path contains a quote, backtick, dollar sign, backslash or newline; a menu entry" \
         "cannot point at it reliably. Move the folder and run the installer again." >&2
    exit 1;;
esac
if [[ -e "$link" && ! -L "$link" ]]; then
  echo "$link exists and is not a link; not replacing it. Move it away and run the installer again." >&2
  exit 1
fi
py="$(command -v python3 || echo python3)"                # the launcher runs with this one (env python3)
"$py" -c 'import PySide6' 2>/dev/null || {
  echo "PySide6 (Qt 6 for Python) is needed by $py: install your distribution's pyside6 package," \
       "or run the installer with a Python that has it first on PATH" >&2; exit 1; }

mkdir -p "$(dirname "$desk")" "$(dirname "$icon")" "$bin"
[[ -x "$exec_path" ]] || chmod +x "$exec_path"
install -m 0644 "$here/packaging/open2gpu.svg" "$icon"
tpl="$(cat "$here/packaging/open2gpu.desktop.in")"
val="\"${exec_path//%/%%}\""                       # desktop entry: quoted argument, % doubled
printf '%s\n' "${tpl//@EXEC@/"$val"}" > "$desk.tmp"
mv "$desk.tmp" "$desk"
ln -sfn "$exec_path" "$link"
if command -v desktop-file-validate >/dev/null; then desktop-file-validate "$desk"; fi
echo "installed: menu entry 'Open2GPU', icon, $link"
