#!/usr/bin/env bash
# App and bench tests, CPU only, as CI runs them (.github/workflows/app-tests.yml).
#
#   tools/ci/app-tests.sh            # with python3
#   PYTHON=/path/to/venv/bin/python tools/ci/app-tests.sh
#
# Offscreen Qt with the software renderer (no window, no GPU), the Vulkan loader pointed at no driver,
# a temporary HOME and XDG folders. Exit 1 if any test fails, if PySide6 cannot load (O2G_REQUIRE_QT=1:
# a missing library such as libEGL would otherwise skip every Qt test and still pass), or if a test skips
# for a reason not in ALLOWED_SKIPS below (test.run prints a "skipped:" line for each skip).
#   O2G_REQUIRE_QT=0 tools/ci/app-tests.sh     # a machine without Qt: Qt tests skip, the rest run
# SPDX-License-Identifier: MIT
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
PY=${PYTHON:-python3}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/o2g-app-tests.XXXXXX")
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$TMP/home" "$TMP/run" && chmod 700 "$TMP/run"

export QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software PYTHONDONTWRITEBYTECODE=1
export PYTHONFAULTHANDLER=1     # a crash in a test prints the Python stack (which test, which line)
export VK_DRIVER_FILES=/nonexistent VK_ICD_FILENAMES=/nonexistent VK_LOADER_LAYERS_DISABLE='~all~'
export HOME="$TMP/home" XDG_CONFIG_HOME="$TMP/c" XDG_STATE_HOME="$TMP/s" XDG_DATA_HOME="$TMP/d"
export XDG_RUNTIME_DIR="$TMP/run"
export O2G_REQUIRE_QT=${O2G_REQUIRE_QT:-1}
unset O2G_GPU_GUARD O2G_GPU_STOP_FILE O2G_FORK_SRC
# Skips that are expected here: the render build's source is not checked out; desktop-file-validate
# (desktop-file-utils) is optional.
ALLOWED_SKIPS='O2G_FORK_SRC not set|desktop-file-validate not installed'
[ "$O2G_REQUIRE_QT" = 1 ] || ALLOWED_SKIPS="$ALLOWED_SKIPS|PySide6 cannot load"
# The render core's shared title profile cases must run once they are in the tree (O2G_TITLE_CASES is not used here).
unset O2G_TITLE_CASES
[ -f "$ROOT/core/profile/cases/expected.tsv" ] || ALLOWED_SKIPS="$ALLOWED_SKIPS|no shared title profile cases"

"$PY" -c 'import sys, PySide6; print("python", sys.version.split()[0], "PySide6", PySide6.__version__)' \
    || echo "PySide6 not importable: the Qt tests will skip"
fail=0
echo "== app tests"
(cd "$ROOT/tools/app" && "$PY" -m test.run) 2>&1 | tee "$TMP/app.log"
[ "${PIPESTATUS[0]}" -eq 0 ] || fail=1
bad=$(grep '^skipped: ' "$TMP/app.log" | grep -Ev ": ($ALLOWED_SKIPS)" || true)
if [ -n "$bad" ]; then
    echo "app-tests: unexpected skips:"; echo "$bad"; fail=1
fi
echo "app-tests: $(grep -c '^skipped: ' "$TMP/app.log") skipped (allowed: $ALLOWED_SKIPS)"
echo "== bench tests"
(cd "$ROOT/tools/bench" && "$PY" -m unittest discover -s tests) 2>&1 | tee "$TMP/bench.log"
[ "${PIPESTATUS[0]}" -eq 0 ] || fail=1
# no skip allowed: the NVML policy tests need a C++ compiler for the fake NVML library
if grep -q 'skipped=' "$TMP/bench.log"; then echo "bench tests: unexpected skips"; fail=1; fi
[ $fail -eq 0 ] && echo "app-tests: PASS" || echo "app-tests: FAIL"
exit $fail
