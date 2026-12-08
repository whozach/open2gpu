// Open2GPU core: logical owner mode tests (CPU only). SPDX-License-Identifier: MIT
//
// docs/logical-owner-mode.md. Frame owners (warm-up, splits, routes, where calls really run),
// the stale-read rule against a two-GPU content model (every read of an old copy found, no
// other), logical and AFR bookkeeping on the same call stream (the same cross lines and
// numbers; only the markers differ), the TAA history case, the work counters and the first
// cross position statistics, and the lines read back by the profile reader: a logical log is
// refused, the same stream in AFR mode builds an entry.
//
// Usage: o2g_logical_owner_tests   (O2G_FUZZ_SEED=<n> changes the random streams' seeds)
#include "afr/logical_owners.h"
#include "profile/title_profile.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

using namespace o2g::core;
namespace prof = o2g::core::profile;

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                          \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(c)) {                                                       \
            ++g_fail;                                                     \
            std::printf("FAIL %s:%d  %s\n", __func__, __LINE__, #c);     \
        }                                                                 \
    } while (0)
#define CHECK_EQ(a, b)                                                                                    \
    do {                                                                                                  \
        ++g_checks;                                                                                       \
        if (!((a) == (b))) {                                                                              \
            ++g_fail;                                                                                     \
            std::printf("FAIL %s:%d  %s == %s\n", __func__, __LINE__, #a, #b);                           \
        }                                                                                                 \
    } while (0)

using Access = StepFDetector::Access;
using Call = StepFDetector::Call;

static const char* kRtDesc = "texture2d 64x64 x1 format 28 mips 1 samples 1, bind 0x28";  // render target + SRV

static Access res(uint64_t key, uint64_t bytes = 16384, bool full = true, const char* via = "PS SRV") {
    Access a;
    a.key = key;
    a.bytes = bytes;
    a.desc = kRtDesc;
    a.via = via;
    a.full = full;
    return a;
}

// ------------------------------------------------------------------ owners
static void testModes() {
    OwnerMode m = OwnerMode::Afr;
    CHECK(parseOwnerMode("logical", m) && m == OwnerMode::Logical);
    CHECK(parseOwnerMode("afr", m) && m == OwnerMode::Afr);
    CHECK(parseOwnerMode("broadcast", m) && m == OwnerMode::Broadcast);
    m = OwnerMode::Afr;
    CHECK(!parseOwnerMode("Logical", m) && m == OwnerMode::Afr);
    CHECK(!parseOwnerMode("logical ", m));
    CHECK(!parseOwnerMode("", m));
    CHECK(!parseOwnerMode("1", m));
    CHECK_EQ(std::string(ownerModeName(OwnerMode::Logical)), "logical");
    CHECK_EQ(std::string(ownerModeName(OwnerMode::Afr)), "afr");
    CHECK_EQ(std::string(ownerModeName(OwnerMode::Broadcast)), "broadcast");
}

static void testOwners() {
    bool threw = false;
    try {
        FrameOwners o(OwnerMode::Logical, {1, 1, 1});
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
    threw = false;
    try {
        FrameOwners o(OwnerMode::Logical, {1});
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
    threw = false;
    try {
        FrameOwners o(OwnerMode::Afr, {0, 1});
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    for (uint32_t warm : {0u, 1u, 3u}) {
        for (auto split : {std::vector<uint32_t>{1, 1}, std::vector<uint32_t>{2, 3}, std::vector<uint32_t>{3, 1}}) {
            FrameOwners afr(OwnerMode::Afr, split, warm), lg(OwnerMode::Logical, split, warm),
                bc(OwnerMode::Broadcast, split, warm);
            FrameRouter router(split);
            CHECK(afr.needsSecondDevice() && bc.needsSecondDevice() && !lg.needsSecondDevice());
            CHECK(afr.splits() && lg.splits() && !bc.splits());
            uint64_t on[2] = {0, 0};
            for (uint64_t f = 0; f < 200; ++f) {
                afr.startFrame(f), lg.startFrame(f), bc.startFrame(f);
                const bool isWarm = f < warm;
                const uint32_t want = isWarm ? 0u : router.deviceFor(f);
                CHECK_EQ(afr.warm(), isWarm);
                CHECK_EQ(afr.owner(), want);
                CHECK_EQ(lg.owner(), want);  // the logical owner is AFR's owner
                CHECK_EQ(afr.frame(), f);
                // routes: actions on the owner after the warm-up, the rest on both
                const uint32_t ownerBits = want ? kOnGpu1 : kOnGpu0;
                CHECK_EQ(afr.route(true), isWarm ? kOnBoth : ownerBits);
                CHECK_EQ(lg.route(true), isWarm ? kOnBoth : ownerBits);
                CHECK_EQ(afr.route(false), kOnBoth);
                CHECK_EQ(lg.route(false), kOnBoth);
                // where calls really run: logical only ever on GPU0
                CHECK_EQ(lg.runOn(lg.route(true)), kOnGpu0);
                CHECK_EQ(lg.runOn(kOnBoth), kOnGpu0);
                CHECK_EQ(lg.runOn(kOnGpu1), kOnGpu0);
                CHECK_EQ(afr.runOn(afr.route(true)), afr.route(true));
                CHECK_EQ(lg.renderer(), 0u);
                CHECK_EQ(afr.renderer(), want);
                // broadcast: GPU0 owns everything, every call on both
                CHECK(bc.warm() && bc.owner() == 0 && bc.route(true) == kOnBoth && bc.renderer() == 0);
                ++on[lg.owner()];
            }
            if (warm == 0) {  // full periods: the owners follow the split exactly
                const uint64_t period = split[0] + split[1];
                CHECK_EQ(on[0] * period, 200 * split[0]);
                CHECK_EQ(on[1] * period, 200 * split[1]);
            }
        }
    }
}

// ------------------------------------------------------------------ stale tracker
static void testTrackerBasics() {
    StaleTracker t;
    std::vector<StaleRead> seen;
    auto rec = [&](const StaleRead& c) { seen.push_back(c); };
    CHECK_EQ(t.read(1, kOnBoth, rec), 0u);  // never written: untracked, both have it
    CHECK_EQ(t.holders(1), kOnBoth);
    CHECK_EQ(t.write(1, kOnGpu1, true, 5, rec), 0u);
    CHECK_EQ(t.holders(1), kOnGpu1);
    CHECK_EQ(t.read(1, kOnGpu1, rec), 0u);  // the writer has it
    CHECK_EQ(t.read(1, kOnGpu0, rec), 1u);
    CHECK(seen.size() == 1 && seen[0].gpu == 0 && seen[0].writer == 1 && seen[0].writtenFrame == 5 &&
          seen[0].firstForResource);
    CHECK_EQ(t.read(1, kOnGpu0, rec), 0u);  // counted once per write and GPU
    CHECK_EQ(t.holders(1), kOnBoth);
    // a second write: a new cross, no longer the first for the resource
    CHECK_EQ(t.write(1, kOnGpu0, true, 6, rec), 0u);
    CHECK_EQ(t.read(1, kOnBoth, rec), 1u);
    CHECK(seen.size() == 2 && seen[1].gpu == 1 && seen[1].writer == 0 && seen[1].writtenFrame == 6 &&
          !seen[1].firstForResource);
    // partial write = a read first
    CHECK_EQ(t.write(1, kOnGpu1, true, 7, rec), 0u);
    CHECK_EQ(t.write(1, kOnGpu0, false, 8, rec), 1u);
    CHECK(seen.size() == 3 && seen[2].gpu == 0 && seen[2].writer == 1);
    CHECK_EQ(t.holders(1), kOnGpu0);
    // full write of the other GPU: no read
    CHECK_EQ(t.write(1, kOnGpu1, true, 9, rec), 0u);
    CHECK_EQ(seen.size(), size_t(3));
    // discard: nothing to carry over
    t.discard(1);
    CHECK_EQ(t.read(1, kOnBoth, rec), 0u);
    // a write on both: both have it
    CHECK_EQ(t.write(2, kOnBoth, true, 9, rec), 0u);
    CHECK_EQ(t.read(2, kOnBoth, rec), 0u);
    // a write that runs nowhere changes nothing
    CHECK_EQ(t.write(3, 0u, true, 9, rec), 0u);
    CHECK_EQ(t.holders(3), kOnBoth);
    CHECK_EQ(t.tracked(), size_t(2));
    // forget: the key starts over (a new object), and its first cross is first again
    t.write(4, kOnGpu1, true, 10, rec);
    t.read(4, kOnGpu0, rec);
    CHECK(seen.back().firstForResource);
    t.write(4, kOnGpu1, true, 11, rec);
    t.forget(4);
    CHECK_EQ(t.read(4, kOnGpu0, rec), 0u);
    t.write(4, kOnGpu1, true, 12, rec);
    t.read(4, kOnGpu0, rec);
    CHECK(seen.back().firstForResource && seen.back().writtenFrame == 12);
    // reading on no GPU: nothing
    t.write(5, kOnGpu1, true, 13, rec);
    CHECK_EQ(t.read(5, 0u, rec), 0u);
}

// A random call stream, replayed on both a two-GPU content model (each GPU keeps a version of
// each resource; a read sees stale data when its version is not the latest) and the detector.
struct Op {
    enum Kind { Draw, Dispatch, OwnerOnly, Both, Discard, Forget, Present } kind;
    bool indirect = false;
    std::vector<Access> reads, writes;
    uint64_t key = 0;
};

static std::vector<Op> randomStream(uint32_t seed, uint32_t frames, uint32_t keys) {
    std::mt19937 rng(seed);
    auto pick = [&](uint32_t n) { return uint32_t(rng() % n); };
    std::vector<Op> ops;
    for (uint32_t f = 0; f < frames; ++f) {
        uint32_t calls = pick(9);
        for (uint32_t c = 0; c < calls; ++c) {
            Op op;
            uint32_t k = pick(20);
            op.kind = k < 9 ? Op::Draw : k < 13 ? Op::Dispatch : k < 15 ? Op::OwnerOnly : k < 18 ? Op::Both
                                                              : k < 19 ? Op::Discard : Op::Forget;
            if (op.kind == Op::Discard || op.kind == Op::Forget) {
                op.key = 1 + pick(keys);
            } else {
                op.indirect = (op.kind == Op::Draw || op.kind == Op::Dispatch) && pick(4) == 0;
                for (uint32_t r = pick(4); r; --r) op.reads.push_back(res(1 + pick(keys), 1024 * (1 + pick(64))));
                for (uint32_t w = pick(3); w; --w)
                    op.writes.push_back(res(1 + pick(keys), 1024 * (1 + pick(64)), pick(3) != 0, "RTV"));
            }
            ops.push_back(op);
        }
        Op p;
        p.kind = Op::Present;
        ops.push_back(p);
    }
    return ops;
}

struct Model {  // two GPUs, a version per resource and GPU
    struct R {
        uint64_t latest = 0, have[2] = {0, 0};
    };
    std::map<uint64_t, R> r;
    // stale reads found: (op index, gpu, key)
    std::set<std::tuple<size_t, uint32_t, uint64_t>> stale;
    uint64_t next = 1;
    void read(size_t op, uint64_t key, uint32_t gpus) {
        R& x = r[key];
        for (uint32_t g = 0; g < 2; ++g)
            if ((gpus >> g) & 1)
                if (x.have[g] != x.latest) {
                    stale.insert({op, g, key});
                    x.have[g] = x.latest;  // what step F reports is then copied over
                }
    }
    void write(size_t op, uint64_t key, uint32_t gpus, bool full) {
        if (!full) read(op, key, gpus);
        R& x = r[key];
        x.latest = next++;
        for (uint32_t g = 0; g < 2; ++g)
            if ((gpus >> g) & 1) x.have[g] = x.latest;
    }
};

struct Run {
    std::vector<std::string> log;
    std::vector<StepFDetector::FrameRecord> frames;
    std::vector<std::string> end;
    std::set<std::tuple<size_t, uint32_t, uint64_t>> stale;  // from the detector, per GPU
    std::vector<uint32_t> routes;
};

static Run replay(const std::vector<Op>& ops, OwnerMode mode, const std::vector<uint32_t>& split, uint32_t warm,
                  bool detect = true) {
    Run run;
    StepFDetector::Options o;
    o.mode = mode, o.split = split, o.warmupFrames = warm, o.detect = detect;
    StepFDetector d(o, [&](const std::string& l) { run.log.push_back(l); });
    for (size_t i = 0; i < ops.size(); ++i) {
        const Op& op = ops[i];
        switch (op.kind) {
            case Op::Present: run.frames.push_back(d.present()); break;
            case Op::Discard: d.discard(op.key); break;
            case Op::Forget: d.forget(op.key); break;
            default: {
                Call c = op.kind == Op::Draw ? Call::Draw : op.kind == Op::Dispatch ? Call::Dispatch
                                                       : op.kind == Op::OwnerOnly ? Call::OwnerOnly : Call::Both;
                run.routes.push_back(d.call(c, op.indirect, op.reads, op.writes));
            }
        }
    }
    run.end = d.finish();
    return run;
}

static void testAgainstContentModel(uint32_t seed0) {
    for (uint32_t s = 0; s < 400; ++s) {
        const uint32_t seed = seed0 + s;
        const std::vector<uint32_t> split = s % 3 == 0 ? std::vector<uint32_t>{1, 1}
                                            : s % 3 == 1 ? std::vector<uint32_t>{2, 3} : std::vector<uint32_t>{3, 2};
        const uint32_t warm = s % 4;
        std::vector<Op> ops = randomStream(seed, 40, 1 + s % 7);
        // the model runs AFR: each call on its route
        Model m;
        FrameOwners owners(OwnerMode::Afr, split, warm);
        uint64_t frame = 0;
        for (size_t i = 0; i < ops.size(); ++i) {
            const Op& op = ops[i];
            if (op.kind == Op::Present) {
                owners.startFrame(++frame);
                continue;
            }
            if (op.kind == Op::Discard) {
                auto& x = m.r[op.key];
                x.have[0] = x.have[1] = x.latest;
                continue;
            }
            if (op.kind == Op::Forget) {
                m.r.erase(op.key);
                continue;
            }
            uint32_t route = owners.route(op.kind != Op::Both);
            for (auto& a : op.reads) m.read(i, a.key, route);
            for (auto& a : op.writes) m.write(i, a.key, route, a.full);
        }
        // the detector, both owner modes: as many stale reads (per frame) as the model found
        for (OwnerMode mode : {OwnerMode::Logical, OwnerMode::Afr}) {
            Run run = replay(ops, mode, split, warm);
            std::map<uint64_t, uint64_t> modelPerFrame;
            uint64_t fr = 0;
            for (size_t i = 0; i < ops.size(); ++i) {
                if (ops[i].kind == Op::Present) ++fr;
                else
                    for (auto& x : m.stale)
                        if (std::get<0>(x) == i) ++modelPerFrame[fr];
            }
            for (auto& rec : run.frames) CHECK_EQ(rec.crossCount, modelPerFrame[rec.frame]);
        }
        // per op and GPU: a bare tracker driven by the same routes gives the model's set exactly
        StaleTracker t;
        FrameOwners ow(OwnerMode::Logical, split, warm);
        uint64_t f = 0;
        std::set<std::tuple<size_t, uint32_t, uint64_t>> got;
        for (size_t i = 0; i < ops.size(); ++i) {
            const Op& op = ops[i];
            if (op.kind == Op::Present) {
                ow.startFrame(++f);
                continue;
            }
            if (op.kind == Op::Discard) {
                t.discard(op.key);
                continue;
            }
            if (op.kind == Op::Forget) {
                t.forget(op.key);
                continue;
            }
            uint32_t route = ow.route(op.kind != Op::Both);
            for (auto& a : op.reads) t.read(a.key, route, [&](const StaleRead& c) { got.insert({i, c.gpu, a.key}); });
            for (auto& a : op.writes)
                t.write(a.key, route, a.full, f, [&](const StaleRead& c) { got.insert({i, c.gpu, a.key}); });
        }
        CHECK(got == m.stale);
        if (got != m.stale) {
            std::printf("  seed %u: tracker %zu stale reads, model %zu\n", seed, got.size(), m.stale.size());
            return;
        }
    }
}

// Logical and AFR bookkeeping of the same stream: the same cross lines, summary, work and
// position lines, per-frame counts and owners; only the markers and where calls run differ.
static void testLogicalEqualsAfr(uint32_t seed0) {
    for (uint32_t s = 0; s < 200; ++s) {
        const std::vector<uint32_t> split = s % 2 ? std::vector<uint32_t>{2, 3} : std::vector<uint32_t>{1, 1};
        std::vector<Op> ops = randomStream(seed0 + 1000 + s, 60, 2 + s % 9);
        Run a = replay(ops, OwnerMode::Afr, split, s % 3), l = replay(ops, OwnerMode::Logical, split, s % 3);
        CHECK(!a.log.empty() && !l.log.empty());
        CHECK_EQ(a.log.front(), detectOnLine(false));
        CHECK_EQ(l.log.front(), detectOnLine(true));
        CHECK(l.log.front().find("logical owners") != std::string::npos);
        // cross lines: identical, in the same order
        std::vector<std::string> ac, lc;
        for (auto& x : a.log)
            if (x.rfind("O2G: step F: GPU", 0) == 0) ac.push_back(x);
        for (auto& x : l.log)
            if (x.rfind("O2G: step F: GPU", 0) == 0) lc.push_back(x);
        CHECK(ac == lc);
        // end lines: logical = the owners line, then AFR's lines unchanged
        CHECK(l.end.size() == a.end.size() + 1 && l.end[0] == ownersLogicalLine());
        CHECK(std::vector<std::string>(l.end.begin() + 1, l.end.end()) == a.end);
        CHECK(a.routes == l.routes);
        CHECK_EQ(a.frames.size(), l.frames.size());
        for (size_t i = 0; i < a.frames.size() && i < l.frames.size(); ++i) {
            // the CSV rows differ only in the renderer column
            StepFDetector::FrameRecord ar = a.frames[i];
            ar.renderer = 0;
            CHECK_EQ(StepFDetector::csvRow(ar), StepFDetector::csvRow(l.frames[i]));
            CHECK_EQ(a.frames[i].owner, l.frames[i].owner);
            CHECK_EQ(l.frames[i].renderer, 0u);           // every frame ran on GPU0
            CHECK_EQ(a.frames[i].renderer, a.frames[i].owner);
            CHECK_EQ(a.frames[i].crossCount, l.frames[i].crossCount);
            CHECK_EQ(a.frames[i].crossBytes, l.frames[i].crossBytes);
            CHECK_EQ(a.frames[i].firstCrossAt, l.frames[i].firstCrossAt);
        }
        if (g_fail) return;
    }
}

// The TAA-style history case: each frame reads the image the previous frame wrote. A cross in
// every frame whose owner differs from the previous frame's: 1:1 -> 118 of 120 frames, 2:3 -> 95
// (the counts of the fork's CPU run on lavapipe, docs in the shared test notes).
static Run taa(OwnerMode mode, std::vector<uint32_t> split, uint32_t frames = 120) {
    std::vector<Op> ops;
    for (uint32_t f = 0; f < frames; ++f) {
        Op d;
        d.kind = Op::Draw;
        if (f) d.reads.push_back(res(100 + (f - 1) % 2, 14745600, true, "PS SRV"));
        d.writes.push_back(res(100 + f % 2, 14745600, true, "RTV"));
        ops.push_back(d);
        Op p;
        p.kind = Op::Present;
        ops.push_back(p);
    }
    return replay(ops, mode, split, 1);
}

static void testTaaHistory() {
    for (OwnerMode mode : {OwnerMode::Logical, OwnerMode::Afr}) {
        Run r = taa(mode, {1, 1});
        uint64_t with = 0;
        for (auto& f : r.frames) with += f.crossCount ? 1 : 0;
        CHECK_EQ(with, 118u);
        for (auto& f : r.frames) {
            CHECK(f.crossCount <= 1);
            CHECK_EQ(f.firstCrossAt, std::string(f.crossCount ? "0.000" : ""));
        }
        Run r23 = taa(mode, {2, 3});
        uint64_t with23 = 0;
        FrameRouter router(std::vector<uint32_t>{2, 3});
        for (size_t i = 0; i < r23.frames.size(); ++i) {
            with23 += r23.frames[i].crossCount ? 1 : 0;
            // a cross exactly where the owner changes (frame 1 follows the warm-up frame: no cross)
            bool change = i >= 2 && router.deviceFor(i) != router.deviceFor(i - 1);
            CHECK_EQ(r23.frames[i].crossCount, uint64_t(change ? 1 : 0));
        }
        CHECK_EQ(with23, 95u);
        // two images: each crosses once and is reported once
        uint64_t lines = 0;
        for (auto& x : r.log) lines += x.rfind("O2G: step F: GPU", 0) == 0;
        CHECK_EQ(lines, 2u);
        prof::Detection d = prof::parseDetectionLog([&] {
            std::string t;
            for (auto& x : r.log) t += x + "\n";
            return t;
        }());
        CHECK_EQ(d.resources, 2u);
        CHECK_EQ(d.framesWith, 118u);
        CHECK_EQ(d.frames, 120u);
        CHECK_EQ(d.maxReads, 1u);
        CHECK_EQ(d.crossPosLines, 1);
        CHECK_EQ(d.crossPosFrames, 118u);
        CHECK(d.crossPosMin == 0 && d.crossPosMedian == 0 && d.crossPosP90 == 0);
        CHECK_EQ(d.logical, mode == OwnerMode::Logical);
        CHECK_EQ(d.crosses.size(), size_t(2));
        CHECK(d.crosses.size() == 2 && d.crosses[0].kib == 14400 && d.crosses[0].via == "PS SRV");
        CHECK(d.crosses.size() == 2 && d.crosses[0].frame == 2 && d.crosses[0].writtenFrame == 1 &&
              d.crosses[0].gpu == 0 && d.crosses[0].writer == 1);
    }
}

// ------------------------------------------------------------------ work counter and statistics
static void testWorkCounter() {
    WorkCounter w;
    CHECK_EQ(w.positionLine(), std::string("O2G: step F first cross position: 0 frames, none"));
    CHECK_EQ(w.workLine(), std::string("O2G: step F work per frame: draws 0.000 (indirect 0.000), dispatches 0.000 "
                                       "(indirect 0.000); 0 frames"));
    // frame 0: draws d d(i) D(i) d, first cross at index 2 of 4 -> 0.500
    CHECK_EQ(w.action(false, false), 0u);
    CHECK_EQ(w.action(false, true), 1u);
    CHECK_EQ(w.action(true, true), 2u);
    w.crossAt(2);
    CHECK_EQ(w.action(false, false), 3u);
    w.crossAt(3);  // only the first counts
    CHECK_EQ(w.current().firstCross, int64_t(2));
    CHECK_EQ(w.firstCrossText(), std::string("0.500"));
    w.endFrame();
    CHECK_EQ(w.current().draws, 0u);
    CHECK_EQ(w.firstCrossText(), std::string(""));
    // frame 1: no cross
    w.action(true, false);
    w.endFrame();
    // frames 2..9: positions 0/10 .. 7/10 (index i of 10 actions)
    for (int f = 0; f < 8; ++f) {
        for (int a = 0; a < 10; ++a) w.action(a % 2 == 1, false);
        w.crossAt(uint64_t(f));
        w.endFrame();
    }
    // positions: 0.5, 0.0, 0.1, ..., 0.7 -> sorted 0,.1,.2,.3,.4,.5,.5,.6,.7 (n = 9)
    // median v[4] = 0.4; p90 = ceil(8.1) = 9th = 0.7
    CHECK_EQ(w.positionLine(),
             std::string("O2G: step F first cross position: 9 frames, min 0.000, median 0.400, p90 0.700"));
    CHECK_EQ(w.frames(), 10u);
    // draws: 3 + 0 + 8*5 = 43, indirect 1; dispatches: 1 + 1 + 8*5 = 42, indirect 1
    CHECK_EQ(w.workLine(), std::string("O2G: step F work per frame: draws 4.300 (indirect 0.100), dispatches 4.200 "
                                       "(indirect 0.100); 10 frames"));

    // median = lower middle for an even count, p90 = nearest rank
    WorkCounter e;
    for (int f = 0; f < 10; ++f) {
        for (int a = 0; a < 10; ++a) e.action(false, false);
        e.crossAt(uint64_t(9 - f));
        e.endFrame();
    }
    // 0.0 .. 0.9: median v[4] = 0.4 (not 0.45), p90 = 9th = 0.8 (not 0.9)
    CHECK_EQ(e.positionLine(),
             std::string("O2G: step F first cross position: 10 frames, min 0.000, median 0.400, p90 0.800"));
    WorkCounter one;
    one.action(false, false);
    one.crossAt(0);
    one.endFrame();
    CHECK_EQ(one.positionLine(),
             std::string("O2G: step F first cross position: 1 frames, min 0.000, median 0.000, p90 0.000"));
    // p90 of 11 values: ceil(9.9) = 10th smallest
    WorkCounter el;
    for (int f = 0; f < 11; ++f) {
        for (int a = 0; a < 20; ++a) el.action(false, false);
        el.crossAt(uint64_t(f));
        el.endFrame();
    }
    CHECK_EQ(el.positionLine(),
             std::string("O2G: step F first cross position: 11 frames, min 0.000, median 0.250, p90 0.450"));
    CHECK_EQ(fixed3(0.0005), std::string("0.001"));
    CHECK_EQ(fixed3(1.0), std::string("1.000"));
}

// Indirect arguments are a read; only draws and dispatches move the index; copies' crosses
// count but are no first-cross position.
static void testDetectorCalls() {
    std::vector<std::string> log;
    StepFDetector::Options o;
    o.mode = OwnerMode::Logical;
    o.warmupFrames = 0;
    StepFDetector d(o, [&](const std::string& l) { log.push_back(l); });
    CHECK_EQ(log.size(), size_t(1));
    // frame 0, owner GPU0: a dispatch writes the args buffer (UAV) on GPU0
    CHECK_EQ(d.call(Call::Dispatch, false, {}, {res(7, 4096, true, "CS UAV")}), kOnGpu0);
    CHECK_EQ(d.call(Call::Both, false, {}, {res(8, 2048, true, "upload")}), kOnBoth);
    auto r0 = d.present();
    CHECK(r0.owner == 0 && r0.renderer == 0 && r0.crossCount == 0 && r0.firstCrossAt.empty());
    CHECK_EQ(r0.work.dispatches, 1u);
    // frame 1, owner GPU1: a copy on the owner reads 7 (stale on GPU1), then two draws, the
    // second indirect through 7 (already counted) and reading 8 (uploaded to both)
    CHECK_EQ(d.call(Call::OwnerOnly, false, {res(7, 4096, true, "copy source")}, {res(9, 4096, true, "copy dest")}),
             kOnGpu1);
    CHECK_EQ(d.owners().runOn(kOnGpu1), kOnGpu0);
    d.call(Call::Draw, false, {res(8, 2048)}, {});
    d.call(Call::Draw, true, {res(7, 4096, true, "indirect arguments")}, {});
    auto r1 = d.present();
    CHECK_EQ(r1.owner, 1u);
    CHECK_EQ(r1.renderer, 0u);
    CHECK_EQ(r1.crossCount, 1u);
    CHECK_EQ(r1.crossBytes, 4096u);
    CHECK_EQ(r1.firstCrossAt, std::string(""));  // the cross was in a copy, not a draw
    CHECK(r1.work.draws == 2 && r1.work.drawsIndirect == 1);
    // frame 2, owner GPU0: an indirect draw through 9 (written on GPU1 in frame 1) at index 1 of 2
    d.call(Call::Draw, false, {res(8, 2048)}, {});
    d.call(Call::Draw, true, {res(9, 4096, true, "indirect arguments")}, {});
    auto r2 = d.present();
    CHECK_EQ(r2.crossCount, 1u);
    CHECK_EQ(r2.firstCrossAt, std::string("0.500"));
    CHECK_EQ(StepFDetector::csvRow(r2), std::string("2,0,0,1,4096,2,1,0,0,0.500"));
    CHECK_EQ(std::string(StepFDetector::csvColumns()),
             std::string("frame,owner,renderer,cross_count,cross_bytes,draws,draws_indirect,dispatches,"
                         "dispatches_indirect,first_cross_at"));
    // cross lines name the frame, the writer and how
    std::vector<std::string> crosses;
    for (auto& l : log)
        if (l.rfind("O2G: step F: GPU", 0) == 0) crosses.push_back(l);
    CHECK_EQ(crosses.size(), size_t(2));
    CHECK(crosses.size() == 2 &&
          crosses[0] == std::string("O2G: step F: GPU1 reads ") + kRtDesc +
                            " (4 KiB) via copy source in frame 1; last written on GPU0 in frame 0: AFR reads stale "
                            "data here");
    CHECK(crosses.size() == 2 && crosses[1].find("GPU0 reads ") != std::string::npos &&
          crosses[1].find("via indirect arguments in frame 2; last written on GPU1 in frame 1") != std::string::npos);
    auto end = d.finish();
    CHECK_EQ(end.size(), size_t(4));
    CHECK(end.size() == 4 && end[0] == ownersLogicalLine());
    CHECK(end.size() == 4 &&
          end[1] == "O2G: step F detection summary: 2 resources read on a GPU without their current contents; 2 of 3 "
                    "frames had such reads; per frame avg 0.666667 reads (max 1), 0.00260417 MiB");
    CHECK(end.size() == 4 && end[2] == "O2G: step F work per frame: draws 1.333 (indirect 0.667), dispatches 0.333 "
                                       "(indirect 0.000); 3 frames");
    CHECK(end.size() == 4 && end[3] == "O2G: step F first cross position: 1 frames, min 0.500, median 0.500, p90 0.500");
    CHECK(d.finish().empty());  // once
    CHECK_EQ(d.crossResources(), 2u);
    CHECK_EQ(d.framesWithCross(), 2u);
}

// Detection off: owners and work counters only; broadcast: no owners, no lines.
static void testDetectOffAndBroadcast() {
    std::vector<Op> ops = randomStream(77, 30, 5);
    Run off = replay(ops, OwnerMode::Logical, {1, 1}, 1, false);
    for (auto& l : off.log) CHECK(l.rfind("O2G: step F: GPU", 0) != 0 && l.find("detection on") == std::string::npos);
    CHECK_EQ(off.end.size(), size_t(2));
    CHECK(off.end.size() == 2 && off.end[0] == ownersLogicalLine() && off.end[1].rfind("O2G: step F work per frame: ", 0) == 0);
    for (auto& f : off.frames) CHECK(f.crossCount == 0 && f.firstCrossAt.empty());
    std::string text;
    for (auto& l : off.log) text += l + "\n";
    prof::Detection d = prof::parseDetectionLog(text);
    CHECK(d.logical && !d.on && d.workLines == 1 && d.brokenCounterLines == 0);
    prof::BuildInput in;
    in.id = "t", in.name = "T", in.exe = "t.exe";
    CHECK(!prof::buildTitle(in, d).ok);

    Run afrOff = replay(ops, OwnerMode::Afr, {1, 1}, 1, false);
    CHECK_EQ(afrOff.end.size(), size_t(1));  // the work line only
    CHECK(afrOff.log.size() == 1 && afrOff.log[0].rfind("O2G: step F work per frame: ", 0) == 0);

    Run bc = replay(ops, OwnerMode::Broadcast, {1, 1}, 1, true);
    CHECK(bc.log.empty() && bc.end.empty());  // detection needs owners
    for (auto& f : bc.frames) CHECK(f.owner == 0 && f.renderer == 0 && f.crossCount == 0);
    for (auto r : bc.routes) CHECK_EQ(r, kOnBoth);
}

// The profile reader: a logical log is refused, the same stream in AFR mode builds an entry with
// the numbers the detector counted; the counter lines read back exactly.
static void testProfileRoundTrip() {
    std::vector<Op> ops;
    // 150 frames: TAA history plus a GPU-written indirect-args buffer read at the end of the frame
    for (uint32_t f = 0; f < 150; ++f) {
        Op a;
        a.kind = Op::Dispatch;
        a.writes.push_back(res(300, 65536, true, "CS UAV"));
        a.writes.back().desc = "buffer 65536 bytes, bind 0x80, misc 0x10";
        ops.push_back(a);
        for (int i = 0; i < 3; ++i) {
            Op d;
            d.kind = Op::Draw;
            d.writes.push_back(res(200 + f % 2, 14745600, false, "RTV"));
            ops.push_back(d);
        }
        Op h;
        h.kind = Op::Draw;
        if (f) h.reads.push_back(res(200 + (f - 1) % 2, 14745600, true, "PS SRV"));
        h.indirect = true;
        ops.push_back(h);
        Op p;
        p.kind = Op::Present;
        ops.push_back(p);
    }
    auto text = [](const Run& r) {
        std::string t = "info:  DXVK: v2.x\n";
        for (auto& l : r.log) t += (l.rfind("O2G: step F: GPU", 0) == 0 ? "warn:  " : "info:  ") + l + "\n";
        return t;
    };
    prof::BuildInput in;
    in.id = "history-test", in.name = "History test", in.exe = "history.exe";
    in.runRef = "runs/x", in.logSha256 = std::string(64, 'a');
    for (auto split : {std::vector<uint32_t>{1, 1}, std::vector<uint32_t>{2, 3}}) {
        Run l = replay(ops, OwnerMode::Logical, split, 1), a = replay(ops, OwnerMode::Afr, split, 1);
        prof::Detection dl = prof::parseDetectionLog(text(l)), da = prof::parseDetectionLog(text(a));
        CHECK(dl.logical && dl.on);
        CHECK(!da.logical && da.on);
        prof::BuildResult bl = prof::buildTitle(in, dl), ba = prof::buildTitle(in, da);
        CHECK(!bl.ok && bl.error.find("logical owners on one GPU") != std::string::npos);
        CHECK(ba.ok);
        if (!ba.ok) std::printf("  afr build: %s\n", ba.error.c_str());
        // the same numbers on both sides
        CHECK_EQ(dl.resources, da.resources);
        CHECK_EQ(dl.framesWith, da.framesWith);
        CHECK_EQ(dl.frames, 150u);
        CHECK_EQ(dl.crosses.size(), da.crosses.size());
        CHECK_EQ(dl.workLines, 1);
        CHECK_EQ(dl.brokenCounterLines + da.brokenCounterLines + dl.brokenSummaries + da.brokenSummaries, 0);
        CHECK(dl.draws == 4.0 && dl.drawsIndirect == 1.0 && dl.dispatches == 1.0 && dl.dispatchesIndirect == 0.0);
        CHECK_EQ(dl.workFrames, 150u);
        // where it crosses: the history read is the last of 4 actions (index 4 of 5 = 0.8); the
        // partial writes to the current image cross where the owner changes back after a gap
        CHECK(dl.crossPosFrames == da.crossPosFrames && dl.crossPosMedian == da.crossPosMedian);
        CHECK(dl.crossPosMin >= 0 && dl.crossPosP90 <= 1);
        // the summary's frame count equals the frames with records
        uint64_t with = 0, maxc = 0;
        for (auto& f : l.frames) with += f.crossCount ? 1 : 0, maxc = std::max(maxc, f.crossCount);
        CHECK_EQ(dl.framesWith, with);
        CHECK_EQ(dl.maxReads, maxc);
        if (ba.ok) {
            CHECK(ba.title.evidence && ba.title.evidence->frames == 150 && ba.title.evidence->resources == da.resources);
            // render targets crossed: copy; no UAV buffer read stale (written every frame): recompute
            CHECK(ba.title.rule(prof::ResClass::RenderTarget) == prof::Action::Copy);
            CHECK(ba.title.rule(prof::ResClass::UavBuffer) == prof::Action::Recompute);
        }
    }
    // 1:1: the partial writes never cross (the owner wrote that image two frames before), so
    // every crossing frame crosses at the history draw, index 4 of 5 actions = 0.8
    Run l = replay(ops, OwnerMode::Logical, {1, 1}, 1);
    prof::Detection dl = prof::parseDetectionLog(text(l));
    CHECK(dl.crossPosFrames == 148 && dl.crossPosMin == 0.8 && dl.crossPosMedian == 0.8 && dl.crossPosP90 == 0.8);
    // 2:3: after two GPU1 frames, GPU0's partial write reads an image it has not got: the first
    // draw after the dispatch, index 1 of 5 = 0.2
    Run l23 = replay(ops, OwnerMode::Logical, {2, 3}, 1);
    prof::Detection d23 = prof::parseDetectionLog(text(l23));
    CHECK(d23.crossPosFrames > 0 && d23.crossPosMin == 0.2 && d23.crossPosP90 == 0.8);
    // a log cut before the end (no summary) is not a profile either
    std::string cut = text(l);
    cut = cut.substr(0, cut.find("O2G: step F owners: logical"));
    prof::Detection dc = prof::parseDetectionLog(cut);
    CHECK(dc.logical);  // line 1 still marks it
    CHECK(!prof::buildTitle(in, dc).ok);
}

int main() {
    uint32_t seed = 1;
    if (const char* s = std::getenv("O2G_FUZZ_SEED")) seed = uint32_t(std::strtoul(s, nullptr, 10));
    testModes();
    testOwners();
    testTrackerBasics();
    testAgainstContentModel(seed);
    testLogicalEqualsAfr(seed);
    testTaaHistory();
    testWorkCounter();
    testDetectorCalls();
    testDetectOffAndBroadcast();
    testProfileRoundTrip();
    std::printf("logical owner tests: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
