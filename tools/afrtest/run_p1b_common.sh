# Open2GPU P1b: shared helpers for the run_p1b_*.sh scripts (sourced).
# SPDX-License-Identifier: MIT
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
B=$ROOT/build/afrtest/afrtest
BENCH=$ROOT/tools/bench/o2g-bench
[ -x "$B" ] || { echo "build first: cmake -S tools/afrtest -B build/afrtest -G Ninja && cmake --build build/afrtest"; exit 1; }

prerun() { [ -z "${O2G_PRERUN:-}" ] || eval "$O2G_PRERUN"; }

run() {  # label, mode, afrtest args...   (needs OUT)
  local label=$1 mode=$2; shift 2
  prerun
  "$BENCH" run --label "$label" --out "$OUT/$label" --mode "$mode" --scene raymarch-v1 \
      --resolution 2560x1440 --idle-seconds 3 --timeout 120 -- "$B" "$@" --out '{APPDIR}' > "$OUT/$label.log" 2>&1 \
    || { echo "FAILED: $label (see $OUT/$label.log)"; return 1; }
  grep -E '^result|1% low' "$OUT/$label/stdout.log" 2>/dev/null | head -2 || true
  echo "ok $label"
}

# Split tokens: "2:3", "auto", "auto~0" (snap period, 0 = continuous shares),
# "auto@0.75" (display GPU headroom), each optionally with "+st" for a separate
# submit thread ("auto+st", "auto~0@0.75+st").
split_args() {
  local t=$1 st= h= sn=
  [ "$t" != "${t%+st}" ] && { st=" --submit-thread"; t=${t%+st}; }
  [ "$t" != "${t%@*}" ] && { h=" --headroom ${t#*@}"; t=${t%@*}; }
  [ "$t" != "${t%~*}" ] && { sn=" --snap ${t#*~}"; t=${t%~*}; }
  echo "--split $t$sn$h$st"
}
split_label() { local t=${1/:/-}; t=${t/\~/-snap}; t=${t/@/-h}; echo "${t/+st/-st}"; }
