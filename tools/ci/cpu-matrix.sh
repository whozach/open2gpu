#!/usr/bin/env bash
# Open2GPU: CPU-only compiler and sanitizer matrix for core + afrtest.
# Builds each variant into build/matrix/<name> and runs its ctest (all CPU
# only; the afrtest command-line tests run with no Vulkan driver). gcc and clang
# also run the include check (tools/ci/include-check.sh).
#
# Usage: tools/ci/cpu-matrix.sh [variant ...]
#   variants: gcc clang gcc-asan clang-asan gcc-tsan clang-tsan (default: all)
# Env: JOBS (default nproc), MATRIX_DIR (default build/matrix)
# Exit: 0 all built and passed, 1 otherwise. Warning counts in <dir>/<name>/warnings.txt.
# SPDX-License-Identifier: MIT
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${MATRIX_DIR:-$ROOT/build/matrix}
JOBS=${JOBS:-$(nproc)}
VARIANTS=("$@")
[ ${#VARIANTS[@]} -eq 0 ] && VARIANTS=(gcc clang gcc-asan clang-asan gcc-tsan clang-tsan)

WARN="-Wall -Wextra"
# Release variants build hardened as distributions do (Ubuntu's compilers turn
# this on by itself; it makes glibc mark results that must be used, e.g. system()).
FORTIFY="-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2"
ASAN="-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all"
TSAN="-O1 -g -fno-omit-frame-pointer -fsanitize=thread"
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=1:abort_on_error=1:strict_string_checks=1:detect_stack_use_after_return=1}
export UBSAN_OPTIONS=${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=1}
export TSAN_OPTIONS=${TSAN_OPTIONS:-halt_on_error=1:second_deadlock_stack=1}

rc=0
summary=()
for v in "${VARIANTS[@]}"; do
  case $v in
    gcc)        cc=gcc;   cxx=g++;     flags="$WARN $FORTIFY"; type=Release ;;
    clang)      cc=clang; cxx=clang++; flags="$WARN $FORTIFY"; type=Release ;;
    gcc-asan)   cc=gcc;   cxx=g++;     flags="$WARN $ASAN"; type=Debug ;;
    clang-asan) cc=clang; cxx=clang++; flags="$WARN $ASAN"; type=Debug ;;
    gcc-tsan)   cc=gcc;   cxx=g++;     flags="$WARN $TSAN"; type=Debug ;;
    clang-tsan) cc=clang; cxx=clang++; flags="$WARN $TSAN"; type=Debug ;;
    *) echo "unknown variant $v"; exit 2 ;;
  esac
  if ! command -v "$cxx" >/dev/null; then summary+=("$v: SKIP ($cxx not found)"); continue; fi
  d=$OUT/$v
  rm -rf "$d"; mkdir -p "$d"
  echo "== $v"
  if ! CC=$cc CXX=$cxx cmake -S "$ROOT/tools/afrtest" -B "$d" -DCMAKE_BUILD_TYPE=$type \
        -DCMAKE_CXX_FLAGS="$flags" -DCMAKE_EXE_LINKER_FLAGS="$(echo "$flags" | grep -o -- '-fsanitize=[^ ]*')" \
        >"$d/configure.log" 2>&1; then
    summary+=("$v: CONFIGURE FAILED ($d/configure.log)"); rc=1; continue
  fi
  if ! cmake --build "$d" -j "$JOBS" >"$d/build.log" 2>&1; then
    summary+=("$v: BUILD FAILED ($d/build.log)"); rc=1; continue
  fi
  nw=$(grep -c 'warning:' "$d/build.log")
  grep 'warning:' "$d/build.log" | sort -u >"$d/warnings.txt"
  run=(ctest --test-dir "$d" --output-on-failure)
  # TSan needs a fixed memory layout on kernels with high mmap randomness;
  # setarch -R turns address randomization off for this process only.
  case $v in *tsan) command -v setarch >/dev/null && run=(setarch "$(uname -m)" -R "${run[@]}") ;; esac
  if "${run[@]}" >"$d/ctest.log" 2>&1; then res=pass; else res=FAIL; rc=1; fi
  tl=$(grep -E 'tests passed|tests failed' "$d/ctest.log" | tail -1)
  # Sanitizer variants also run the pacing study and a 2-hour simulated soak
  # (not ctest tests; more code paths under the sanitizer).
  extra=""
  case $v in *asan|*tsan)
    pre=(); case $v in *tsan) command -v setarch >/dev/null && pre=(setarch "$(uname -m)" -R) ;; esac
    if "${pre[@]}" "$d/core/o2g_tick_study" >"$d/tick_study.log" 2>&1 &&
       "${pre[@]}" "$d/core/o2g_soak" --minutes 120 >"$d/soak120.log" 2>&1; then extra=", study + soak 120 min pass"
    else extra=", study or soak 120 min FAIL (see $d/tick_study.log, soak120.log)"; rc=1; fi ;;
  esac
  # The plain variants also check include hygiene with their compiler (tools/ci/include-check.sh):
  # each source and header compiled alone, and no standard name used through another standard header.
  case $v in gcc|clang)
    if "$ROOT/tools/ci/include-check.sh" "$cxx" "$d" >"$d/include-check.log" 2>&1; then extra=", include check pass"
    else extra=", include check FAIL (see $d/include-check.log)"; rc=1; fi ;;
  esac
  summary+=("$v: build ok, $nw warnings, ctest $res ($tl)$extra")
done
echo; printf '%s\n' "${summary[@]}"
exit $rc
