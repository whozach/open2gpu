#!/usr/bin/env bash
# Open2GPU: memory check for long afrtest runs. Runs each given afrtest binary
# once (AFR 2:3, 3 ms frames, ~30,000 frames, about a minute) and samples its
# resident memory (VmRSS) once per second.
# Usage: tools/afrtest/run_rss_check.sh OUTDIR NAME=BINARY [NAME=BINARY ...]
#        (each binary must support --ramp-s)
# Env:   O2G_PRERUN, O2G_GUARD (see run_p1b_common.sh), FRAMES (default 30000)
# SPDX-License-Identifier: MIT
set -euo pipefail
source "$(dirname "$0")/run_p1b_common.sh"
OUT=$(realpath -m "$1"); shift
mkdir -p "$OUT"
FRAMES=${FRAMES:-30000}
for nb in "$@"; do
  name=${nb%%=*} bin=${nb#*=}
  idle_gap
  prerun
  guard_pre "$OUT/$name"
  "$bin" --gpus gpu0,gpu1 --split 2:3 --steps 146 --frames "$FRAMES" --warmup 60 --ramp-s "$RAMP_S" \
      --out "$OUT/$name" > "$OUT/$name/stdout.log" 2>&1 &
  pid=$!
  t0=$(date +%s.%N)
  echo "t_s,rss_kib" > "$OUT/$name/rss.csv"
  while kill -0 "$pid" 2>/dev/null; do
    rss=$(awk '/^VmRSS/{print $2}' "/proc/$pid/status" 2>/dev/null) || true
    [ -n "$rss" ] && awk -v a="$(date +%s.%N)" -v b="$t0" -v r="$rss" 'BEGIN{printf "%.2f,%s\n", a-b, r}' >> "$OUT/$name/rss.csv"
    sleep 1
  done
  brc=0
  wait "$pid" || brc=$?
  guard_post "$OUT/$name"
  [ "$brc" -eq 0 ] || { echo "FAILED: $name (see $OUT/$name/stdout.log)"; exit 1; }
  grep -E '^result|1% low' "$OUT/$name/stdout.log" | head -2 || echo "no result line in $OUT/$name/stdout.log"
done
python3 - "$OUT" "$@" <<'EOF'
import csv, sys
out = sys.argv[1]
print("| run | frames | RSS at 10 s MiB | RSS at end MiB | growth after 15 s MiB | per 1000 frames KiB |")
print("|---|---|---|---|---|---|")
for nb in sys.argv[2:]:
    name = nb.split("=", 1)[0]
    rows = [(float(r["t_s"]), int(r["rss_kib"])) for r in csv.DictReader(open(f"{out}/{name}/rss.csv"))]
    frames = sum(1 for _ in open(f"{out}/{name}/frames-detail.csv")) - 1
    at = lambda t: min(rows, key=lambda r: abs(r[0] - t))
    a, b = at(15.0), rows[-1]
    fps = frames / max(1e-9, rows[-1][0])
    per1k = (b[1] - a[1]) / max(1.0, (b[0] - a[0]) * fps / 1000.0)
    print(f"| {name} | {frames} | {at(10.0)[1]/1024:.1f} | {b[1]/1024:.1f} | {(b[1]-a[1])/1024:.2f} | {per1k:.1f} |")
EOF
