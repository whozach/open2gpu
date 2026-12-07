#!/usr/bin/env bash
# Open2GPU P0: run the whole link-test matrix, each case in a fresh process.
# Usage: tools/linktest/run_p0.sh [build-dir] [out-dir]
# Headless. Short GPU runs (a few seconds each). Writes one JSON per case and
# a merged p0-results.json into out-dir. SPDX-License-Identifier: MIT
set -u
BUILD=${1:-build/linktest}
OUT=${2:-build/p0-run}
SECS=${SECS:-4}
B="$BUILD/linktest"
mkdir -p "$OUT"
[ -x "$B" ] || { echo "build first: cmake -S tools/linktest -B $BUILD -G Ninja && ninja -C $BUILD"; exit 1; }

run() {  # name, args...
  local name=$1; shift
  echo "== $name: $*"
  timeout 90 "$B" "$@" --out="$OUT/$name.json" >/dev/null 2>"$OUT/$name.err"
  echo "   exit $?"
  sleep 1
}

# M1
run info info
# M2 import matrix (fresh process per case; importer GPU1 first = non-display GPU)
run import-host                import --case=host
run import-host-refused-gpu1   import --case=host-refused --refuse-on=1
run import-host-refused-gpu0   import --case=host-refused --refuse-on=0
for c in opaque-vram opaque-sysmem dmabuf-vram dmabuf-sysmem; do
  run import-$c-control  import --case=$c --same --dir=10
  run import-$c-gpu0to1  import --case=$c --dir=01
  run import-$c-gpu1to0  import --case=$c --dir=10
done
# M3 idle (no extra load)
for f in rgba8 rgba16f; do
  run bw-$f-pipelined-max      bw --fmt=$f --mode=pipelined --seconds=$SECS --csv="$OUT/bw-$f-pipelined-max.csv" --copy-csv="$OUT/bw-$f-pipelined-max.frames.csv"
  run bw-$f-serial-max         bw --fmt=$f --mode=serial    --seconds=$SECS --csv="$OUT/bw-$f-serial-max.csv" --copy-csv="$OUT/bw-$f-serial-max.frames.csv"
  run bw-$f-pipelined-82       bw --fmt=$f --mode=pipelined --seconds=$SECS --rate=82.5 --csv="$OUT/bw-$f-pipelined-82.csv" --copy-csv="$OUT/bw-$f-pipelined-82.frames.csv"
  run bw-$f-serial-82          bw --fmt=$f --mode=serial    --seconds=$SECS --rate=82.5 --csv="$OUT/bw-$f-serial-82.csv" --copy-csv="$OUT/bw-$f-serial-82.frames.csv"
done
run bw-rgba8-memcpy-pipelined-max bw --fmt=rgba8 --mode=pipelined --path=memcpy --seconds=$SECS --csv="$OUT/bw-rgba8-memcpy-pipelined-max.csv" --copy-csv="$OUT/bw-rgba8-memcpy-pipelined-max.frames.csv"
run bw-rgba8-memcpy-pipelined-82  bw --fmt=rgba8 --mode=pipelined --path=memcpy --seconds=$SECS --rate=82.5 --csv="$OUT/bw-rgba8-memcpy-pipelined-82.csv" --copy-csv="$OUT/bw-rgba8-memcpy-pipelined-82.frames.csv"
# M3b: longer paced runs (GPU1 link power management; 10 s)
run bw-rgba8-pipelined-82-10s        bw --fmt=rgba8 --mode=pipelined --seconds=10 --rate=82.5 --csv="$OUT/bw-rgba8-pipelined-82-10s.csv" --copy-csv="$OUT/bw-rgba8-pipelined-82-10s.frames.csv"
run bw-rgba8-pipelined-82-10s-loadgpu1 bw --fmt=rgba8 --mode=pipelined --seconds=10 --rate=82.5 --load=gpu1 --csv="$OUT/bw-rgba8-pipelined-82-10s-loadgpu1.csv" --copy-csv="$OUT/bw-rgba8-pipelined-82-10s-loadgpu1.frames.csv"
# M4 under load (burn shader on one GPU)
for l in gpu0 gpu1; do
  for f in rgba8 rgba16f; do
    run bw-$f-pipelined-max-load$l bw --fmt=$f --mode=pipelined --seconds=$SECS --load=$l --csv="$OUT/bw-$f-pipelined-max-load$l.csv" --copy-csv="$OUT/bw-$f-pipelined-max-load$l.frames.csv"
    run bw-$f-pipelined-82-load$l  bw --fmt=$f --mode=pipelined --seconds=$SECS --rate=82.5 --load=$l --csv="$OUT/bw-$f-pipelined-82-load$l.csv" --copy-csv="$OUT/bw-$f-pipelined-82-load$l.frames.csv"
  done
done
# M4b link power state: longer paced runs with per-frame GPU1 link generation
# (a lightly used GPU1 link can drop to a lower PCIe gen between paced copies)
for l in none gpu0 gpu1; do
  la=""; [ "$l" = none ] || la="--load=$l"
  run linkgen-rgba8-82-$l bw --fmt=rgba8 --mode=pipelined --seconds=10 --rate=82.5 $la --copy-csv="$OUT/linkgen-rgba8-82-$l.copies.csv" --per-frame-link
done
# M5
for m in cpu-fence cpu-timeline cpu-spin syncfd opaque-timeline; do run sync-$m sync --method=$m; done
# proof that GPU0 really waits: GPU1 work ~10 ms; 'none' = no-wait negative control
for m in none cpu-timeline syncfd opaque-timeline; do run sync-proof-$m sync --method=$m --work=40 --iters=60; done
run bda bda
run bda-gpu0-prealloc16 bda --prealloc=16
run coherency coherency

python3 -I - "$OUT" <<'EOF'
import json, os, sys
out = sys.argv[1]
runs = {}
for f in sorted(os.listdir(out)):
    if f.endswith('.json') and f != 'p0-results.json':
        try:
            runs[f[:-5]] = json.load(open(os.path.join(out, f)))
        except Exception as e:
            runs[f[:-5]] = {"ok": False, "error": "no/invalid JSON: %s" % e}
json.dump({"p0": "open2gpu link test", "runs": runs}, open(os.path.join(out, 'p0-results.json'), 'w'), indent=1)
print("wrote", os.path.join(out, 'p0-results.json'), len(runs), "runs")
EOF
