#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Open2GPU single-GPU runner: G3 (noise gate N0), G4 (C0' correctness) and G5 (layer pass-through overhead, ABBA)
# of the single-GPU runbook. Writes verdict INPUTS only (run folders); tools/afrtest/single_report.py reads them.
# GPU0 only, no AFR.
#
# Usage: tools/afrtest/run_single_gpu.sh --cost 6ms|12ms|24ms --stage g3|c0|g5|both --out SERIES [--dry-run]
#   Layout: SERIES/<cost>/g3/r01..r10 (A-arm command), SERIES/<cost>/g5/rNN-a, rNN-b (ABBA: r01 a,b; r02 b,a; ...),
#   SERIES/<cost>/c0/r01-a, r01-b (C0': the same command with --frames 300 --hash-every 1, RUN_KIND=correctness,
#   allowed while a VM runs). --stage both = g3 then g5; c0 is its own call (G4 sits between G3 and G5).
#   --dry-run prints every check, command and environment and runs nothing (no slot, no guard, no afrtest).
# Env:
#   O2G_TESTING      (required) your own testing folder (none ships): tools/single-gpu-refuse.sh, tools/gpu-guard.sh,
#                    tools/gpu-slot.sh (they read GPU_STOP, GPU1_IN_VM and the game check themselves)
#   O2G_SLOT_OWNER   (required) the name the slot lock is taken under
#   O2G_LAYER_PATH   (required) folder of the layer's manifest: VK_ADD_IMPLICIT_LAYER_PATH in BOTH arms; the
#                    loader loads the layer only where OPEN2GPU_AFR=1 (arm B)
#   O2G_AFRTEST      afrtest binary (default build/afrtest/afrtest)
#   O2G_DESKTOP_SHARED  yes|no (default yes: GPU0 drives the desktop), recorded in run-meta.json
#   O2G_PRERUN       command run before every run (non-zero ends the series with its exit code); required for the
#                    timing stages g3, g5, both (the quiet gate: run-queue.sh --quiet sets it), optional for c0
#   O2G_GPU0_PCI     GPU0's PCI address (default 0000:01:00.0): every run must have selected it (runbook v8 A5)
# GPU1 mode (runbook v8 A2): "single" while T/GPU1_VM_ONLY or T/GPU1_IN_VM exists, else "pair" (the guard's own
#   rule). At the start (before the slot) the idle flag of that mode must pass: idle-flag.sh check (single,
#   IDLE_GPU0_READY) or check-pair (pair, IDLE_PAIR_READY); a series folder whose runs carry another GPU1 tag is
#   refused (exit 3: a new tag is a new series). In pair mode T/GPU1_TOUCH_OK must also hold the line
#   boot_id=<this boot> (the first light GPU1 touch passed in this boot; boot id from O2G_BOOT_ID_FILE, default
#   /proc/sys/kernel/random/boot_id; unreadable or not of this boot: exit 2, nothing started). After each guard pre, its guard.gpu_mode must name the same mode
#   (missing, unknown or changed: the series stops, exit 3). run-meta.json records gpu1_present (pair = yes) and
#   gpu1_state (idle-unpolled | vm-only-vfio), and after the run device_pci and device_name, read from the run's
#   app/summary.json (gpus[0]) and its "device 0:" line; a device other than O2G_GPU0_PCI, the two disagreeing,
#   or none recorded for a run that exited 0, stops the series (exit 3, stop-class: tell the test lead and the system owner).
# A TERM or INT to the runner: afrtest (in its own session, so a TERM to the runner's process group does not
#   reach it twice) gets ONE TERM, the run gets a STOP file, the runner waits TERM_WAIT_S and exits 3; an afrtest
#   still alive then is left as it is (no kill -9) and the slot stays taken.
#   IDLE_GAP         s of idle between runs, after the guard's post returned (default 10)
#   RUN_TIMEOUT_S    s a run may take before it gets ONE TERM (default 300); still alive TERM_WAIT_S later = stuck:
#                    the runner stops (exit 3) and leaves it (never kill -9)
#   TERM_WAIT_S      s a run may take to end after its TERM (default 30; the tests use less)
#   Every guard call gets GUARD_NVML=0 (runbook: no NVML on the display GPU in G3-G6; sysfs, journal and AER
#   only); an environment that sets GUARD_NVML to anything else is refused.
# Per run: single-gpu-refuse.sh (RUN_KIND=perf; c0: correctness) -> gpu-guard.sh pre -> afrtest in the background ->
#   gpu-guard.sh watch <run> <pid> & (a game appearing: guard.invalid, the guard sends one TERM) ->
#   gpu-guard.sh post -> guard.pre.rc, guard.post.rc (and guard.rc = post, for older readers), run-meta.json, loader.log (the run's whole output, VK_LOADER_DEBUG=layer).
# The fixed command (runbook): afrtest --gpu gpu0 --pacer off --steps S --frames 2000 --warmup 60 --inflight 2
#   --ramp-s 1.5 --out <run>/app (c0: --frames 300 --hash-every 1); arm B adds OPEN2GPU_AFR=1 to the environment,
#   nothing else differs.
# No NVML sampling of its own (GPU_SAMPLING other than none is refused). The environment must not set what
# would change a run: O2G_PACER*, O2G_GPU0/1, OPEN2GPU_*, DISABLE_OPEN2GPU_AFR, VK_INSTANCE_LAYERS,
# VK_LOADER_LAYERS_*, VK_ADD_IMPLICIT_LAYER_PATH, VK_IMPLICIT_LAYER_PATH, VK_LOADER_DEBUG.
# Exit: 0 done; 1 a run's program failed; 2 refused (single-gpu rule, environment, sampling, no O2G_PRERUN for
#   a timing stage, idle flag, O2G_GPU0_PCI naming GPU1); 3 stopped (GPU_STOP, guard pre or post rc >= 3, a game
#   or VM mark, timeout, slot held, tools missing, a TERM or INT, the GPU1 tag, the device pin);
#   4 a game is running (slot busy: queue the series); 64 usage or the stage folder exists (no re-runs).
set -uo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
COST= STAGE=both OUT= DRY=0
while [ $# -gt 0 ]; do
  case $1 in
    --cost) COST=${2:-}; shift 2 ;;
    --stage) STAGE=${2:-}; shift 2 ;;
    --out) OUT=${2:-}; shift 2 ;;
    --dry-run) DRY=1; shift ;;
    -h|--help) sed -n '3,52p' "$0"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 64 ;;
  esac
done
case $COST in 6ms) STEPS=291 ;; 12ms) STEPS=584 ;; 24ms) STEPS=1169 ;; *) echo "--cost must be 6ms|12ms|24ms" >&2; exit 64 ;; esac
case $STAGE in g3|g5|both) KIND=perf ;; c0) KIND=correctness ;; *) echo "--stage must be g3|c0|g5|both" >&2; exit 64 ;; esac
[ -n "$OUT" ] || { echo "--out SERIES is required" >&2; exit 64; }
OUT=$(realpath -m "$OUT")
B=${O2G_AFRTEST:-$ROOT/build/afrtest/afrtest}
T=${O2G_TESTING:-}
OWNER=${O2G_SLOT_OWNER:-}
LAYER_PATH=${O2G_LAYER_PATH:-}
DESKTOP=${O2G_DESKTOP_SHARED:-yes}
IDLE_GAP=${IDLE_GAP:-10}
RUN_TIMEOUT_S=${RUN_TIMEOUT_S:-300}
TERM_WAIT_S=${TERM_WAIT_S:-30}
GPU0_PCI=${O2G_GPU0_PCI:-0000:01:00.0}

# --- checks that need nothing started
bad_env=()
for v in O2G_PACER O2G_PACER_HZ O2G_PACER_DIV O2G_GPU0 O2G_GPU1 DISABLE_OPEN2GPU_AFR VK_INSTANCE_LAYERS \
         VK_ADD_IMPLICIT_LAYER_PATH VK_IMPLICIT_LAYER_PATH VK_LOADER_DEBUG; do
  [ -z "${!v+x}" ] || bad_env+=("$v")
done
while IFS= read -r v; do [ -n "$v" ] && bad_env+=("$v"); done < <(compgen -e | grep -E '^(OPEN2GPU_|VK_LOADER_LAYERS_)' || true)
case ${GUARD_NVML-0} in 0) ;; *) echo "REFUSED: GUARD_NVML=$GUARD_NVML: every guard call here uses GUARD_NVML=0 (no NVML)"; exit 2 ;; esac
case ${GPU_SAMPLING:-none} in none) ;; *) echo "REFUSED: GPU_SAMPLING=$GPU_SAMPLING: this runner samples nothing (none only)"; exit 2 ;; esac
case $DESKTOP in yes|no) ;; *) echo "O2G_DESKTOP_SHARED must be yes|no" >&2; exit 64 ;; esac
[[ $GPU0_PCI =~ ^[0-9a-f]{4}:[0-9a-f]{2}:[0-9a-f]{2}\.[0-7]$ ]] || { echo "O2G_GPU0_PCI must be a full PCI address like 0000:01:00.0" >&2; exit 64; }
case $GPU0_PCI in 0000:07:00.*) echo "REFUSED: O2G_GPU0_PCI=$GPU0_PCI is GPU1's address: these series run on GPU0 only"; exit 2 ;; esac
prerun_missing=0; [ "$KIND" != perf ] || [ -n "${O2G_PRERUN:-}" ] || prerun_missing=1
case $IDLE_GAP$RUN_TIMEOUT_S$TERM_WAIT_S in *[!0-9]*) echo "IDLE_GAP, RUN_TIMEOUT_S and TERM_WAIT_S are whole seconds" >&2; exit 64 ;; esac

MODE=pair; [ ! -e "$T/GPU1_VM_ONLY" ] && [ ! -e "$T/GPU1_IN_VM" ] || MODE=single
tag_of() { [ "$1" = pair ] && echo "yes idle-unpolled" || echo "no vm-only-vfio"; }   # mode -> gpu1_present gpu1_state
read -r GPU1_PRESENT GPU1_STATE <<<"$(tag_of "$MODE")"
IDLE_CMD=$([ "$MODE" = pair ] && echo check-pair || echo check)
touch_why() {   # pair mode: why GPU1_TOUCH_OK does not count for this boot ('' = it does)
  [ "$MODE" = pair ] || return 0
  local cur; cur=$(head -c 100 "${O2G_BOOT_ID_FILE:-/proc/sys/kernel/random/boot_id}" 2>/dev/null | head -1)
  [[ $cur =~ ^[0-9a-f-]{8,64}$ ]] || { echo "the boot id is unreadable (fail closed)"; return 0; }
  [ -f "$T/GPU1_TOUCH_OK" ] || { echo "no $T/GPU1_TOUCH_OK (the first light GPU1 touch has not passed)"; return 0; }
  grep -qx "boot_id=$cur" "$T/GPU1_TOUCH_OK" || echo "$T/GPU1_TOUCH_OK is not of this boot (boot_id=$cur)"
}
series_tag() {   # the GPU1 tags of the runs already in SERIES (any cost and stage), one per line
  python3 -I - "$OUT" <<'PYEOF'
import glob, json, os, sys
seen = set()
for p in glob.glob(os.path.join(sys.argv[1], "*", "*", "*", "run-meta.json")):
    try:
        m = json.load(open(p))
        seen.add(f"{m.get('gpu1_present')} {m.get('gpu1_state')}")
    except (OSError, ValueError, AttributeError):
        seen.add("unreadable")
print("\n".join(sorted(seen)))
PYEOF
}

runs=()   # stage name arm
if [ "$STAGE" = c0 ]; then runs+=("c0 r01-a a" "c0 r01-b b"); fi
if [ "$STAGE" = g3 ] || [ "$STAGE" = both ]; then for i in $(seq 1 10); do runs+=("g3 $(printf 'r%02d' "$i") a"); done; fi
if [ "$STAGE" = g5 ] || [ "$STAGE" = both ]; then
  for i in $(seq 1 10); do
    n=$(printf 'r%02d' "$i")
    if [ $((i % 2)) -eq 1 ]; then runs+=("g5 $n-a a" "g5 $n-b b"); else runs+=("g5 $n-b b" "g5 $n-a a"); fi
  done
fi
STAGES=$([ "$STAGE" = both ] && echo "g3 g5" || echo "$STAGE")
cmd_for() { # run folder -> the fixed command
  if [ "$KIND" = correctness ]; then
    echo "--gpu gpu0 --pacer off --steps $STEPS --frames 300 --warmup 60 --inflight 2 --ramp-s 1.5 --hash-every 1 --out $1/app"
  else
    echo "--gpu gpu0 --pacer off --steps $STEPS --frames 2000 --warmup 60 --inflight 2 --ramp-s 1.5 --out $1/app"
  fi
}
GUARDW=(RUN_KIND=$KIND GUARD_NVML=0)
arm_env() { # arm -> ENVW, the environment of that arm (the only difference between A and B: OPEN2GPU_AFR=1)
  ENVW=(RUN_KIND=$KIND GPU_SAMPLING=none VK_LOADER_DEBUG=layer "VK_ADD_IMPLICIT_LAYER_PATH=$LAYER_PATH")
  if [ "$1" = b ]; then ENVW+=(OPEN2GPU_AFR=1); fi
}

if [ "$DRY" = 1 ]; then
  echo "DRY RUN: nothing is started, no slot, no guard, no afrtest"
  echo "series: $OUT/$COST ($STAGE, RUN_KIND=$KIND, GUARD_NVML=0), steps $STEPS, ${#runs[@]} runs, idle gap ${IDLE_GAP} s, timeout ${RUN_TIMEOUT_S} s"
  [ ${#bad_env[@]} -eq 0 ] || echo "WOULD REFUSE (exit 2): the environment sets ${bad_env[*]}"
  [ "$prerun_missing" = 0 ] || echo "WOULD REFUSE (exit 2): a timing stage needs O2G_PRERUN (the quiet gate before every run)"
  echo "GPU1 mode $MODE (gpu1_present $GPU1_PRESENT, gpu1_state $GPU1_STATE); device pin $GPU0_PCI"
  echo "idle flag: $T/tools/idle-flag.sh $IDLE_CMD (not called in a dry run; a refusal is exit 2)"
  tw=$(touch_why); [ -z "$tw" ] || echo "WOULD REFUSE (exit 2): GPU1 touch: $tw"
  for v in O2G_TESTING O2G_SLOT_OWNER O2G_LAYER_PATH; do [ -n "${!v:-}" ] || echo "WOULD STOP (exit 3): $v is not set"; done
  [ -x "$B" ] || echo "WOULD STOP (exit 3): $B is not executable"
  for s in $STAGES; do
    [ ! -e "$OUT/$COST/$s" ] || echo "WOULD REFUSE (exit 64): $OUT/$COST/$s exists (no re-runs into a series)"; done
  echo "slot: $T/tools/gpu-slot.sh take ${OWNER:-<owner>}   (released at the end)"
  for r in "${runs[@]}"; do
    read -r s n a <<<"$r"
    run="$OUT/$COST/$s/$n"
    echo "--- $s/$n (arm $a)"
    [ -z "${O2G_PRERUN:-}" ] || echo "  prerun: $O2G_PRERUN"
    arm_env "$a"
    echo "  env ${ENVW[*]} $T/tools/single-gpu-refuse.sh $(cmd_for "$run")"
    echo "  env ${GUARDW[*]} $T/tools/gpu-guard.sh pre $run"
    echo "  env ${ENVW[*]} $B $(cmd_for "$run") > $run/loader.log 2>&1 &"
    echo "  env ${GUARDW[*]} $T/tools/gpu-guard.sh watch $run <pid> &"
    echo "  env ${GUARDW[*]} $T/tools/gpu-guard.sh post $run   -> $run/guard.rc, $run/run-meta.json"
  done
  exit 0
fi

[ ${#bad_env[@]} -eq 0 ] || { echo "REFUSED: the environment sets ${bad_env[*]} (would change a run); nothing started"; exit 2; }
[ "$prerun_missing" = 0 ] || { echo "REFUSED: stage $STAGE is a timing stage and O2G_PRERUN is empty: the quiet gate must run before every run (run-queue.sh --quiet sets it); nothing started"; exit 2; }
for v in O2G_TESTING O2G_SLOT_OWNER O2G_LAYER_PATH; do
  [ -n "${!v:-}" ] || { echo "STOP: $v is not set; nothing started"; exit 3; }
done
for f in single-gpu-refuse.sh gpu-guard.sh gpu-slot.sh idle-flag.sh; do
  [ -x "$T/tools/$f" ] || { echo "STOP: $T/tools/$f missing or not executable; nothing started"; exit 3; }
done
[ -d "$LAYER_PATH" ] || { echo "STOP: O2G_LAYER_PATH $LAYER_PATH is not a folder; nothing started"; exit 3; }
[ -x "$B" ] || { echo "STOP: $B is not executable (build first); nothing started"; exit 3; }
for s in $STAGES; do
  [ ! -e "$OUT/$COST/$s" ] || { echo "REFUSED: $OUT/$COST/$s exists (no re-runs into a series; use a new SERIES)"; exit 64; }
done
[ ! -e "$T/GPU_STOP" ] || { echo "STOP: $T/GPU_STOP exists; nothing started"; exit 3; }
other=$(series_tag | grep -vx -e "$GPU1_PRESENT $GPU1_STATE" -e '' | tr '\n' ' ')
[ -z "$other" ] || { echo "STOP: $OUT has runs tagged '$other'; now GPU1 mode is $MODE ($GPU1_PRESENT $GPU1_STATE): a new GPU1 tag is a new series; nothing started"; exit 3; }

# What every run records: one build for the whole series (single_report.py checks they are equal).
COMMIT=$(git -C "$ROOT" rev-parse HEAD 2>/dev/null || echo unknown)
[ -z "$(git -C "$ROOT" status --porcelain --untracked-files=no 2>/dev/null)" ] || COMMIT="$COMMIT-dirty"
AFR_SHA=$(sha256sum "$B" | cut -d' ' -f1)
LAYER_SHA=$(python3 -I - "$LAYER_PATH" <<'EOF'
import hashlib, json, os, sys
d = sys.argv[1]
h = hashlib.sha256()
for name in sorted(os.listdir(d)):
    p = os.path.join(d, name)
    if not (os.path.isfile(p) and name.endswith(".json")):
        continue
    h.update(name.encode() + b"\n" + open(p, "rb").read())
    try:
        lib = json.load(open(p)).get("layer", {}).get("library_path", "")
    except (OSError, ValueError, AttributeError):
        lib = ""
    lp = os.path.join(d, lib) if lib else ""
    h.update(b"lib\n" + (open(lp, "rb").read() if lp and os.path.isfile(lp) else b"(none)"))
print(h.hexdigest())
EOF
)

tw=$(touch_why); [ -z "$tw" ] || { echo "REFUSED: GPU1 mode pair needs GPU1_TOUCH_OK of this boot: $tw; nothing started"; exit 2; }
irc=0; iout=$("$T/tools/idle-flag.sh" "$IDLE_CMD" 2>&1) || irc=$?
[ "$irc" = 0 ] || { echo "REFUSED: idle flag ($IDLE_CMD, GPU1 mode $MODE, rc $irc): $iout; nothing started"; exit 2; }

SLOT=0 pid= run=
release() { [ "$SLOT" = 1 ] && "$T/tools/gpu-slot.sh" release "$OWNER" >/dev/null 2>&1; SLOT=0; }
on_stop() {   # a TERM or INT to the runner: ONE TERM to afrtest, a STOP file, wait, exit 3 (never kill -9)
  trap '' TERM INT
  if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
    echo "STOP: the runner got a TERM or INT during $s/$n: one TERM to afrtest (pid $pid)"
    echo "runner stopped (TERM or INT)" > "$run/STOP"
    [ -e "$run/guard.invalid" ] || kill -TERM "$pid" 2>/dev/null
    local w=$SECONDS
    while kill -0 "$pid" 2>/dev/null && [ $((SECONDS - w)) -lt "$TERM_WAIT_S" ]; do sleep 0.2; done
    if kill -0 "$pid" 2>/dev/null; then
      echo "STOP: afrtest (pid $pid) still runs ${TERM_WAIT_S} s after its TERM; left as it is (no kill -9): tell the test lead"
      SLOT=0   # afrtest still runs: the slot stays taken
    fi
  else
    echo "STOP: the runner got a TERM or INT between runs; nothing is running"
  fi
  exit 3
}
trap release EXIT
trap on_stop TERM INT
src=0; slot_out=$("$T/tools/gpu-slot.sh" take "$OWNER" 2>&1) || src=$?
case $src in
  0) SLOT=1 ;;
  4) echo "$slot_out (queued; nothing started)"; exit 4 ;;
  *) echo "STOP: slot not taken (rc $src): $slot_out"; exit 3 ;;
esac
echo "slot taken by $OWNER; series $OUT/$COST ($STAGE), commit $COMMIT, GPU1 mode $MODE, device pin $GPU0_PCI"

LAST_END=0
for r in "${runs[@]}"; do
  read -r s n a <<<"$r"
  run="$OUT/$COST/$s/$n"
  w=$(( LAST_END + IDLE_GAP - $(date +%s) ))
  [ "$LAST_END" = 0 ] || [ "$w" -le 0 ] || { sleep "$w" & wait $!; }   # wait: a TERM is handled at once
  [ ! -e "$T/GPU_STOP" ] || { echo "STOP: $T/GPU_STOP exists - stopping before $s/$n"; exit 3; }
  if [ -n "${O2G_PRERUN:-}" ]; then
    prc=0; ( eval "$O2G_PRERUN" ) || prc=$?
    [ "$prc" = 0 ] || { echo "STOP: O2G_PRERUN ended with $prc before $s/$n"; exit "$prc"; }
  fi
  read -r -a cmd <<<"$(cmd_for "$run")"
  arm_env "$a"
  rrc=0; rout=$(env "${ENVW[@]}" "$T/tools/single-gpu-refuse.sh" "${cmd[@]}" 2>&1) || rrc=$?
  [ "$rrc" = 0 ] || { echo "REFUSED before $s/$n: $rout"; exit 2; }
  mkdir -p "$run"
  grc=0; env "${GUARDW[@]}" "$T/tools/gpu-guard.sh" pre "$run" > "$run/guard.pre.txt" 2>&1 || grc=$?
  echo "guard rc=$grc" > "$run/guard.pre.rc"
  [ "$grc" = 0 ] || { echo "STOP: guard pre refused $s/$n (rc $grc): $(tr '\n' ' ' < "$run/guard.pre.txt")"; exit 3; }
  gm=$(head -c 200 "$run/guard.gpu_mode" 2>/dev/null | head -1 | cut -d' ' -f1)
  case $gm in
    "") echo "STOP: guard.gpu_mode missing after guard pre of $s/$n (fail closed); the series stops"; exit 3 ;;
    single|pair) [ "$gm" = "$MODE" ] || { echo "STOP: guard.gpu_mode says $gm before $s/$n, the series is $MODE ($GPU1_PRESENT $GPU1_STATE): the GPU1 tag changed; the series stops"; exit 3; } ;;
    *) echo "STOP: guard.gpu_mode '$gm' unknown before $s/$n (fail closed); the series stops"; exit 3 ;;
  esac
  t0=$(date +%s.%N)
  setsid env "${ENVW[@]}" "$B" "${cmd[@]}" > "$run/loader.log" 2>&1 &   # own session: see on_stop
  pid=$!
  env "${GUARDW[@]}" "$T/tools/gpu-guard.sh" watch "$run" "$pid" > "$run/guard.watch.txt" 2>&1 &
  wpid=$!
  start=$SECONDS termed=0 stuck=0
  while kill -0 "$pid" 2>/dev/null; do
    if [ "$termed" = 0 ] && [ $((SECONDS - start)) -ge "$RUN_TIMEOUT_S" ]; then
      termed=1; echo "timeout after ${RUN_TIMEOUT_S} s" > "$run/timeout"
      [ -e "$run/guard.invalid" ] || kill -TERM "$pid" 2>/dev/null   # one TERM, and none if the watch sent one
      tstart=$SECONDS
    fi
    if [ "$termed" = 1 ] && [ $((SECONDS - tstart)) -ge "$TERM_WAIT_S" ]; then stuck=1; break; fi
    sleep 0.2
  done
  if [ "$stuck" = 1 ]; then
    echo "STOP: afrtest (pid $pid) still runs ${TERM_WAIT_S} s after its TERM; left as it is (no kill -9): tell the test lead"
    echo "stuck after TERM" > "$run/STOP"
    SLOT=0   # keep the slot lock: nothing else may start while it runs
    exit 3
  fi
  arc=0; wait "$pid" || arc=$?
  pid=
  wrc=0; wait "$wpid" || wrc=$?
  t1=$(date +%s.%N)
  prc=0; env "${GUARDW[@]}" "$T/tools/gpu-guard.sh" post "$run" > "$run/guard.post.txt" 2>&1 || prc=$?
  echo "guard rc=$prc" > "$run/guard.post.rc"
  echo "guard rc=$prc" > "$run/guard.rc"   # = guard.post.rc, kept for older readers
  LAST_END=$(date +%s)
  IFS=$'\t' read -r dpci dname dwhy < <(python3 -I - "$run" <<'PYEOF'
import json, os, re, sys
run = sys.argv[1]
s = l = None
try:
    g = (json.load(open(os.path.join(run, "app", "summary.json"))).get("gpus") or [{}])[0]
    if isinstance(g.get("pci"), str) and g["pci"]:
        s = (g["pci"], str(g.get("name") or ""))
except (OSError, ValueError, AttributeError, IndexError, TypeError):
    pass
try:
    for ln in open(os.path.join(run, "loader.log"), errors="replace"):
        m = re.match(r"device 0: gpu\d+ \(([^,]+), (.*)\), driver ", ln)
        if m:
            l = (m.group(1), m.group(2))
            break
except OSError:
    pass
why = ""
if s and l and s[0] != l[0]:
    why = f"app/summary.json says {s[0]}, the device 0 line says {l[0]}"
d = s or l or ("", "")
clean = lambda x: re.sub(r"[\t\n\"\\]", " ", x)[:120]
print(f"{clean(d[0]) or '-'}\t{clean(d[1]) or '-'}\t{why or '-'}")
PYEOF
)
  [ "$dpci" != - ] || dpci=
  [ "$dname" != - ] || dname=
  [ "$dwhy" != - ] || dwhy=
  python3 -I - "$run/run-meta.json" <<EOF
import json, sys
json.dump({"exit_code": $arc, "kind": "$KIND", "arm": "$a", "stage": "$s", "cost": "$COST", "steps": $STEPS,
           "commit": "$COMMIT", "afrtest_sha256": "$AFR_SHA", "layer_sha256": "$LAYER_SHA",
           "desktop_shared": "$DESKTOP", "watch_rc": $wrc, "timeout": bool($termed),
           "gpu1_present": "$GPU1_PRESENT", "gpu1_state": "$GPU1_STATE", "gpu_mode": "$gm",
           "device_pci": "$dpci", "device_name": "$dname", "gpu0_pci_pin": "$GPU0_PCI",
           "t_start": $t0, "t_end": $t1, "command": "$(cmd_for "$run")", "env": "${ENVW[*]}"},
          open(sys.argv[1], "w"), indent=1)
EOF
  echo "$s/$n arm $a: exit $arc, guard post rc $prc, device ${dpci:-none}"
  if [ -n "$dwhy" ]; then echo "STOP (stop-class: tell the test lead and the system owner): $s/$n device unclear: $dwhy; the series stops"; exit 3; fi
  if [ -n "$dpci" ] && [ "$dpci" != "$GPU0_PCI" ]; then
    echo "STOP (stop-class: tell the test lead and the system owner): $s/$n ran on $dpci ($dname), not GPU0 $GPU0_PCI; the series stops"; exit 3; fi
  if [ -z "$dpci" ] && [ "$arc" = 0 ]; then
    echo "STOP (stop-class: tell the test lead and the system owner): $s/$n exited 0 without recording its device; the series stops"; exit 3; fi
  if [ "$prc" -ge 3 ]; then echo "STOP: guard post rc $prc after $s/$n: $(tr '\n' ' ' < "$run/guard.post.txt")"; exit 3; fi
  # PREREG-SINGLE amendment v9 (= PREREG-1 amendment 3): the guard's guard.noise (NVIDIA flip-timeout lines) makes
  # the run INVALID-noise; the report excludes and counts it; it is not a GPU fault, so the series goes on (the file
  # stays in the run folder; any file or link of that name counts, as in the report)
  if [ -e "$run/guard.noise" ] || [ -L "$run/guard.noise" ]; then echo "note: $s/$n INVALID-noise ($(wc -l < "$run/guard.noise" 2>/dev/null || echo 0) NVIDIA flip-timeout line(s) in guard.noise); the report excludes it, the series goes on"; fi
  if [ -e "$run/guard.invalid" ] || [ "$wrc" = 3 ]; then echo "STOP: $s/$n marked invalid ($(cat "$run/guard.invalid" 2>/dev/null)); the series stops"; exit 3; fi
  if [ "$termed" = 1 ]; then echo "STOP: $s/$n timed out"; exit 3; fi
  if [ "$arc" != 0 ]; then echo "FAILED: $s/$n exit $arc (see $run/loader.log); the series stops"; exit 1; fi
done
echo "done: $OUT/$COST ($STAGE), ${#runs[@]} runs; verdict inputs only (tools/afrtest/single_report.py reads them)"
