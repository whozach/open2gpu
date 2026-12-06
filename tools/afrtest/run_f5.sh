#!/usr/bin/env bash
# Open2GPU P1/F5: 1 GPU vs 2-GPU AFR on the synthetic scene, through the
# bench runner (tools/bench). Headless; each run is a few seconds.
# Usage: tools/afrtest/run_f5.sh [OUTDIR]   (from the repo root, after building afrtest)
# SPDX-License-Identifier: MIT
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$(realpath -m "${1:-$ROOT/build/f5}")
B=$ROOT/build/afrtest/afrtest
BENCH=$ROOT/tools/bench/o2g-bench
[ -x "$B" ] || { echo "build first: cmake -S tools/afrtest -B build/afrtest -G Ninja && cmake --build build/afrtest"; exit 1; }
mkdir -p "$OUT"

# cost label : steps (calibrated on GPU1: 0.0205 ms per step at 2560x1440) : measured frames
COSTS="6ms:291:900 12ms:584:600 24ms:1169:300"
SPLITS=${SPLITS:-"1:1 2:3 4:5"}

run() {  # label, mode, afrtest args...
  local label=$1 mode=$2; shift 2
  "$BENCH" run --label "$label" --out "$OUT/$label" --mode "$mode" --scene raymarch-v1 \
      --resolution 2560x1440 --timeout 120 -- "$B" "$@" --out '{APPDIR}' > "$OUT/$label.log" 2>&1 \
    || { echo "FAILED: $label (see $OUT/$label.log)"; return 1; }
  grep -E '^result|1% low' "$OUT/$label/stdout.log" 2>/dev/null | head -2 || true
  echo "ok $label"
}

for c in $COSTS; do
  IFS=: read -r name steps frames <<<"$c"
  run "$name-gpu0" single --gpu gpu0 --steps "$steps" --frames "$frames" --warmup 30
  run "$name-gpu1" single --gpu gpu1 --steps "$steps" --frames "$frames" --warmup 30
  for sp in $SPLITS; do
    run "$name-afr-${sp/:/-}" afr --gpus gpu0,gpu1 --split "$sp" --steps "$steps" --frames "$frames" --warmup 30
  done
done

# Speedups vs each single-GPU baseline.
for c in $COSTS; do
  IFS=: read -r name _ _ <<<"$c"
  others=()
  for sp in $SPLITS; do others+=("$OUT/$name-afr-${sp/:/-}"); done
  echo "=== $name vs GPU1 alone" | tee -a "$OUT/compare.txt"
  "$BENCH" compare "$OUT/$name-gpu1" "${others[@]}" | tee -a "$OUT/compare.txt"
  echo "=== $name vs GPU0 (with desktop)" | tee -a "$OUT/compare.txt"
  "$BENCH" compare "$OUT/$name-gpu0" "${others[@]}" | tee -a "$OUT/compare.txt"
done
