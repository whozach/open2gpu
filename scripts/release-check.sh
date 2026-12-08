#!/usr/bin/env bash
# Open2GPU release check: one command, from a clean checkout in a temporary folder.
#
#   scripts/release-check.sh [--ref REF] [--repo DIR] [--out DIR] [--steps a,b,c]
#
# Steps (all CPU only; PASS or FAIL each, exit 1 if any fails):
#   clone    clean clone of the repo at REF (default HEAD; uncommitted changes are not part of a release)
#   build    afrtest and core with CMake + Ninja (Release)
#   ctest    every CTest test of that build
#   app      the desktop app's tests: python3 -m test.run (offscreen Qt, fake GPUs, home guard)
#   bench    the bench runner's tests
#   docs     tools/afrtest/test_docs.py against the fresh afrtest
#   scan     scripts/prepush-scan.sh --history in the clone (with this repo's private blocklist, if any)
#   licence  every code file has an SPDX tag (scripts/spdx-headers.py); patches/ passes
#            scripts/check-patches.py
#   tarball  git archive of REF: <out>/open2gpu-<describe>.tar.gz, with a COMMIT file (REF's full hash,
#            which the layer build reads when there is no .git) and without the export-ignore paths
#            (.gitattributes); fails if LICENSE, NOTICE, THIRD-PARTY.md, README.md or COMMIT is missing,
#            or a CI, test-result or private-notes path is in it; writes <out>/SHA256SUMS
#   leaks    the tarball's files searched for home paths, e-mail addresses, the local user and host
#            names, the private blocklist, and patent or legal wording (only the approved EMA sentence
#            and the checkers' own rule lines may name it)
#            and TODO- or TODO( placeholders in README, CONTRIBUTING, SECURITY and the .github forms
#
# No step touches a GPU: the Vulkan loader is pointed at no driver, Qt draws in software offscreen,
# and the app and bench tests use fake GPU data. Each step below says whether it needs a GPU (none
# does); if one ever does, the check refuses to run it while GPU_STOP is set ($O2G_GPU_STOP_FILE, or
# GPU_STOP in the folder above $O2G_GPU_GUARD's folder, as the app finds it).
#
# Everything is written under the output folder (default: a new folder in /tmp), which is kept:
# logs/<step>.log, build/, src/, the tarball. Nothing is published or pushed.
# SPDX-License-Identifier: MIT
set -u
REPO=$(git rev-parse --show-toplevel 2>/dev/null) || { echo "release-check: run inside the repo (or use --repo)"; exit 2; }
REF=HEAD
OUT=""
STEPS="clone,build,ctest,app,bench,docs,scan,licence,tarball,leaks"
while [ $# -gt 0 ]; do
  case "$1" in
    --ref) REF=$2; shift 2 ;;
    --repo) REPO=$(cd "$2" && git rev-parse --show-toplevel) || exit 2; shift 2 ;;
    --out) OUT=$2; shift 2 ;;
    --steps) STEPS=$2; shift 2 ;;
    -h|--help) sed -n '2,31p' "$0"; exit 0 ;;
    *) echo "release-check: unknown option $1"; exit 2 ;;
  esac
done

# step name -> needs a GPU (1) or not (0)
declare -A GPU=([clone]=0 [build]=0 [ctest]=0 [app]=0 [bench]=0 [docs]=0 [scan]=0 [licence]=0 [tarball]=0 [leaks]=0)
IFS=, read -r -a SEL <<< "$STEPS"
for s in "${SEL[@]}"; do
  [ -n "${GPU[$s]+x}" ] || { echo "release-check: unknown step '$s'"; exit 2; }
done

stop=""
if [ -n "${O2G_GPU_STOP_FILE:-}" ]; then stop=$O2G_GPU_STOP_FILE
elif [ -n "${O2G_GPU_GUARD:-}" ] && [ "$O2G_GPU_GUARD" != none ]; then
  stop="$(cd "$(dirname "$(readlink -f "$O2G_GPU_GUARD")")/.." 2>/dev/null && pwd)/GPU_STOP"
fi
if [ -n "$stop" ] && [ -e "$stop" ]; then
  for s in "${SEL[@]}"; do
    if [ "${GPU[$s]}" = 1 ]; then echo "release-check: GPU_STOP is set and step '$s' needs a GPU: refused"; exit 3; fi
  done
  echo "release-check: GPU_STOP is set; every selected step is CPU only, so the check runs"
fi

SHA=$(git -C "$REPO" rev-parse --verify -q "$REF^{commit}") || { echo "release-check: no such ref '$REF'"; exit 2; }
DESC=$(git -C "$REPO" describe --always --dirty=-dirty "$SHA" 2>/dev/null || echo "${SHA:0:7}")
[ -n "$OUT" ] || OUT=$(mktemp -d /tmp/o2g-release.XXXXXX)
mkdir -p "$OUT/logs"
OUT=$(cd "$OUT" && pwd)
SRC=$OUT/src BUILD=$OUT/build TAR=$OUT/open2gpu-$DESC.tar.gz
BLOCKLIST="$(git -C "$REPO" rev-parse --path-format=absolute --git-common-dir)/info/scan-blocklist"

# CPU only, for every step
export VK_DRIVER_FILES=/nonexistent/o2g-none.json VK_ICD_FILENAMES=/nonexistent/o2g-none.json
export VK_LOADER_LAYERS_DISABLE='~all~' QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software
export PYTHONDONTWRITEBYTECODE=1

echo "release-check: $DESC ($SHA) -> $OUT"
declare -A RES
fail=0
want() { [[ ",$STEPS," == *",$1,"* ]]; }
needs() { for d in "$@"; do [ "${RES[$d]:-}" = FAIL ] && return 1; done; return 0; }
run() { # run NAME DEPENDS... -- COMMAND...
  local name=$1; shift
  local deps=()
  while [ "$1" != -- ]; do deps+=("$1"); shift; done; shift
  want "$name" || return 0
  if ! needs "${deps[@]}"; then RES[$name]=SKIP; printf '%-8s SKIP (needs %s)\n' "$name" "${deps[*]}"; fail=1; return; fi
  local t0=$SECONDS
  if ( "$@" ) >"$OUT/logs/$name.log" 2>&1; then          # a subshell: a step's cd stays in the step
    RES[$name]=PASS; printf '%-8s PASS (%ss)\n' "$name" $((SECONDS - t0))
  else
    RES[$name]=FAIL; fail=1
    printf '%-8s FAIL (%ss, log: %s)\n' "$name" $((SECONDS - t0)) "$OUT/logs/$name.log"
    tail -n 8 "$OUT/logs/$name.log" | sed 's/^/         | /'
  fi
}

step_clone() {
  rm -rf "$SRC"
  git clone -q --no-hardlinks "$REPO" "$SRC" && git -C "$SRC" -c advice.detachedHead=false checkout -q "$SHA" \
    && git -C "$SRC" status --porcelain | { ! grep -q .; } && echo "clean checkout of $SHA"
}
step_build() {
  rm -rf "$BUILD"
  nice -n 19 cmake -S "$SRC/tools/afrtest" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    && nice -n 19 cmake --build "$BUILD" -j "$(nproc)"
}
step_ctest() { nice -n 19 ctest --test-dir "$BUILD" --output-on-failure --timeout 1800; }
step_app() { cd "$SRC/tools/app" && nice -n 19 python3 -m test.run; }
step_bench() { cd "$SRC/tools/bench" && nice -n 19 python3 -m unittest discover -s tests; }
step_docs() { nice -n 19 python3 "$SRC/tools/afrtest/test_docs.py" "$BUILD/afrtest"; }
step_scan() {
  [ -r "$BLOCKLIST" ] && mkdir -p "$SRC/.git/info" && cp "$BLOCKLIST" "$SRC/.git/info/scan-blocklist"
  cd "$SRC" && nice -n 19 bash scripts/prepush-scan.sh --history
}
step_licence() {
  cd "$SRC" && python3 scripts/spdx-headers.py --repo "$SRC" && python3 scripts/check-patches.py --repo "$SRC"
}
# files a release tarball must hold, and paths it must not (export-ignore in .gitattributes)
MUST_SHIP="LICENSE NOTICE THIRD-PARTY.md README.md COMMIT"
NOT_SHIPPED='^[^/]+/(\.github/|testing/)|/\.git(ignore|attributes)$|/(results|private)/'
step_tarball() {
  local p="open2gpu-$DESC/" list f bad
  rm -f "$TAR" "$OUT/SHA256SUMS"
  git -C "$SRC" archive --format=tar.gz --prefix="$p" --add-virtual-file="${p}COMMIT:$SHA"$'\n' -o "$TAR" "$SHA" \
    || return 1
  list=$(tar -tzf "$TAR") || return 1
  for f in $MUST_SHIP; do
    grep -qxF "$p$f" <<< "$list" || { echo "missing from the tarball: $f"; return 1; }
  done
  [ "$(tar -xzOf "$TAR" "${p}COMMIT")" = "$SHA" ] || { echo "COMMIT in the tarball is not $SHA"; return 1; }
  bad=$(grep -E "$NOT_SHIPPED" <<< "$list" | grep -v "/$" | head -10)
  [ -z "$bad" ] || { echo "in the tarball but must not ship:"; echo "$bad"; return 1; }
  (cd "$OUT" && sha256sum "$(basename "$TAR")" > SHA256SUMS) || return 1
  echo "$TAR: $(grep -vc '/$' <<< "$list") files, $(du -h "$TAR" | cut -f1), commit $SHA"
  cat "$OUT/SHA256SUMS"
}

# leaks: every text file of the tarball; prints each hit as file:line: label
step_leaks() {
  local x=$OUT/tarcheck
  rm -rf "$x" && mkdir -p "$x" && tar -xzf "$TAR" -C "$x" || return 1
  local root="$x/open2gpu-$DESC"
  # the two checkers carry the patterns themselves
  local skip=(-not -path "$root/scripts/prepush-scan.sh" -not -path "$root/scripts/release-check.sh")
  local files; files=$(mktemp)
  find "$root" -type f "${skip[@]}" -print0 > "$files"
  local rc=0
  hits() { # LABEL REGEX [FLAGS]: grep the files, minus allowed lines
    local label=$1 rx=$2 flags=${3:-} allow=${4:-}
    local h
    h=$(xargs -0 grep -InHE $flags -e "$rx" < "$files" 2>/dev/null)
    [ -n "$allow" ] && h=$(printf '%s\n' "$h" | grep -vE "$allow")
    h=$(printf '%s\n' "$h" | grep -v '^$')
    if [ -n "$h" ]; then
      echo "LEAK $label:"; printf '%s\n' "$h" | head -n 10 | sed "s|^$root/||" | cut -c1-200; rc=1
    fi
  }
  local noreply='[0-9]+\+[A-Za-z0-9-]+@users\.noreply\.github\.com'
  hits "home path" '(/home/[a-z_][a-z0-9_-]*/|/Users/[A-Za-z0-9_-]+/|C:\\Users\\)'
  hits "e-mail address" '[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}' "" "$noreply"
  # patent or legal wording: only the approved EMA sentence, the docs checker's own rule lines and the
  # license text itself
  hits "patent or legal wording" 'patent|infring|lawsuit' -i \
    '/LICENSE:[0-9]+:|third-party patent|patent or legal wording|patent\|infring|assertIn\("patent", self\.b\.pacerNote\("ema"\)\)'
  # placeholders in the public front files (README, CONTRIBUTING, SECURITY, the .github forms): none may ship
  local pub
  # (read from the clean clone: the .github forms are public on the forge but not in the tarball)
  pub=$(find "$SRC" -maxdepth 1 -type f \( -name 'README*' -o -name 'CONTRIBUTING*' -o -name 'SECURITY*' \) 2>/dev/null
        [ -d "$SRC/.github" ] && find "$SRC/.github" -type f -not -path '*/workflows/*')
  if [ -n "$pub" ]; then
    local ph
    ph=$(xargs -d '\n' grep -InHE 'TODO(-[A-Z]|\()' <<< "$pub" 2>/dev/null)
    if [ -n "$ph" ]; then
      echo "LEAK placeholder in a public file:"; printf '%s\n' "$ph" | head -n 10 | sed "s|^$SRC/||" | cut -c1-200; rc=1
    fi
  fi
  local w
  for w in "$(id -un)" "$(hostname 2>/dev/null)" "$(git -C "$REPO" config user.name 2>/dev/null)"; do
    [ ${#w} -ge 3 ] && hits "local identity" "\\b$w\\b"
  done
  if [ -r "$BLOCKLIST" ]; then
    local lbl rx
    while IFS=$'\t' read -r lbl rx; do
      case "$lbl" in ''|\#*) continue ;; esac
      hits "blocklist: $lbl" "$rx"
    done < "$BLOCKLIST"
  else
    echo "note: no private blocklist at $BLOCKLIST (name checks skipped)"
  fi
  rm -f "$files"
  [ $rc -eq 0 ] && echo "no private strings in $(tar -tzf "$TAR" | grep -vc '/$') files"
  return $rc
}

run clone -- step_clone
run build clone -- step_build
run ctest build -- step_ctest
run app clone -- step_app
run bench clone -- step_bench
run docs build -- step_docs
run scan clone -- step_scan
run licence clone -- step_licence
run tarball clone -- step_tarball
run leaks tarball -- step_leaks

echo
if [ $fail -eq 0 ]; then echo "release-check: PASS ($DESC) — tarball: $TAR (SHA256SUMS next to it)"
else echo "release-check: FAIL ($DESC) — logs in $OUT/logs"; fi
exit $fail
