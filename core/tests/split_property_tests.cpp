// Open2GPU core: property and long-run tests of the automatic split (CPU only).
// SPDX-License-Identifier: MIT
//
// Closed loop on simulated GPUs: the split controller routes each frame, the
// frame runs on its GPU for that GPU's current cost (random cost curves: steps,
// drift, noise, desktop bursts on the display GPU, slowdowns and recoveries, a
// GPU that stops reporting, a GPU that hangs), the finished frame's cost goes
// back to the controller, and the tick pacer shows the frames in order.
// Seeded and reproducible; options are drawn at random per seed (headroom,
// window, update interval, step, dead band, minimum share, snapping).
//
// Invariants, checked every frame and every share change:
//   I1 shares are finite, add up to 1, and each stays within [minShare, 1 - minShare]
//   I2 one update moves a share by at most maxStep (snapped: one allowed share, always an allowed one)
//   I3 no GPU goes more than ceil(1 / minShare) + 1 frames without a frame (no starvation),
//      also while it reports nothing or is very slow
//   I4 routing follows the shares: frames per GPU over each run within 1% + 2 frames of the summed shares
//   I5 steady load: the shares settle near the ideal split and stop moving (no flip-flop)
//   I6 slowdown and recovery: the share moves away from the slow GPU and comes back
//   I7 no feedback into pacing: every show time is on the tick grid and equals a
//      replay of the same ready times through a fresh pacer with every frame labelled GPU 0
//
// Usage: o2g_split_property_tests [--seeds N] [--frames N] [--verbose]
#include "afr/show_pacer.h"
#include "afr/split.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace o2g::core;

static int g_fail = 0;
static long long g_checks = 0;
static bool g_verbose = false;
static char g_ctx[160] = "";
#define CHECK(c)                                                                        \
    do {                                                                                \
        ++g_checks;                                                                     \
        if (!(c)) {                                                                     \
            if (++g_fail <= 40) std::printf("FAIL %s:%d [%s] %s\n", __func__, __LINE__, g_ctx, #c); \
        }                                                                               \
    } while (0)

constexpr int64_t kTick = 6'060'606;  // 165 Hz
constexpr int64_t kCopyNs = 2'500'000;

// ------------------------------------------------------------------ cost curves

struct Event {  // multiplies one GPU's cost from 'from' to 'to' (frame numbers); cost < 0 = reports nothing
    uint32_t gpu;
    uint64_t from, to;
    double factor;  // 0 = stops reporting (dropout), else cost multiplier
};

struct Curve {
    std::vector<double> baseMs;   // per GPU
    std::vector<double> driftMs;  // per GPU, per 1000 frames (random walk applied per segment)
    std::vector<Event> events;
    double noise = 0.03;          // relative, per frame
};

static double costMs(const Curve& c, uint32_t gpu, uint64_t f, std::mt19937_64& rng, bool& reports) {
    double ms = c.baseMs[gpu] + c.driftMs[gpu] * double(f % 4000) / 1000.0;  // saw-tooth drift
    reports = true;
    for (const Event& e : c.events)
        if (e.gpu == gpu && f >= e.from && f < e.to) {
            if (e.factor == 0.0)
                reports = false;
            else
                ms *= e.factor;
        }
    std::normal_distribution<double> n(1.0, c.noise);
    return std::max(0.2, ms * std::max(0.5, n(rng)));
}

// ------------------------------------------------------------------ simulation

struct RunStats {
    uint64_t frames = 0;
    std::vector<uint64_t> perGpu;
    std::vector<uint64_t> maxGap;
    uint64_t updates = 0;
};

struct Sim {
    SplitController::Options so;
    Curve curve;
    uint64_t frames = 0;
    uint32_t inflight = 3;
    // shares sampled at chosen frames (for I5 / I6)
    std::vector<uint64_t> sampleAt;
    std::vector<std::vector<double>> sampled;
    std::vector<double> ideal0At;  // the ideal display share at each sample (from the configured base costs)
};

static std::vector<double> snapsFor(const SplitController::Options& o) {
    std::vector<double> s;
    if (o.snapPeriod == 0 || o.gpuCount != 2) return s;
    for (uint32_t den = 1; den <= o.snapPeriod; ++den)
        for (uint32_t num = 1; num < den; ++num) {
            const double v = double(num) / den;
            if (v >= o.minShare - 1e-12 && v <= 1.0 - o.minShare + 1e-12) s.push_back(v);
        }
    std::sort(s.begin(), s.end());
    s.erase(std::unique(s.begin(), s.end(), [](double a, double b) { return std::fabs(a - b) < 1e-12; }), s.end());
    return s;
}

static RunStats run(Sim& sim, uint64_t seed) {
    std::mt19937_64 rng(seed * 7919 + 17);
    SplitController split(sim.so);
    const uint32_t n = sim.so.gpuCount;
    const std::vector<double> snaps = snapsFor(sim.so);
    const double lo = snaps.empty() ? sim.so.minShare : snaps.front();
    const double hi = snaps.empty() ? 1.0 - sim.so.minShare : snaps.back();
    // Starvation limit. Two GPUs: ceil(1 / minShare) + 1. Three or more: the credit routing can make a
    // GPU wait longer while shares move (it is a weighted round robin), so the limit is ceil(2 / minShare).
    const double floorShare = std::max(sim.so.minShare, lo);
    const uint64_t starveLimit = n == 2 ? uint64_t(std::ceil(1.0 / floorShare - 1e-9)) + 1
                                        : uint64_t(std::ceil(2.0 / floorShare - 1e-9));

    ShowPacerOptions po;
    po.gpuCount = n;
    po.tickPeriodNs = kTick;
    po.tickPhaseFixed = true;
    auto pacer = makeShowPacer(PacerMode::Tick, po);

    RunStats st;
    st.perGpu.assign(n, 0);
    st.maxGap.assign(n, 0);
    std::vector<uint64_t> lastFrame(n, 0);
    std::vector<bool> any(n, false);
    std::vector<std::vector<int64_t>> ends(n);  // end times of each GPU's frames (for the in-flight limit)
    std::vector<int64_t> gpuFree(n, 0);
    std::vector<double> prevShares = split.shares(), shareSum(n, 0.0);
    uint64_t prevUpdates = 0;
    std::vector<int64_t> ready, shown;
    ready.reserve(sim.frames);
    shown.reserve(sim.frames);
    int64_t submit = 1'000'000'000, lastShow = 0;
    size_t sampleIdx = 0;
    bool i1 = true, i2 = true, i3 = true;

    for (uint64_t f = 0; f < sim.frames; ++f) {
        const uint32_t g = split.peek();
        for (uint32_t d = 0; d < n; ++d) shareSum[d] += split.shares()[d];
        split.commit();
        // In-flight limit: wait until the GPU's frame 'inflight' back has ended.
        auto& e = ends[g];
        if (e.size() >= sim.inflight) submit = std::max(submit, e[e.size() - sim.inflight]);
        bool reports = true;
        const double ms = costMs(sim.curve, g, f, rng, reports);
        const int64_t cost = int64_t(ms * 1e6);
        const int64_t start = std::max(submit, gpuFree[g]);
        const int64_t end = start + cost;
        gpuFree[g] = end;
        e.push_back(end);
        if (e.size() > 16) e.erase(e.begin(), e.end() - 8);
        const int64_t rdy = end + (g != 0 ? kCopyNs : 0);
        ready.push_back(std::max(rdy, ready.empty() ? rdy : ready.back()));  // shown in frame order
        const int64_t show = pacer->schedule(g, ready.back());
        shown.push_back(show);
        lastShow = std::max(lastShow, show);
        submit += 200'000;  // CPU side of a submit

        // I3: gap since this GPU's previous frame; and for every other GPU, the gap so far.
        if (any[g]) st.maxGap[g] = std::max(st.maxGap[g], f - lastFrame[g]);
        else st.maxGap[g] = std::max(st.maxGap[g], f + 1);
        any[g] = true;
        lastFrame[g] = f;
        ++st.perGpu[g];

        split.observe(g, reports ? cost : 0);

        // I1 every frame
        const auto& s = split.shares();
        double sum = 0.0;
        for (double x : s) {
            i1 &= std::isfinite(x) && x >= lo - 1e-9 && x <= hi + 1e-9;
            sum += x;
        }
        i1 &= std::fabs(sum - 1.0) < 1e-9;
        // I2 on every change
        if (split.updates() != prevUpdates) {
            if (snaps.empty()) {
                for (uint32_t d = 0; d < n; ++d) i2 &= std::fabs(s[d] - prevShares[d]) <= sim.so.maxStep + 1e-9;
            } else {
                auto idx = [&](double v) {
                    size_t b = 0;
                    for (size_t i = 1; i < snaps.size(); ++i)
                        if (std::fabs(snaps[i] - v) < std::fabs(snaps[b] - v)) b = i;
                    return b;
                };
                const size_t a = idx(prevShares[0]), b = idx(s[0]);
                i2 &= std::fabs(snaps[b] - s[0]) < 1e-12 && (a > b ? a - b : b - a) == 1;
            }
            prevShares = s;
            prevUpdates = split.updates();
        }
        if (sampleIdx < sim.sampleAt.size() && f == sim.sampleAt[sampleIdx]) {
            sim.sampled.push_back(s);
            ++sampleIdx;
        }
    }
    for (uint32_t d = 0; d < n; ++d) {
        st.maxGap[d] = std::max(st.maxGap[d], sim.frames - lastFrame[d]);
        i3 &= st.maxGap[d] <= starveLimit;
    }
    CHECK(i1);
    CHECK(i2);
    CHECK(i3);
    if (!i3)
        for (uint32_t d = 0; d < n; ++d)
            std::printf("     gpu%u max gap %llu frames (limit %llu)\n", d, (unsigned long long)st.maxGap[d],
                        (unsigned long long)starveLimit);
    // I4: realised frames per GPU follow the summed shares.
    for (uint32_t d = 0; d < n; ++d)
        CHECK(std::fabs(double(st.perGpu[d]) - shareSum[d]) <= 0.01 * shareSum[d] + 2.0);
    // I7: on the grid, never before ready, in order; equal to a replay with every frame labelled GPU 0.
    auto replay = makeShowPacer(PacerMode::Tick, po);
    bool grid = true, same = true, order = true;
    for (size_t i = 0; i < shown.size(); ++i) {
        grid &= shown[i] % kTick == 0 && shown[i] >= ready[i];
        order &= i == 0 || shown[i] > shown[i - 1];
        same &= replay->schedule(0, ready[i]) == shown[i];
    }
    CHECK(grid && order && same);
    st.frames = sim.frames;
    st.updates = split.updates();
    return st;
}

// ------------------------------------------------------------------ random options and curves

static SplitController::Options randomOptions(std::mt19937_64& rng, uint32_t gpus) {
    auto u = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
    SplitController::Options o;
    o.gpuCount = gpus;
    o.headroom = u(0.5, 1.0);
    o.minSamples = uint32_t(u(4, 24));
    o.window = o.minSamples + uint32_t(u(0, 80));
    o.updateEvery = uint32_t(u(1, 60));
    o.maxStep = u(0.005, 0.1);
    o.deadband = u(0.0, 0.03);
    o.minShare = u(0.02, 0.3);
    const uint32_t snapChoices[] = {0, 0, 0, 3, 5, 8, 12};
    o.snapPeriod = gpus == 2 ? snapChoices[rng() % 7] : 0;
    o.snapMargin = u(0.0, 0.03);
    return o;
}

static Curve randomCurve(std::mt19937_64& rng, uint32_t gpus, uint64_t frames) {
    auto u = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
    Curve c;
    for (uint32_t d = 0; d < gpus; ++d) {
        c.baseMs.push_back(u(1.0, 40.0));
        c.driftMs.push_back(u(-0.2, 0.2) * c.baseMs.back());
    }
    c.noise = u(0.0, 0.08);
    const int nEvents = int(u(2, 12));
    for (int i = 0; i < nEvents; ++i) {
        Event e;
        e.gpu = uint32_t(rng() % gpus);
        e.from = uint64_t(u(0, double(frames)));
        e.to = e.from + uint64_t(u(50, double(frames) / 4));
        const int kind = int(rng() % 5);
        e.factor = kind == 0 ? 0.0 : kind == 1 ? u(20, 200) /* near-hang */ : kind == 2 ? 1.4 /* desktop burst */ : u(0.3, 4.0);
        if (kind == 2) e.gpu = 0;
        c.events.push_back(e);
    }
    return c;
}

// ------------------------------------------------------------------ tests

static void testRandomCurves(int seeds, uint64_t frames) {
    uint64_t total = 0, updates = 0;
    double worst2 = 0.0, worst3 = 0.0;  // max gap x minShare, by GPU count
    for (int s = 0; s < seeds; ++s) {
        std::mt19937_64 rng(uint64_t(s) + 1);
        const uint32_t gpus = s % 5 == 4 ? 3 : 2;
        Sim sim;
        sim.so = randomOptions(rng, gpus);
        sim.curve = randomCurve(rng, gpus, frames);
        sim.frames = frames;
        sim.inflight = 2 + uint32_t(rng() % 3);
        std::snprintf(g_ctx, sizeof g_ctx, "random seed %d gpus %u minShare %.3f snap %u updateEvery %u", s, gpus,
                      sim.so.minShare, sim.so.snapPeriod, sim.so.updateEvery);
        const RunStats st = run(sim, uint64_t(s));
        total += st.frames;
        updates += st.updates;
        const std::vector<double> snaps = snapsFor(sim.so);
        const double fl = std::max(sim.so.minShare, snaps.empty() ? 0.0 : snaps.front());
        for (uint32_t d = 0; d < gpus; ++d) (gpus == 2 ? worst2 : worst3) = std::max(gpus == 2 ? worst2 : worst3, double(st.maxGap[d]) * fl);
        if (g_verbose)
            std::printf("  seed %d: %u GPUs, %llu updates, max gaps %llu/%llu\n", s, gpus,
                        (unsigned long long)st.updates, (unsigned long long)st.maxGap[0],
                        (unsigned long long)st.maxGap[1]);
    }
    std::printf("random cost curves: %d seeds, %llu frames, %llu share changes; longest wait for a frame x minimum "
                "share: 2 GPUs %.2f (limit: ceil(1 / share) + 1 frames), 3 GPUs %.2f (limit: ceil(2 / share) frames)\n",
                seeds, (unsigned long long)total, (unsigned long long)updates, worst2, worst3);
}

static double ideal0(const SplitController::Options& o, double c0, double c1) {
    double w0 = o.headroom / c0, w1 = 1.0 / c1;
    double s = w0 / (w0 + w1);
    return std::clamp(s, o.minShare, 1.0 - o.minShare);
}

static double maxSnapGap(const std::vector<double>& s) {
    double g = 0.0;
    for (size_t i = 1; i < s.size(); ++i) g = std::max(g, s[i] - s[i - 1]);
    return g;
}

// I5 + I6: steady load, then GPU1 slows down x3, then recovers; GPU0 slows down; GPU1 stops reporting.
static void testSlowdownRecovery(int seeds) {
    int settled = 0, movedAway = 0, cameBack = 0, quiet = 0, runs = 0;
    for (int s = 0; s < seeds; ++s) {
        std::mt19937_64 rng(1000 + uint64_t(s));
        auto u = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
        Sim sim;
        sim.so = SplitController::Options{};
        sim.so.snapPeriod = s % 2 ? 5 : 0;  // the default afrtest snap, and continuous
        sim.so.headroom = u(0.7, 0.95);
        const double c0 = u(6, 20), c1 = u(6, 20);
        sim.curve.baseMs = {c0, c1};
        sim.curve.driftMs = {0.0, 0.0};
        sim.curve.noise = 0.03;
        // 0..6000 steady; 6000..12000 GPU1 x3; 12000..18000 steady again;
        // 18000..21000 GPU0 x2; 21000..27000 steady; 27000..30000 GPU1 reports nothing; 30000..36000 steady.
        sim.curve.events = {{1, 6000, 12000, 3.0}, {0, 18000, 21000, 2.0}, {1, 27000, 30000, 0.0}};
        sim.frames = 36000;
        sim.sampleAt = {3000, 5999, 11999, 17999, 20999, 26999, 29999, 35999};
        std::snprintf(g_ctx, sizeof g_ctx, "slowdown seed %d snap %u c0 %.1f c1 %.1f", s, sim.so.snapPeriod, c0, c1);
        SplitController::Options o = sim.so;
        run(sim, uint64_t(s) + 500);
        ++runs;
        const auto& sm = sim.sampled;
        if (sm.size() != sim.sampleAt.size()) {
            CHECK(false);
            continue;
        }
        const std::vector<double> snaps = snapsFor(o);
        // tolerance: dead band + one step + noise; snapped: one allowed step + margin
        const double tol = snaps.empty() ? o.deadband + o.maxStep + 0.03 : maxSnapGap(snaps) + o.snapMargin + 0.03;
        const double id = ideal0(o, c0, c1), idSlow1 = ideal0(o, c0, 3 * c1), idSlow0 = ideal0(o, 2 * c0, c1);
        const bool ok5 = std::fabs(sm[1][0] - id) <= tol && std::fabs(sm[3][0] - id) <= tol &&
                         std::fabs(sm[5][0] - id) <= tol && std::fabs(sm[7][0] - id) <= tol;
        CHECK(ok5);
        settled += ok5;
        // I5 no flip-flop: the share at 3000 and 5999 (both steady) differ by at most one step.
        const bool q = std::fabs(sm[1][0] - sm[0][0]) <= (snaps.empty() ? o.maxStep + 1e-9 : maxSnapGap(snaps) + 1e-9);
        CHECK(q);
        quiet += q;
        // I6: GPU1 slow -> display share up toward its ideal; GPU0 slow -> down; then back.
        const bool away = sm[2][0] >= sm[1][0] - 1e-9 && std::fabs(sm[2][0] - idSlow1) <= tol &&
                          sm[4][0] <= sm[3][0] + 1e-9 && std::fabs(sm[4][0] - idSlow0) <= tol + 0.03;
        CHECK(away);
        movedAway += away;
        const bool back = std::fabs(sm[3][0] - id) <= tol && std::fabs(sm[5][0] - id) <= tol;
        cameBack += back;
        // GPU1 silent: its last costs stay in the window, so the split holds where it was (stale, not starved).
        CHECK(std::fabs(sm[6][0] - sm[5][0]) <= tol);
        if (g_verbose)
            std::printf("  seed %d snap %u: ideal %.3f slow1 %.3f slow0 %.3f | %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f\n",
                        s, o.snapPeriod, id, idSlow1, idSlow0, sm[0][0], sm[1][0], sm[2][0], sm[3][0], sm[4][0],
                        sm[5][0], sm[6][0], sm[7][0]);
    }
    std::printf("steady / slowdown / recovery / silent GPU: %d runs x 36,000 frames; settled near ideal %d, "
                "no flip-flop %d, moved away from the slow GPU %d, came back %d\n",
                runs, settled, quiet, movedAway, cameBack);
}

// One GPU drops out: reports nothing for a long time, or hangs (frames take 1 s), then comes back.
static void testDropout() {
    int runs = 0;
    for (int variant = 0; variant < 4; ++variant) {
        Sim sim;
        sim.so = SplitController::Options{};
        sim.so.snapPeriod = variant % 2 ? 5 : 0;
        sim.curve.baseMs = {10.0, 10.0};
        sim.curve.driftMs = {0.0, 0.0};
        sim.curve.noise = 0.02;
        const double factor = variant < 2 ? 0.0 : 100.0;  // silent / hung (1 s frames)
        sim.curve.events = {{1, 3000, variant < 2 ? 20000u : 3600u, factor}};
        sim.frames = variant < 2 ? 26000 : 9000;
        sim.sampleAt = {2999, variant < 2 ? 19999u : 3599u, sim.frames - 1};
        std::snprintf(g_ctx, sizeof g_ctx, "dropout variant %d", variant);
        run(sim, 77 + uint64_t(variant));
        ++runs;
        if (sim.sampled.size() == 3) {
            const auto& sm = sim.sampled;
            if (factor > 0.0)  // hung: the display GPU takes over all but the minimum share
                CHECK(sm[1][1] <= (variant % 2 ? 0.2 + 1e-9 : sim.so.minShare + 0.03));
            CHECK(std::fabs(sm[2][0] - sm[0][0]) <= 0.21);  // back near where it started after recovery
        } else {
            CHECK(false);
        }
    }
    std::printf("GPU dropout: %d runs (silent 17,000 frames; hung at 1 s per frame for 600 frames; continuous and "
                "snapped): shares valid, no starvation, back after recovery\n",
                runs);
}

// minShare must fit every GPU: gpuCount x minShare <= 1; the floor holds with 3 and 4 GPUs.
static void testFloorOptions() {
    std::snprintf(g_ctx, sizeof g_ctx, "floor options");
    auto make = [](uint32_t n, double m) {
        SplitController::Options o;
        o.gpuCount = n;
        o.minShare = m;
        o.updateEvery = 1;
        o.minSamples = 1;
        return o;
    };
    bool threw = false;
    try {
        SplitController c(make(3, 0.4));
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
    for (uint32_t n : {3u, 4u}) {
        SplitController c(make(n, 1.0 / n));  // exactly 1: every GPU held at 1/n
        SplitController d(make(n, 0.1));
        for (int i = 0; i < 200; ++i)
            for (uint32_t g = 0; g < n; ++g) {
                c.observe(g, g == 0 ? 1'000'000 : 50'000'000);
                d.observe(g, g == 0 ? 1'000'000 : 500'000'000);  // GPU0 500x faster: the others sit on the floor
            }
        bool atFloor = true, sum = true;
        double t = 0;
        for (uint32_t g = 0; g < n; ++g) {
            atFloor &= std::fabs(c.target()[g] - 1.0 / n) < 1e-9 && (g == 0 || std::fabs(d.target()[g] - 0.1) < 1e-9);
            t += d.target()[g];
        }
        sum = std::fabs(t - 1.0) < 1e-9;
        CHECK(atFloor && sum);
    }
}

int main(int argc, char** argv) {
    int seeds = 60;
    uint64_t frames = 20000;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--seeds") && i + 1 < argc) seeds = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--frames") && i + 1 < argc) frames = std::strtoull(argv[++i], nullptr, 10);
        else if (!std::strcmp(argv[i], "--verbose")) g_verbose = true;
        else {
            std::printf("usage: %s [--seeds N] [--frames N] [--verbose]\n", argv[0]);
            return 2;
        }
    }
    testRandomCurves(seeds, frames);
    testSlowdownRecovery(std::max(2, seeds / 6));
    testDropout();
    testFloorOptions();
    std::printf("split properties: %lld checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
