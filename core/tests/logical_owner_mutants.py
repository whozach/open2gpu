#!/usr/bin/env python3
"""Mutation check of the logical owner bookkeeping: each mutant below breaks one rule in
core/afr/logical_owners.cpp; the tests (core/tests/logical_owner_tests.cpp) must fail for every
one. A mutant that survives means a rule no test holds. docs/logical-owner-mode.md.

usage: python3 -I logical_owner_mutants.py [CXX]   (default c++; builds in a temporary folder)
SPDX-License-Identifier: MIT
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CORE = os.path.dirname(HERE)
SRC = os.path.join(CORE, "afr", "logical_owners.cpp")

# (name, original text, replacement); each original must occur exactly once.
MUTANTS = [
    ("warm-up frames ignored", "warm_ = !splits() || frame < warmup_;", "warm_ = !splits();"),
    ("warm-up frames get the router's owner", "owner_ = warm_ ? 0u : router_.deviceFor(frame);",
     "owner_ = router_.deviceFor(frame);"),
    ("logical mode runs calls on the route (a second GPU)",
     "return mode_ == OwnerMode::Logical ? kOnGpu0 : route;", "return route;"),
    ("logical mode renders on the logical owner", "return mode_ == OwnerMode::Logical ? 0u : owner_;",
     "return owner_;"),
    ("calls that are no action run on the owner", "if (action && splits() && !warm_)", "if (splits() && !warm_)"),
    ("a split of three GPUs accepted", "if (split.size() != 2) throw", "if (split.empty()) throw"),
    ("a stale read counted again (not treated as copied)", "st.valid |= uint8_t(1u << g);", ""),
    ("only GPU0's reads checked", "for (uint32_t g = 0; g < 2; ++g) {\n        if (!(gpus",
     "for (uint32_t g = 0; g < 1; ++g) {\n        if (!(gpus"),
    ("a partial write is no read", "uint32_t n = full ? 0 : read(key, gpus, onStale);", "uint32_t n = 0;"),
    ("a write leaves both GPUs current", "st.valid = uint8_t(gpus);", "st.valid = kOnBoth;"),
    ("the writer is always GPU0", "st.writer = gpus == kOnGpu1 ? 1 : 0;", "st.writer = 0;"),
    ("a write that runs nowhere is tracked", "    gpus &= kOnBoth;\n    if (!gpus) return 0;\n", "    gpus &= kOnBoth;\n"),
    ("discard ignored", "if (e != state_.end()) e->second.valid = kOnBoth;", ""),
    ("forget keeps the old object's state", "void StaleTracker::forget(uint64_t key) { state_.erase(key); }",
     "void StaleTracker::forget(uint64_t) {}"),
    ("every cross is the first for its resource", "c.firstForResource = !st.logged;", "c.firstForResource = true;"),
    ("indirect draws not counted", "cur_.drawsIndirect += indirect ? 1 : 0;", ""),
    ("indirect dispatches not counted", "cur_.dispatchesIndirect += indirect ? 1 : 0;", ""),
    ("the last stale read of a frame counts", "if (cur_.firstCross < 0) cur_.firstCross = int64_t(index);",
     "cur_.firstCross = int64_t(index);"),
    ("position over actions + 1", "return actions ? double(f.firstCross) / double(actions) : 0.0;",
     "return actions ? double(f.firstCross) / double(actions + 1) : 0.0;"),
    ("median = upper middle", "median \" + fixed3(v[(n - 1) / 2])", "median \" + fixed3(v[n / 2])"),
    ("p90 not nearest rank", "fixed3(v[(9 * n + 9) / 10 - 1])", "fixed3(v[(9 * n) / 10])"),
    ("a copy's cross sets the first cross position", "if (counted && crossesHere) work_.crossAt(index);",
     "if (crossesHere) work_.crossAt(index);"),
    ("owner-only copies run on both", "owners_.route(kind != Call::Both)",
     "owners_.route(kind == Call::Draw || kind == Call::Dispatch)"),
    ("detection in broadcast mode", "opt_.detect = o.detect && owners_.splits();", "opt_.detect = o.detect;"),
    ("detection-on line without the logical marker", "emit(detectOnLine(o.mode == OwnerMode::Logical));",
     "emit(detectOnLine(false));"),
    ("no owners line in logical mode", "if (logical) out.push_back(ownersLogicalLine());", ""),
    ("work line in broadcast mode", "if (owners_.splits()) out.push_back(work_.workLine());",
     "out.push_back(work_.workLine());"),
    ("every frame counted as having a cross", "if (frameCount_) ++framesWith_;", "++framesWith_;"),
    ("max reads per frame not kept", "maxCount_ = std::max(maxCount_, frameCount_);", ""),
    ("cross bytes not counted", "frameBytes_ += a.bytes;", ""),
    ("a resource counted at every cross", "if (!c.firstForResource) return;", ""),
    ("per-frame counts not reset", "frameCount_ = frameBytes_ = 0;", ""),
    ("the next frame keeps the old owner", "owners_.startFrame(++frame_);", "owners_.startFrame(frame_++);"),
    ("cross line names the written frame as the read frame",
     "\" in frame \" + std::to_string(frame_) + \"; last written on GPU\"",
     "\" in frame \" + std::to_string(c.writtenFrame) + \"; last written on GPU\""),
    ("KiB as thousands", "std::to_string(a.bytes >> 10)", "std::to_string(a.bytes / 1000)"),
    ("summary average over frames + 1", "double frames = double(std::max<uint64_t>(frame_, 1));",
     "double frames = double(frame_ + 1);"),
]


def main():
    cxx = sys.argv[1] if len(sys.argv) > 1 else "c++"
    src = open(SRC).read()
    test_src = os.path.join(HERE, "logical_owner_tests.cpp")
    with tempfile.TemporaryDirectory() as tmp:
        exe = os.path.join(tmp, "t")
        flags = ["-std=c++17", "-O1", "-w", "-I", CORE]
        prof = os.path.join(tmp, "title_profile.o")
        tobj = os.path.join(tmp, "tests.o")
        for s, o in ((os.path.join(CORE, "profile", "title_profile.cpp"), prof), (test_src, tobj)):
            b = subprocess.run(["nice", "-n", "19", cxx, *flags, "-c", s, "-o", o], capture_output=True, text=True)
            if b.returncode != 0:
                print("cannot build", s, b.stderr[-400:])
                return 1
        mutated = os.path.join(tmp, "logical_owners.cpp")

        def build_and_run(text):
            with open(mutated, "w") as f:
                f.write(text)
            b = subprocess.run(["nice", "-n", "19", cxx, *flags, mutated, tobj, prof, "-o", exe],
                               capture_output=True, text=True)
            if b.returncode != 0:
                return None, b.stderr[-400:]
            r = subprocess.run([exe], capture_output=True, text=True, timeout=300,
                               env={**os.environ, "O2G_FUZZ_SEED": "7"})
            return r.returncode, r.stdout[-300:]

        rc, out = build_and_run(src)
        if rc != 0:
            print("the unmutated source does not pass:", out)
            return 1
        caught = 0
        survivors = []
        for name, old, new in MUTANTS:
            if src.count(old) != 1:
                print(f"STALE mutant '{name}': its text does not occur exactly once")
                survivors.append(name)
                continue
            rc, out = build_and_run(src.replace(old, new))
            if rc is None:
                print(f"BUILD mutant '{name}' does not compile: {out}")
                survivors.append(name)
            elif rc == 0:
                print(f"SURVIVED '{name}'")
                survivors.append(name)
            else:
                caught += 1
        print(f"logical owner mutants: {caught}/{len(MUTANTS)} caught")
        return 1 if survivors else 0


if __name__ == "__main__":
    sys.exit(main())
