#!/bin/sh
# Open2GPU: an analysis tool reads the copy-in test's own output. The fake-
# driver test (copyin_test --write) writes copyin.json and copyin.csv for three
# sizes in the GPU-free sandbox, marked simulated; the analysis tool given
# here must refuse them as simulated (exit 7), and with --allow-simulated read
# every row, every size, the direction and the per-copy link generations
# (exit 8, its rules csv, sizes, sizes-spread, meta, link-gen and
# gen4-reference PASS). SPDX-License-Identifier: MIT
#
# usage: copyin_analysis_check.sh <copyin_test> <run_loader_test.sh> <analyze_copyin.py>
# The analysis tool is not part of this tree: the test runs only when CMake
# is given its path (-DO2G_COPYIN_ANALYZER=<file>). Exit 77: skipped (no
# python3, or the sandbox cannot be made).
set -u
t=${1:?usage: $0 <copyin_test> <run_loader_test.sh> <analyze_copyin.py>}
sandbox=${2:?missing run_loader_test.sh}
an=${3:?missing analyze_copyin.py}
command -v python3 >/dev/null 2>&1 || { echo "python3 not found: skipped"; exit 77; }
[ -f "$an" ] || { echo "analysis tool not found: $an"; exit 1; }
W=$(mktemp -d /tmp/o2g-copyin-ana-XXXXXX) || exit 1
trap 'rm -rf "$W"' EXIT
mkdir -p "$W/root/fake-run"
O2G_SANDBOX_OUT="$W/root/fake-run" sh "$sandbox" "$t" "--write=$W/root/fake-run"
rc=$?
[ "$rc" = 77 ] && exit 77
[ "$rc" = 0 ] || { echo "FAIL copyin_test --write exited $rc"; exit 1; }
failed=0
fail() { echo "FAIL $*"; failed=1; }
[ -s "$W/root/fake-run/copyin.json" ] && [ -s "$W/root/fake-run/copyin.csv" ] || fail "no copyin.json / copyin.csv"
python3 -I "$an" "$W/root" --out "$W/plain" >"$W/plain.txt" 2>&1
rc=$?
[ "$rc" = 7 ] || fail "without --allow-simulated: exit $rc, expected 7 (simulated refused)"
python3 -I "$an" "$W/root" --out "$W/sim" --allow-simulated >"$W/sim.txt" 2>&1
rc=$?
[ "$rc" = 8 ] || fail "with --allow-simulated: exit $rc, expected 8"
rep=$W/sim/copyin-report.md
[ -f "$rep" ] || { echo "FAIL no report"; cat "$W/sim.txt"; exit 1; }
for rule in csv sizes sizes-spread meta link-gen gen4-reference; do
    grep -q "^| $rule | .* | PASS |" "$rep" || fail "rule $rule is not PASS"
done
grep -q "| csv | .* | PASS | 120 rows |" "$rep" || fail "not 120 rows"
grep -q "3 sizes: 64 KiB x40, 1 MiB x40, 4 MiB x40" "$rep" || fail "sizes not 64 KiB, 1 MiB, 4 MiB x40"
grep -q "| 1 MiB | Gen2 | 4 |" "$rep" || fail "no Gen2 copies at 1 MiB (the stand-in's every 10th)"
grep -q "| 1 MiB | Gen4 | 36 |" "$rep" || fail "not 36 Gen4 copies at 1 MiB"
if [ "$failed" != 0 ]; then
    cat "$W/sim.txt" "$rep"
    exit 1
fi
echo "analysis read the fake-driver output: simulated refused (7), with --allow-simulated 120 rows, 3 sizes, link generations (8)"
