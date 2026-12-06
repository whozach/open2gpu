#!/usr/bin/env python3
"""Compare the DXVK fork's O2G_VERIFY_CSV with d3d11smoke's --hash-csv.

usage: check-hashes.py VERIFY_CSV EXPECTED_CSV [--column auto|gpu0|gpu1|owner|both]

Columns of VERIFY_CSV: frame,owner,hash_gpu0,hash_gpu1,hash_owner,match
(round 1 files without owner/hash_owner are accepted too).

--column picks what must equal the expected hash of each frame:
  owner  the GPU that rendered the frame (afr; default when the file has it
         and any frame is owned by GPU1)
  both   hash_gpu0 and hash_gpu1 (broadcast; default otherwise)
  gpu0   what GPU0 presents (afr with GPU1 frames copied to GPU0)
  gpu1
Prints one summary line; exit 0 = every frame as expected.
SPDX-License-Identifier: MIT
"""
import csv
import sys


def main(argv):
    args = [a for a in argv[1:] if not a.startswith("--column")]
    column = "auto"
    for i, a in enumerate(argv):
        if a.startswith("--column="):
            column = a.split("=", 1)[1]
        elif a == "--column" and i + 1 < len(argv):
            column = argv[i + 1]
            if column in args:
                args.remove(column)
    if len(args) != 2:
        print(__doc__)
        return 2
    verify_path, expected_path = args

    with open(expected_path, newline="") as f:
        expected = {int(r["frame"]): r["expected_hash"].lower() for r in csv.DictReader(f)}
    with open(verify_path, newline="") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        print("check-hashes: FAIL, verify CSV is empty")
        return 1

    has_owner = "owner" in rows[0]
    if column == "auto":
        column = "owner" if has_owner and any(r["owner"] == "1" for r in rows) else "both"

    bad = []
    per_owner = {}
    for r in rows:
        frame = int(r["frame"])
        owner = r.get("owner", "0")
        per_owner[owner] = per_owner.get(owner, 0) + 1
        want = expected.get(frame)
        if want is None:
            bad.append((frame, "no expected hash"))
            continue
        got = {
            "owner": [r.get("hash_owner", r["hash_gpu0"])],
            "both": [r["hash_gpu0"], r["hash_gpu1"]],
            "gpu0": [r["hash_gpu0"]],
            "gpu1": [r["hash_gpu1"]],
        }[column]
        if any(g.lower() != want for g in got):
            bad.append((frame, f"owner {owner} got {'/'.join(got)} want {want}"))

    frames = len(rows)
    first, last = int(rows[0]["frame"]), int(rows[-1]["frame"])
    contiguous = [int(r["frame"]) for r in rows] == list(range(first, first + frames))
    owners = ", ".join(f"GPU{k}={v}" for k, v in sorted(per_owner.items()))
    ok = not bad and contiguous and frames == len(expected)
    print(f"check-hashes: {'PASS' if ok else 'FAIL'} column={column} frames={frames} "
          f"({first}..{last}, contiguous={contiguous}, expected {len(expected)}) "
          f"owners: {owners} mismatches={len(bad)}")
    for frame, why in bad[:10]:
        print(f"  frame {frame}: {why}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
