#!/usr/bin/env bash
# Open2GPU: afrtest pacer setting, command line only (CPU; --print-config and
# invalid values exit before any GPU is touched).
# Usage: tools/afrtest/test_pacer_cli.sh [AFRTEST]   SPDX-License-Identifier: MIT
set -u
B=${1:-$(cd "$(dirname "$0")/../.." && pwd)/build/afrtest/afrtest}
pass=0 fail=0
expect() {  # want_rc want_output_prefix description, then: env... -- args...
  local rc_w=$1 out_w=$2 what=$3; shift 3
  local envs=(); while [ "$1" != -- ]; do envs+=("$1"); shift; done; shift
  local out rc
  out=$(env -u O2G_PACER -u O2G_PACER_HZ "${envs[@]}" "$B" "$@" 2>/dev/null | head -1); rc=${PIPESTATUS[0]}
  rc=$(env -u O2G_PACER -u O2G_PACER_HZ "${envs[@]}" "$B" "$@" >/dev/null 2>&1; echo $?)
  if [ "$rc" = "$rc_w" ] && [[ "$out" == "$out_w"* ]]; then pass=$((pass+1)); echo "ok   $what: rc $rc ${out:+| $out}"
  else fail=$((fail+1)); echo "FAIL $what: rc $rc (want $rc_w) | $out (want $out_w)"; fi
}
AFR=(--gpus gpu0,gpu1 --steps 100)
expect 0 "pacer tick tick_hz 165.000 tick_phase clock gpus 2" "default, 2 GPUs"           -- "${AFR[@]}" --print-config
expect 0 "pacer off tick_hz 165.000 tick_phase clock gpus 1"  "default, 1 GPU"            -- --print-config
expect 0 "pacer tick tick_hz 60.000"         "tick at 60 Hz"             -- "${AFR[@]}" --pacer tick --tick-hz 60 --print-config
expect 0 "pacer ema"                         "--pacer ema"               -- "${AFR[@]}" --pacer ema --print-config
expect 0 "pacer off"                         "--pacer off"               -- "${AFR[@]}" --pacer off --print-config
expect 0 "pacer ema"                         "O2G_PACER=ema"             O2G_PACER=ema -- "${AFR[@]}" --print-config
expect 0 "pacer tick"                        "O2G_PACER=tick, 1 GPU"     O2G_PACER=tick -- --print-config
expect 0 "pacer tick"                        "empty O2G_PACER = default" O2G_PACER= -- "${AFR[@]}" --print-config
expect 0 "pacer off"                         "--pacer beats O2G_PACER"   O2G_PACER=ema -- "${AFR[@]}" --pacer off --print-config
expect 2 ""                                  "--pacer bogus"             -- "${AFR[@]}" --pacer bogus --print-config
expect 2 ""                                  "--pacer on (old name)"     -- "${AFR[@]}" --pacer on --print-config
expect 2 ""                                  "--pacer EMA (case)"        -- "${AFR[@]}" --pacer EMA --print-config
expect 2 ""                                  "O2G_PACER=bogus"           O2G_PACER=bogus -- "${AFR[@]}" --print-config
expect 2 ""                                  "--tick-hz 0"               -- "${AFR[@]}" --tick-hz 0 --print-config
expect 0 "pacer tick tick_hz 144.000"        "O2G_PACER_HZ=144"          O2G_PACER_HZ=144 -- "${AFR[@]}" --print-config
expect 0 "pacer tick tick_hz 60.000"         "--tick-hz beats env"       O2G_PACER_HZ=144 -- "${AFR[@]}" --tick-hz 60 --print-config
expect 0 "pacer tick tick_hz 165.000 tick_phase first" "--tick-phase first" -- "${AFR[@]}" --tick-phase first --print-config
expect 2 ""                                  "O2G_PACER_HZ=0"            O2G_PACER_HZ=0 -- "${AFR[@]}" --print-config
expect 2 ""                                  "O2G_PACER_HZ=fast"         O2G_PACER_HZ=fast -- "${AFR[@]}" --print-config
expect 2 ""                                  "--tick-hz 1001"            -- "${AFR[@]}" --tick-hz 1001 --print-config
expect 2 ""                                  "--tick-phase bogus"        -- "${AFR[@]}" --tick-phase bogus --print-config
echo "pacer cli: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
