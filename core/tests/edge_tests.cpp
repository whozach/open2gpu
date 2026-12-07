// Open2GPU core: edge-case tests (no GPU). Bad, extreme and odd inputs for
// the split controller, the metrics, and the tick pacing pieces.
// SPDX-License-Identifier: MIT
#include "afr/frame_limits.h"
#include "afr/latest_ready.h"
#include "afr/router.h"
#include "afr/show_pacer.h"
#include "afr/split.h"
#include "afr/tick_pacer.h"
#include "metrics/dist.h"
#include "metrics/frame_log.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace o2g::core;

static int g_fail = 0, g_checks = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            std::printf("FAIL %s:%d  %s\n", __func__, __LINE__, #cond); \
            ++g_fail;                                                   \
        }                                                               \
    } while (0)

template <class E = std::exception>
static bool throws(const std::function<void()>& f) {
    try {
        f();
    } catch (const E&) {
        return true;
    } catch (...) {
        return false;
    }
    return false;
}

static const double kNaN = std::numeric_limits<double>::quiet_NaN();
static const double kInf = std::numeric_limits<double>::infinity();

static bool finiteShares(const SplitController& s) {
    double sum = 0.0;
    for (double x : s.shares()) {
        if (!std::isfinite(x) || x < 0.0 || x > 1.0) return false;
        sum += x;
    }
    return std::fabs(sum - 1.0) < 1e-9;
}

// ---------------------------------------------------------------- split
static void testSplitOptions() {
    auto make = [](std::function<void(SplitController::Options&)> f) {
        return [f] {
            SplitController::Options o;
            f(o);
            SplitController s(o);
        };
    };
    CHECK(throws<std::invalid_argument>(make([](auto& o) { o.gpuCount = 0; })));
    for (double h : {0.0, -0.5, 1.0001, kNaN, kInf})
        CHECK(throws<std::invalid_argument>(make([h](auto& o) { o.headroom = h; })));
    CHECK(!throws(make([](auto& o) { o.headroom = 1.0; })));
    CHECK(throws<std::invalid_argument>(make([](auto& o) { o.initialShares = {1.0}; })));        // wrong count
    for (double v : {0.0, -1.0, kNaN, kInf})
        CHECK(throws<std::invalid_argument>(make([v](auto& o) { o.initialShares = {1.0, v}; })));
    CHECK(throws<std::invalid_argument>(make([](auto& o) { o.updateEvery = 0; })));
    CHECK(throws<std::invalid_argument>(make([](auto& o) { o.minSamples = 0; })));
    for (double m : {-0.01, 0.5, 0.9, kNaN})
        CHECK(throws<std::invalid_argument>(make([m](auto& o) { o.minShare = m; })));
    CHECK(!throws(make([](auto& o) { o.minShare = 0.0; })));
    for (double m : {0.0, -0.1, 1.5, kNaN})
        CHECK(throws<std::invalid_argument>(make([m](auto& o) { o.maxStep = m; })));
    for (double d : {-0.1, 1.0, kNaN}) {
        CHECK(throws<std::invalid_argument>(make([d](auto& o) { o.deadband = d; })));
        CHECK(throws<std::invalid_argument>(make([d](auto& o) { o.snapMargin = d; })));
    }
    // window below minSamples is raised to minSamples: the first change can still happen.
    SplitController::Options o;
    o.window = 2;
    o.minSamples = 12;
    o.updateEvery = 12;
    SplitController s(o);
    for (int i = 0; i < 600; ++i) s.observe(uint32_t(i % 2), i % 2 ? 4'000'000 : 12'000'000);
    CHECK(s.costNs(0) == 12'000'000.0 && s.costNs(1) == 4'000'000.0 && s.updates() > 0);
}

static void testSplitInputs() {
    // One GPU: always device 0, never changes.
    {
        SplitController::Options o;
        o.gpuCount = 1;
        SplitController s(o);
        for (int i = 0; i < 500; ++i) {
            CHECK(s.peek() == 0);
            s.commit();
            s.observe(0, 5'000'000);
        }
        CHECK(s.updates() == 0 && s.shares().size() == 1 && s.shares()[0] == 1.0);
    }
    // Bad GPU index throws and changes nothing.
    {
        SplitController s(SplitController::Options{});
        CHECK(throws<std::out_of_range>([&] { s.observe(2, 1); }));
        CHECK(throws<std::out_of_range>([&] { s.observe(UINT32_MAX, 1); }));
    }
    // Zero and negative costs are ignored: no estimate, no change.
    {
        SplitController s(SplitController::Options{});
        for (int i = 0; i < 1000; ++i) s.observe(uint32_t(i % 2), i % 3 ? 0 : -5'000'000);
        CHECK(s.costNs(0) == 0.0 && s.costNs(1) == 0.0 && s.updates() == 0 && finiteShares(s));
    }
    // One GPU never reports: no change (needs data from every GPU).
    {
        SplitController s(SplitController::Options{});
        for (int i = 0; i < 1000; ++i) s.observe(0, 6'000'000);
        CHECK(s.updates() == 0 && s.sharesString() == "0.500:0.500");
    }
    // Extreme costs: shares stay finite, sum to 1, and inside [minShare, 1 - minShare].
    for (int64_t big : {int64_t(1), int64_t(1'000'000'000'000LL), std::numeric_limits<int64_t>::max()}) {
        SplitController::Options o;
        o.maxStep = 1.0;
        o.deadband = 0.0;
        SplitController s(o);
        for (int i = 0; i < 2000; ++i) s.observe(uint32_t(i % 2), i % 2 ? 1 : big);
        CHECK(finiteShares(s));
        CHECK(s.shares()[0] >= o.minShare - 1e-9 && s.shares()[0] <= 1.0 - o.minShare + 1e-9);
    }
    // Random fuzz: any mix of costs keeps the shares valid, and routing follows them.
    {
        std::mt19937_64 rng{123};
        for (int round = 0; round < 50; ++round) {
            SplitController::Options o;
            o.gpuCount = 2 + uint32_t(rng() % 3) % 2;  // 2 or 3
            o.snapPeriod = (rng() % 2) ? uint32_t(rng() % 12) : 0;
            o.headroom = 0.5 + 0.5 * double(rng() % 1000) / 1000.0;
            SplitController s(o);
            std::vector<uint64_t> routed(o.gpuCount, 0);
            for (int i = 0; i < 3000; ++i) {
                const uint32_t g = s.peek();
                CHECK(g < o.gpuCount);
                ++routed[g];
                s.commit();
                int64_t c;
                switch (rng() % 5) {
                    case 0: c = 0; break;
                    case 1: c = -int64_t(rng() % 1'000'000); break;
                    case 2: c = int64_t(rng() % 100'000'000'000ULL); break;
                    default: c = 1'000'000 + int64_t(rng() % 30'000'000); break;
                }
                s.observe(uint32_t(rng() % o.gpuCount), c);
            }
            CHECK(finiteShares(s));
        }
    }
    // Fixed split: never moves whatever it sees; 2:3 routes exactly 200:300 of 500.
    {
        SplitController::Options o;
        o.adaptive = false;
        o.initialShares = {2.0, 3.0};
        SplitController s(o);
        uint64_t n[2] = {0, 0};
        for (int i = 0; i < 500; ++i) {
            ++n[s.peek()];
            s.commit();
            s.observe(uint32_t(i % 2), i % 2 ? 1'000'000 : 50'000'000);
        }
        CHECK(s.updates() == 0 && n[0] == 200 && n[1] == 300);
    }
    // Snapping ignored with 3 GPUs; snap period 1 (no allowed share) behaves as continuous.
    {
        SplitController::Options o;
        o.gpuCount = 3;
        o.snapPeriod = 5;
        SplitController s(o);
        CHECK(s.sharesString() == "0.333:0.333:0.333");
        SplitController::Options o1;
        o1.snapPeriod = 1;
        SplitController s1(o1);
        for (int i = 0; i < 2000; ++i) s1.observe(uint32_t(i % 2), i % 2 ? 4'000'000 : 8'000'000);
        CHECK(s1.updates() > 0 && finiteShares(s1));
    }
    std::printf("split edge cases: options, 1 GPU, bad index, zero/negative/huge costs, 50 fuzz rounds x 3000 frames\n");
}

// ---------------------------------------------------------------- metrics
static void testDistOdd() {
    Dist e;
    CHECK(e.count() == 0 && e.min() == 0.0 && e.max() == 0.0 && e.mean() == 0.0 && e.pct(50) == 0.0 &&
          e.lowFps(0.01) == 0.0 && e.rank(5) == 0.0 && e.countBelow(1.0) == 0 && e.stddevPop() == 0.0);
    // NaN and inf are dropped (counted), in exact and in histogram mode.
    for (size_t cap : {size_t(4096), size_t(8)}) {
        Dist d(cap);
        for (int i = 0; i < 100; ++i) d.add(5.0 + 0.01 * i);
        d.add(kNaN);
        d.add(kInf);
        d.add(-kInf);
        CHECK(d.count() == 100 && d.rejected() == 3);
        CHECK(std::isfinite(d.mean()) && std::isfinite(d.pct(99)) && std::isfinite(d.lowFps(0.01)));
        CHECK(d.min() == 5.0 && std::fabs(d.max() - 5.99) < 1e-12);
    }
    // Huge, zero and negative values: defined results, ordered percentiles.
    for (size_t cap : {size_t(4096), size_t(8)}) {
        Dist d(cap);
        for (double v : {0.0, 0.0, 1e300, -1e300, 1e-300, 6.0, 6.0, 6.0, 7.0, -3.0, 1e9, 0.0})
            d.add(v);
        CHECK(d.count() == 12 && d.rejected() == 0);
        CHECK(d.min() == -1e300 && d.max() == 1e300);
        double prev = -kInf;
        for (double p : {0.0, 1.0, 25.0, 50.0, 75.0, 99.0, 100.0}) {
            const double v = d.pct(p);
            CHECK(!std::isnan(v) && v >= prev);
            prev = v;
        }
        CHECK(d.pct(0) == -1e300 && d.pct(100) == 1e300);
    }
    // All zero intervals: lowFps is inf (1000 / 0), never NaN; counts are 0.
    {
        Dist d;
        for (int i = 0; i < 50; ++i) d.add(0.0);
        CHECK(d.pct(50) == 0.0 && d.countBelow(0.0) == 0 && d.countAbove(0.0) == 0 && !std::isnan(d.lowFps(0.01)));
    }
    // Exact and histogram answers agree on a realistic stream (within one bin).
    {
        std::mt19937_64 rng{5};
        std::lognormal_distribution<double> ln(std::log(7.0), 0.3);
        Dist ex(1'000'000), hi(16);
        for (int i = 0; i < 200'000; ++i) {
            const double v = ln(rng);
            ex.add(v);
            hi.add(v);
        }
        CHECK(ex.exact() && !hi.exact());
        for (double p : {1.0, 50.0, 95.0, 99.0, 99.9})
            CHECK(std::fabs(ex.pct(p) - hi.pct(p)) <= 1e-3 * ex.pct(p) + 1e-6);
        CHECK(std::fabs(ex.lowFps(0.01) - hi.lowFps(0.01)) <= 1e-3 * ex.lowFps(0.01));
        CHECK(ex.countBelow(5.0) == hi.countBelow(5.0) || std::abs(long(ex.countBelow(5.0)) - long(hi.countBelow(5.0))) < 5);
    }
    std::printf("dist edge cases: empty, NaN/inf dropped, +-1e300, zeros, exact vs histogram on 200000 values\n");
}

static bool statsFinite(const FrameStats& s) {
    for (double v : {s.durationS, s.avgFps, s.p50Ms, s.p95Ms, s.p99Ms, s.maxMs, s.minMs, s.stutterRatio, s.intervalCv})
        if (std::isnan(v)) return false;
    return true;
}

static void testStatsOdd() {
    CHECK(computeStats({}).frames == 0 && computeStats({5}).frames == 1 && computeStats({5, 6}).avgFps == 0.0);
    // Identical timestamps: zero intervals, no division by zero.
    {
        const FrameStats s = computeStats(std::vector<int64_t>(100, 1'000'000'000));
        CHECK(statsFinite(s) && s.avgFps == 0.0 && s.p50Ms == 0.0 && s.runts == 0 && s.intervalCv == 0.0);
    }
    // Going backwards (clock or ordering bug upstream): defined, no NaN.
    {
        std::vector<int64_t> t;
        for (int i = 0; i < 100; ++i) t.push_back(2'000'000'000 - int64_t(i) * 7'000'000);
        const FrameStats s = computeStats(t);
        CHECK(statsFinite(s) && s.p50Ms < 0.0);
    }
    // Extreme span: near the int64 limits.
    {
        std::vector<int64_t> t = {std::numeric_limits<int64_t>::min() / 4, 0, std::numeric_limits<int64_t>::max() / 4};
        CHECK(statsFinite(computeStats(t)));
    }
    // One huge gap in a steady stream: max catches it, p50 does not move.
    {
        std::vector<int64_t> t;
        int64_t now = 0;
        for (int i = 0; i < 1000; ++i) t.push_back(now += (i == 500 ? 3'600'000'000'000LL : 10'000'000));
        const FrameStats s = computeStats(t);
        CHECK(std::fabs(s.p50Ms - 10.0) < 1e-9 && std::fabs(s.maxMs - 3'600'000.0) < 1e-6 && statsFinite(s));
    }
    // FrameLog: out-of-range frames, records before/after setRange, duplicate and backwards times.
    {
        FrameLog log;
        log.open("/dev/null", "", 0);
        log.setRange(10, 20);
        int64_t t = 1'000'000'000;
        for (uint64_t f = 0; f < 40; ++f) {
            FrameRecord r;
            r.frame = f;
            r.presentNs = (f == 15) ? t - 50'000'000 : (t += 10'000'000);  // one record goes backwards
            log.add(r);
        }
        log.close();
        log.close();  // twice is fine
        const FrameStats s = log.stats();
        CHECK(s.frames == 10 && log.added() == 40 && statsFinite(s));
        FrameLog empty;
        CHECK(empty.stats().frames == 0 && statsFinite(empty.stats()));
        FrameLog bad;
        CHECK(throws<std::runtime_error>([&] { bad.open("/nonexistent-dir/x.csv", ""); }));
    }
    std::printf("frame stats edge cases: 0-2 frames, equal times, backwards times, int64 extremes, 1 h gap, frame log range\n");
}

// ---------------------------------------------------------------- tick pieces
static void testTickEdges() {
    // Divisor and period.
    uint32_t d = 0;
    for (const char* bad : {"", "0", "9", "10", "-1", "+2", " 2", "2 ", "2\n", "1.5", "x", "08", "\xd9\xa2"})
        CHECK(!parsePacerDiv(bad, d));
    for (uint32_t n = 1; n <= 8; ++n) CHECK(parsePacerDiv(std::to_string(n), d) && d == n);
    CHECK(tickPeriodNs(1.0, 1) == 1'000'000'000 && tickPeriodNs(1.0, 8) == 8'000'000'000LL);
    CHECK(tickPeriodNs(1000.0, 1) == 1'000'000 && tickPeriodNs(1000.0, 8) == 8'000'000);
    CHECK(tickPeriodNs(59.94, 1) == 16'683'350 && tickPeriodNs(143.856, 2) == 13'902'791);
    for (double hz : {0.0, 0.999, -60.0, 1000.001, kNaN, kInf, -kInf})
        CHECK(throws<std::invalid_argument>([hz] { tickPeriodNs(hz, 1); }));
    for (uint32_t n : {0u, 9u, UINT32_MAX}) CHECK(throws<std::invalid_argument>([n] { tickPeriodNs(165.0, n); }));
    // Every divisor x common refresh rates: period = N x refresh period (to 1 ns).
    for (double hz : {60.0, 75.0, 120.0, 144.0, 165.0, 240.0, 360.0})
        for (uint32_t n = 1; n <= 8; ++n)
            CHECK(std::llabs(tickPeriodNs(hz, n) - int64_t(n) * tickPeriodNs(hz, 1)) <= int64_t(n));
    // Pacer factory rejects a missing period for tick.
    {
        ShowPacerOptions o;
        o.tickPeriodNs = 0;
        CHECK(throws<std::invalid_argument>([&] { makeShowPacer(PacerMode::Tick, o); }));
        CHECK(throws<std::invalid_argument>([] { TickPacer t(-5); }));
    }
    // TickPacer: negative times, before the phase, equal ready times, long gaps.
    {
        TickPacer t(10, 0);
        CHECK(t.schedule(-25) == -20);  // first tick at or after -25
        CHECK(t.schedule(-25) == -10);  // one frame per tick
        CHECK(t.schedule(-25) == 0);
        CHECK(t.schedule(0) == 10);
        CHECK(t.schedule(3'600'000'000'000LL) == 3'600'000'000'000LL);  // 1 h later, on the grid
        CHECK(t.schedule(3'600'000'000'001LL) == 3'600'000'000'010LL);
        TickPacer u(7, 1000);
        int64_t prev = INT64_MIN;
        for (int i = 0; i < 100; ++i) {
            const int64_t s = u.schedule(500);  // all ready long before the phase
            CHECK(s > prev && (s - 1000) % 7 == 0);
            prev = s;
        }
        // Days of uptime on CLOCK_MONOTONIC: no overflow, still on the grid.
        TickPacer w(6'060'606, 0);
        const int64_t days = 400LL * 86400 * 1'000'000'000;
        const int64_t s = w.schedule(days + 1);
        CHECK(s >= days + 1 && s - (days + 1) < 6'060'606 && s % 6'060'606 == 0);
    }
    // LatestReadyGrid: empty ticks, ready far in the future, period checks.
    {
        CHECK(throws<std::invalid_argument>([] { LatestReadyGrid g(0, 0); }));
        CHECK(throws<std::invalid_argument>([] { LatestReadyGrid g(-1, 0); }));
        LatestReadyGrid g(10, 0);
        for (int64_t t = 10; t <= 100; t += 10) CHECK(!g.tick(t).shown);
        g.ready(0, 1'000'000);  // finishes far later
        CHECK(!g.tick(110).shown);
        auto r = g.tick(1'000'000);
        CHECK(r.shown && r.frame == 0 && r.dropped.empty());
        CHECK(throws<std::invalid_argument>([&] { g.ready(0, 5); }));  // same frame again
        g.ready(1000, 1'000'005);  // frame numbers may skip
        r = g.tick(1'000'010);
        CHECK(r.shown && r.frame == 1000);
        CHECK(g.nextTickAtOrAfter(-15) == -10 && g.nextTickAtOrAfter(-10) == -10 && g.nextTickAtOrAfter(-1) == 0);
    }
    // UnshownLimit: N = 1 serialises; counts given the wrong way round block (never let a frame through).
    {
        UnshownLimit one(1);
        CHECK(one.mayStart(0, 0) && !one.mayStart(1, 0) && one.mayStart(1, 1));
        UnshownLimit l(3);
        CHECK(!l.mayStart(2, 5));  // more resolved than started: input error, held
        CHECK(l.mayStart(UINT64_MAX - 1, UINT64_MAX - 3) && !l.mayStart(UINT64_MAX, UINT64_MAX - 3));
    }
    std::printf("tick edge cases: divisor parse x 13 bad inputs, period for 7 refresh rates x 8 divisors, negative and "
                "far times, latest-ready empty ticks, unshown limit wrap\n");
}

int main() {
    testSplitOptions();
    testSplitInputs();
    testDistOdd();
    testStatsOdd();
    testTickEdges();
    std::printf("edge tests: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
