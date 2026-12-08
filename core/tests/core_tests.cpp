// Open2GPU core unit tests (no GPU needed). SPDX-License-Identifier: MIT
#include "afr/frame_limits.h"
#include "afr/latest_ready.h"
#include "afr/pacer.h"
#include "afr/show_pacer.h"
#include "afr/tick_pacer.h"
#include "afr/router.h"
#include "afr/split.h"
#include "metrics/dist.h"
#include "metrics/frame_log.h"
#include "mem_probe.h"
#include "vk/instance.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <random>
#include <type_traits>
#include <vector>

using namespace o2g::core;

static int g_fail = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("FAIL %s:%d  %s\n", __func__, __LINE__, #cond); \
            ++g_fail;                                                   \
        }                                                               \
    } while (0)

static void testPci() {
    PciAddress a;
    CHECK(PciAddress::parse("07:00.0", a) && a.bus == 7 && a.domain == 0);
    CHECK(PciAddress::parse("0000:01:00.0", a) && a.bus == 1);
    CHECK(PciAddress::parse("00000000:07:00.0", a) && a.bus == 7 && a.str() == "0000:07:00.0");
    CHECK(!PciAddress::parse("gpu1", a));
    CHECK(!PciAddress::parse("07:00", a));
    PciAddress b;
    PciAddress::parse("01:00.0", b);
    PciAddress c;
    PciAddress::parse("07:00.0", c);
    CHECK(b < c && !(c < b));
}

static void testRouter() {
    FrameRouter r2(2), r1(1);
    CHECK(r2.deviceFor(0) == 0 && r2.deviceFor(1) == 1 && r2.deviceFor(10) == 0);
    CHECK(r1.deviceFor(7) == 0);
    // Uneven split 2:3 -> GPU0 gets 2 of every 5 frames, never 2 in a row.
    FrameRouter r23(FrameRouter::parseSplit("2:3"));
    int n0 = 0, maxRun0 = 0, run0 = 0;
    for (uint64_t f = 0; f < 100; ++f) {
        const bool g0 = r23.deviceFor(f) == 0;
        n0 += g0;
        run0 = g0 ? run0 + 1 : 0;
        maxRun0 = std::max(maxRun0, run0);
    }
    CHECK(n0 == 40 && maxRun0 == 1);
    CHECK(r23.splitString() == "2:3");
    FrameRouter r45(FrameRouter::parseSplit("4:5"));
    int c0 = 0;
    for (uint64_t f = 0; f < 90; ++f) c0 += r45.deviceFor(f) == 0;
    CHECK(c0 == 40);
    bool threw = false;
    try {
        FrameRouter::parseSplit("1:x");
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

static void testStats() {
    // 101 frames exactly 10 ms apart -> 100 fps, cv 0, no runts.
    std::vector<int64_t> t;
    for (int i = 0; i <= 100; ++i) t.push_back(int64_t(i) * 10'000'000);
    FrameStats s = computeStats(t);
    CHECK(std::fabs(s.avgFps - 100.0) < 1e-6);
    CHECK(std::fabs(s.p50Ms - 10.0) < 1e-9);
    CHECK(s.intervalCv < 1e-9 && s.runts == 0 && s.stutterRatio == 0.0);
    CHECK(std::fabs(s.fps1pctLow - 100.0) < 1e-6);
    // Alternating 2/18 ms (classic AFR micro-stutter): mean 10 ms, cv 0.8.
    t.clear();
    int64_t now = 0;
    for (int i = 0; i < 101; ++i) {
        t.push_back(now);
        now += (i % 2) ? 18'000'000 : 2'000'000;
    }
    s = computeStats(t);
    CHECK(std::fabs(s.avgFps - 100.0) < 1e-6);
    CHECK(std::fabs(s.intervalCv - 0.8) < 1e-6);
    CHECK(std::fabs(s.fps1pctLow - 1000.0 / 18.0) < 1e-6);
}

// Two GPUs at 20 ms/frame each, GPU1 finishing 3 ms after GPU0 (bad phase),
// +-0.5 ms jitter. Raw intervals alternate ~3/17 ms; paced ones should be ~10.
static void testPacer() {
    std::mt19937 rng(1234);
    std::uniform_real_distribution<double> jit(-0.5e6, 0.5e6);
    std::vector<int64_t> ready, shown;
    FramePacer pacer({});
    for (int f = 0; f < 600; ++f) {
        const int gpu = f % 2;
        const int64_t base = int64_t(f / 2) * 20'000'000 + (gpu ? 3'000'000 : 0);
        const int64_t r = base + int64_t(jit(rng));
        ready.push_back(r);
        const int64_t s = pacer.schedule(uint32_t(gpu), r);
        CHECK(s >= r);                                // never before ready
        CHECK(s - r <= 33'000'000);                   // bounded hold
        if (!shown.empty()) CHECK(s >= shown.back());  // in order
        shown.push_back(s);
    }
    std::vector<int64_t> rawTail(ready.begin() + 100, ready.end());
    std::vector<int64_t> pacedTail(shown.begin() + 100, shown.end());
    const FrameStats raw = computeStats(rawTail), paced = computeStats(pacedTail);
    std::printf("pacer: raw cv %.3f runts %zu fps %.1f | paced cv %.3f runts %zu fps %.1f, target %.2f ms\n",
                raw.intervalCv, raw.runts, raw.avgFps, paced.intervalCv, paced.runts, paced.avgFps,
                double(pacer.targetIntervalNs()) / 1e6);
    CHECK(raw.intervalCv > 0.5);
    CHECK(paced.intervalCv < 0.1);
    CHECK(paced.runts == 0);
    CHECK(std::fabs(paced.avgFps - raw.avgFps) / raw.avgFps < 0.02);  // no throughput loss
    CHECK(std::fabs(double(pacer.targetIntervalNs()) - 10e6) < 0.5e6);

    // Latency must not creep when the GPUs speed up after warmup.
    FramePacer p2({});
    int64_t maxHold = 0;
    for (int f = 0; f < 400; ++f) {
        const int gpu = f % 2;
        const int64_t per = f < 200 ? 20'000'000 : 14'000'000;
        const int64_t r = (f < 200 ? int64_t(f / 2) * per
                                   : int64_t(100) * 20'000'000 + int64_t(f / 2 - 100) * per) +
                          (gpu ? per / 2 : 0);
        const int64_t s = p2.schedule(uint32_t(gpu), r);
        if (f > 300) maxHold = std::max(maxHold, s - r);
    }
    std::printf("pacer: hold after speed-up %.2f ms\n", double(maxHold) / 1e6);
    CHECK(maxHold < 2'000'000);

    // Disabled pacer passes frames straight through.
    FramePacer::Options offOpts;
    offOpts.enabled = false;
    FramePacer off(offOpts);
    CHECK(off.schedule(0, 100) == 100 && off.schedule(1, 103) == 103);
}


// Automatic split: routing pattern, convergence after a load change, no
// back-and-forth on noisy measurements.
static void testSplit() {
    // Fixed shares 0.4/0.6 route exactly like FrameRouter {2, 3}.
    {
        SplitController::Options o;
        o.adaptive = false;
        o.initialShares = {2, 3};
        SplitController sc(o);
        FrameRouter fr(std::vector<uint32_t>{2, 3});
        bool same = true;
        for (uint64_t f = 0; f < 100; ++f) {
            same &= sc.peek() == fr.deviceFor(f);
            sc.commit();
        }
        CHECK(same);
    }
    // Shares near 0.3 give 3 of every 10 frames to GPU0, never two in a row.
    {
        SplitController::Options o;
        o.adaptive = false;
        o.initialShares = {0.3, 0.7};
        SplitController sc(o);
        int n0 = 0, prev = -1;
        bool twoInRow = false;
        for (int f = 0; f < 1000; ++f) {
            const int d = int(sc.peek());
            sc.commit();
            n0 += d == 0;
            twoInRow |= d == 0 && prev == 0;
            prev = d;
        }
        CHECK(n0 == 300 && !twoInRow);
    }
    // Simulated: GPU1 12 ms/frame, GPU0 15 ms (desktop), then GPU0 24 ms
    // (extra load), then back. +-8% noise on every sample.
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> noise(0.92, 1.08);
    SplitController sc({});
    auto runPhase = [&](double c0ms, int frames, int& flips) {
        int lastDir = 0;
        uint64_t lastUpdates = sc.updates();
        double lastShare = sc.shares()[0];
        for (int f = 0; f < frames; ++f) {
            const uint32_t g = sc.peek();
            sc.commit();
            sc.observe(g, int64_t((g == 0 ? c0ms : 12.0) * 1e6 * noise(rng)));
            if (sc.updates() != lastUpdates) {
                const int dir = sc.shares()[0] > lastShare ? 1 : -1;
                if (lastDir && dir != lastDir) ++flips;
                lastDir = dir;
                lastShare = sc.shares()[0];
                lastUpdates = sc.updates();
            }
        }
    };
    const double want15 = (0.85 / 15) / (0.85 / 15 + 1.0 / 12);  // 0.405
    const double want24 = (0.85 / 24) / (0.85 / 24 + 1.0 / 12);  // 0.298
    int flips = 0;
    runPhase(15.0, 600, flips);
    const double s1 = sc.shares()[0];
    runPhase(24.0, 600, flips);
    const double s2 = sc.shares()[0];
    runPhase(15.0, 600, flips);
    const double s3 = sc.shares()[0];
    // Steady noise only: count how many times it moves at all.
    const uint64_t before = sc.updates();
    int flipsSteady = 0;
    runPhase(15.0, 1200, flipsSteady);
    const uint64_t steadyMoves = sc.updates() - before;
    std::printf("split: share0 %.3f (want %.3f) -> %.3f (want %.3f) -> %.3f; flips %d; moves in 1200 steady frames %llu\n",
                s1, want15, s2, want24, s3, flips, (unsigned long long)steadyMoves);
    CHECK(std::fabs(s1 - want15) < 0.03);
    CHECK(std::fabs(s2 - want24) < 0.03);
    CHECK(std::fabs(s3 - want15) < 0.03);
    CHECK(flips <= 2);
    CHECK(steadyMoves <= 3);

    // Snapped (short patterns): same load steps; the display share must land on
    // 2/5 (= 2:3), go down to 1/4 under the extra load, come back to 2/5, and
    // the frame order must then repeat every 5 frames.
    {
        SplitController::Options o;
        o.snapPeriod = 5;
        SplitController ss(o);
        std::mt19937 r2(11);
        auto phase = [&](double c0ms, int frames, std::vector<int>* order) {
            for (int f = 0; f < frames; ++f) {
                const uint32_t g = ss.peek();
                ss.commit();
                if (order) order->push_back(int(g));
                ss.observe(g, int64_t((g == 0 ? c0ms : 12.0) * 1e6 * noise(r2)));
            }
        };
        phase(15.0, 600, nullptr);
        const double a1 = ss.shares()[0];
        phase(24.0, 600, nullptr);
        const double a2 = ss.shares()[0];
        phase(15.0, 600, nullptr);
        const double a3 = ss.shares()[0];
        const uint64_t u0 = ss.updates();
        std::vector<int> order;
        phase(15.0, 1200, &order);
        const uint64_t steady = ss.updates() - u0;
        bool periodic = true;
        for (size_t i = 5; i < order.size(); ++i) periodic &= order[i] == order[i - 5];
        int n0 = 0;
        for (int i = 0; i < 5; ++i) n0 += order[size_t(i)] == 0;
        std::printf("split snapped: share0 %.3f -> %.3f -> %.3f; moves in 1200 steady frames %llu; period-5 %s, %d of 5 on GPU0\n",
                    a1, a2, a3, (unsigned long long)steady, periodic ? "yes" : "no", n0);
        CHECK(std::fabs(a1 - 0.4) < 1e-9);
        CHECK(std::fabs(a2 - 0.25) < 1e-9);
        CHECK(std::fabs(a3 - 0.4) < 1e-9);
        CHECK(steady == 0 && periodic && n0 == 2);
    }
}

// Fixed-size distribution: identical to sorting while exact, close after.
static void testDist() {
    std::mt19937_64 rng(7);
    std::lognormal_distribution<double> ln(std::log(7.0), 0.3);
    std::vector<double> v;
    Dist small(1u << 30), big(1000);  // 'big' switches to the histogram after 1000 values
    for (int i = 0; i < 200000; ++i) {
        double x = ln(rng);
        if (i % 997 == 0) x = 60.0 + double(i % 5);  // a few long hitches
        if (i % 1999 == 0) x = -0.02;                // and negative values (clock skew)
        v.push_back(x);
        small.add(x);
        big.add(x);
    }
    CHECK(small.exact() && !big.exact());
    CHECK(big.values().empty());
    std::vector<double> s = v;
    std::sort(s.begin(), s.end());
    const double tol = 1.6e-5 * 70.0;  // half a bin at the largest value, ms
    for (double p : {0.0, 1.0, 50.0, 95.0, 99.0, 99.9, 100.0}) {
        CHECK(small.pct(p) == small.pct(p));
        CHECK(std::fabs(big.pct(p) - small.pct(p)) <= tol);
    }
    CHECK(big.min() == s.front() && big.max() == s.back());
    for (double f : {0.01, 0.001}) CHECK(std::fabs(big.lowFps(f) - small.lowFps(f)) / small.lowFps(f) < 1e-5);
    CHECK(std::fabs(big.mean() - small.mean()) < 1e-9);
    CHECK(std::labs(long(big.countBelow(3.5)) - long(small.countBelow(3.5))) <= 2);
    // Only values in the one bin around x (0.26 us wide at 10 ms, ~3 values here) can differ.
    CHECK(std::labs(long(big.countAbove(10.0)) - long(small.countAbove(10.0))) <= 8);
    std::printf("dist: countBelow(3.5) %zu vs %zu, countAbove(10) %zu vs %zu, p99 %.6f vs %.6f\n", big.countBelow(3.5),
                small.countBelow(3.5), big.countAbove(10.0), small.countAbove(10.0), big.pct(99), small.pct(99));
    CHECK(big.rank(v.size() / 2) > 6.0 && big.rank(v.size() / 2) < 8.0);

    // FrameLog stats: identical to computeStats below the cap, close above it.
    for (size_t n : {size_t(500), size_t(60000)}) {
        std::vector<int64_t> t;
        int64_t now = 1'000'000'000;
        FrameLog log;
        const std::string dir = "/tmp/o2g-core-test-framelog";
        std::filesystem::create_directories(dir);
        log.open(dir + "/frames.csv", "", 10);
        for (size_t f = 0; f < n + 10; ++f) {
            now += int64_t(ln(rng) * 1e6) + (f % 5 == 0 ? 3'000'000 : 0);
            FrameRecord r;
            r.frame = f;
            r.presentNs = now;
            r.gpu = int(f % 2);
            log.add(r);
            if (f >= 10) t.push_back(now);
        }
        log.close();
        const FrameStats a = log.stats(), b = computeStats(t);
        if (n == 500) {
            CHECK(a.p50Ms == b.p50Ms && a.p99Ms == b.p99Ms && a.fps1pctLow == b.fps1pctLow);
            CHECK(a.intervalCv == b.intervalCv && a.runts == b.runts && a.avgFps == b.avgFps);
        } else {
            CHECK(a.frames == b.frames && a.avgFps == b.avgFps && a.maxMs == b.maxMs && a.minMs == b.minMs);
            CHECK(std::fabs(a.p50Ms - b.p50Ms) < 1e-3 && std::fabs(a.p99Ms - b.p99Ms) < 1e-3);
            CHECK(std::fabs(a.fps1pctLow - b.fps1pctLow) / b.fps1pctLow < 1e-4);
            CHECK(std::fabs(a.intervalCv - b.intervalCv) < 1e-9);
            CHECK(std::labs(long(a.runts) - long(b.runts)) <= 2);
            CHECK(std::fabs(a.stutterRatio - b.stutterRatio) < 1e-4);
        }
        // The CSV has every counted frame, in the shared format.
        FILE* f = std::fopen((dir + "/frames.csv").c_str(), "r");
        CHECK(f != nullptr);
        size_t lines = 0;
        char buf[128];
        if (f) {
            CHECK(std::fgets(buf, sizeof buf, f) && std::string(buf) == "frame,present_ns,gpu,copy_ns\n");
            while (std::fgets(buf, sizeof buf, f)) ++lines;
            std::fclose(f);
        }
        CHECK(lines == n);
    }
    // Counted range (ramp frames before / after it stay out of the CSV and stats).
    {
        FrameLog log;
        const std::string dir = "/tmp/o2g-core-test-framelog";
        log.open(dir + "/frames-range.csv", "", ~0ull);
        log.add(FrameRecord{});  // a ramp frame before the range is known
        log.setRange(20, 80);
        for (uint64_t f = 1; f < 100; ++f) {
            FrameRecord r;
            r.frame = f;
            r.presentNs = int64_t(f) * 10'000'000;
            log.add(r);
        }
        log.close();
        const FrameStats st = log.stats();
        FILE* f = std::fopen((dir + "/frames-range.csv").c_str(), "r");
        size_t lines = 0;
        char buf[128];
        if (f) {
            while (std::fgets(buf, sizeof buf, f)) ++lines;
            std::fclose(f);
        }
        CHECK(st.frames == 60 && lines == 61 && std::fabs(st.avgFps - 100.0) < 1e-6);
    }
    // copy_ns: appended as the last column of both files (older columns keep their
    // positions), empty when not measured, the value in ns when measured.
    {
        FrameLog log;
        const std::string dir = "/tmp/o2g-core-test-framelog";
        log.open(dir + "/frames-copy.csv", dir + "/frames-copy-detail.csv", 0);
        for (uint64_t f = 0; f < 4; ++f) {
            FrameRecord r;
            r.frame = f;
            r.presentNs = int64_t(f + 1) * 7'000'000;
            r.gpu = int(f % 2);
            r.copyNs = r.gpu == 1 ? int64_t(2'500'000 + f) : 0;
            log.add(r);
        }
        log.close();
        auto readAll = [](const std::string& p) {
            std::string out;
            if (FILE* f = std::fopen(p.c_str(), "r")) {
                char buf[512];
                while (std::fgets(buf, sizeof buf, f)) out += buf;
                std::fclose(f);
            }
            return out;
        };
        const std::string csv = readAll(dir + "/frames-copy.csv");
        CHECK(csv == "frame,present_ns,gpu,copy_ns\n0,7000000,0,\n1,14000000,1,2500001\n2,21000000,0,\n3,28000000,1,2500003\n");
        const std::string det = readAll(dir + "/frames-copy-detail.csv");
        const std::string oldHead =
            "frame,present_ns,gpu,gpu_begin_ns,gpu_end_ns,gpu_ms,submit_ns,done_ns,hash,"
            "ready_ns,wait_render_ns,wait_copy_ns,sleep_late_ns,cost_ns,share0,submit_phase_ns";
        CHECK(det.rfind(oldHead + ",copy_ns\n", 0) == 0);
        size_t rows = 0, withCopy = 0;
        for (size_t pos = det.find('\n') + 1; pos < det.size();) {
            const size_t end = det.find('\n', pos);
            const std::string line = det.substr(pos, end - pos);
            CHECK(std::count(line.begin(), line.end(), ',') == 16);  // 17 columns
            const std::string last = line.substr(line.rfind(',') + 1);
            withCopy += !last.empty();
            CHECK(last.empty() || last == "2500001" || last == "2500003");
            ++rows;
            pos = end + 1;
        }
        CHECK(rows == 4 && withCopy == 2);
        std::printf("framelog copy_ns: last column of frames.csv and frames-detail.csv, %zu of %zu rows measured\n",
                    withCopy, rows);
    }
}

// Pacer choice: tick (default), ema (opt-in), off.
static void testPacerChoice() {
    // Two GPUs at 20 ms each, phases 3 ms apart: raw spacing 3 / 17 ms, 10 ms average.
    std::mt19937 rng{1234u};
    std::uniform_real_distribution<double> jit(-0.5e6, 0.5e6);
    std::vector<int64_t> ready;
    for (int f = 0; f < 600; ++f)
        ready.push_back(int64_t(f / 2) * 20'000'000 + (f % 2 ? 3'000'000 : 0) + int64_t(jit(rng)));
    const int64_t tick165 = 6'060'606;
    auto run = [&](ShowPacer& p) {
        std::vector<int64_t> s;
        for (size_t i = 0; i < ready.size(); ++i) s.push_back(p.schedule(uint32_t(i % 2), ready[i]));
        bool ordered = true;
        for (size_t i = 0; i < s.size(); ++i) ordered &= s[i] >= ready[i] && (i == 0 || s[i] >= s[i - 1]);
        CHECK(ordered);
        return s;
    };

    // Names and parsing.
    PacerMode m = PacerMode::Off;
    CHECK(kDefaultPacer == PacerMode::Tick && std::string(pacerName(kDefaultPacer)) == "tick");
    CHECK(parsePacer("tick", m) && m == PacerMode::Tick);
    CHECK(parsePacer("ema", m) && m == PacerMode::Ema);
    CHECK(parsePacer("off", m) && m == PacerMode::Off);
    for (const char* bad : {"", "on", "Tick", "EMA", "tick2", "tick ", "1"}) CHECK(!parsePacer(bad, m));
    unsetenv("O2G_PACER");
    CHECK(pacerFromEnv(m) && m == PacerMode::Tick);
    setenv("O2G_PACER", "", 1);
    CHECK(pacerFromEnv(m) && m == PacerMode::Tick);
    setenv("O2G_PACER", "ema", 1);
    CHECK(pacerFromEnv(m) && m == PacerMode::Ema);
    setenv("O2G_PACER", "bogus", 1);
    CHECK(!pacerFromEnv(m));
    unsetenv("O2G_PACER");

    ShowPacerOptions o;
    o.gpuCount = 2;
    o.tickPeriodNs = tick165;

    // (a) The default path never creates or calls FramePacer.
    {
        const uint64_t made = FramePacer::instancesCreated(), calls = FramePacer::scheduleCalls();
        PacerMode def;
        CHECK(pacerFromEnv(def));
        auto p = makeShowPacer(def, o);
        CHECK(p->mode() == PacerMode::Tick);
        const auto s = run(*p);
        bool onTicks = true;
        for (size_t i = 1; i < s.size(); ++i) onTicks &= (s[i] - s[0]) % tick165 == 0 && s[i] > s[i - 1];
        CHECK(onTicks);
        const FrameStats st = computeStats({s.begin() + 100, s.end()});
        CHECK(st.runts == 0 && std::fabs(st.avgFps - 100.0) < 2.0);
        CHECK(FramePacer::instancesCreated() == made && FramePacer::scheduleCalls() == calls);
        std::printf("pacer default: %s, FramePacer created %llu called %llu times by it; cv %.3f runts %zu fps %.1f\n",
                    pacerName(p->mode()), (unsigned long long)(FramePacer::instancesCreated() - made),
                    (unsigned long long)(FramePacer::scheduleCalls() - calls), st.intervalCv, st.runts, st.avgFps);
    }
    // Default with a clock grid (phase 0): every frame on a whole multiple of the period.
    {
        ShowPacerOptions oc = o;
        oc.tickPhaseFixed = true;
        oc.tickPhaseNs = 0;
        auto p = makeShowPacer(kDefaultPacer, oc);
        const auto s = run(*p);
        bool onClock = true;
        for (int64_t t : s) onClock &= t % tick165 == 0;
        CHECK(onClock);
        std::printf("pacer default on a clock grid: %zu of %zu frames on k * %.3f ms\n", s.size(), s.size(), tick165 / 1e6);
    }
    // (b) ema selects FramePacer, and gives the same times as using FramePacer directly.
    {
        const uint64_t made = FramePacer::instancesCreated(), calls = FramePacer::scheduleCalls();
        auto p = makeShowPacer(PacerMode::Ema, o);
        CHECK(p->mode() == PacerMode::Ema);
        const auto s = run(*p);
        CHECK(FramePacer::instancesCreated() == made + 1 && FramePacer::scheduleCalls() == calls + ready.size());
        FramePacer direct({});
        bool same = true;
        for (size_t i = 0; i < ready.size(); ++i) same &= direct.schedule(uint32_t(i % 2), ready[i]) == s[i];
        CHECK(same);
        std::printf("pacer ema: FramePacer created 1, called %zu times, same times as FramePacer: %s\n",
                    ready.size(), same ? "yes" : "no");
    }
    // (c) off paces nothing: every frame is shown when ready.
    {
        const uint64_t made = FramePacer::instancesCreated();
        auto p = makeShowPacer(PacerMode::Off, o);
        const auto s = run(*p);
        CHECK(s == ready && FramePacer::instancesCreated() == made);
        std::printf("pacer off: %zu of %zu frames shown at their ready time\n", ready.size(), s.size());
    }
    // tick without a period is refused.
    {
        ShowPacerOptions bad;
        bool threw = false;
        try {
            makeShowPacer(PacerMode::Tick, bad);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);
    }
    // TickPacer: one frame per tick, never before ready, late frames on the next free tick.
    {
        TickPacer t(10);
        CHECK(t.schedule(-5) == -5);   // first frame sets the grid (a negative time is fine)
        CHECK(t.schedule(-5) == 5);    // same ready time: next tick
        CHECK(t.schedule(6) == 15);    // ready after tick 1: tick 2
        CHECK(t.schedule(40) == 45);   // a gap: first tick at or after ready
        CHECK(t.schedule(45) == 55);   // that tick is taken: the next one
        // Grid fixed by a clock (phase 0): ticks at k * 10 for every k, nothing taken from frames.
        TickPacer c(10, 0);
        CHECK(c.schedule(3) == 10);     // first frame waits for the next clock tick
        CHECK(c.schedule(3) == 20);     // one frame per tick
        CHECK(c.schedule(30) == 30);    // ready exactly on a tick: that tick
        CHECK(c.schedule(31) == 40);
        TickPacer n(10, 0);
        CHECK(n.schedule(-15) == -10);  // before the clock's zero: still on the grid
        CHECK(n.schedule(-15) == 0);
        TickPacer ph(10, 7);
        CHECK(ph.schedule(0) == 7 && ph.schedule(7) == 17 && ph.schedule(100) == 107);
        double hz = 0;
        CHECK(parsePacerHz("165", hz) && hz == 165.0 && parsePacerHz("59.94", hz) && std::fabs(hz - 59.94) < 1e-9);
        CHECK(parsePacerHz("1", hz) && parsePacerHz("1000", hz));
        for (const char* bad : {"", "0", "0.5", "1001", "abc", "60Hz", "-60", " 60"}) CHECK(!parsePacerHz(bad, hz));
        unsetenv("O2G_PACER_HZ");
        hz = 42;
        CHECK(pacerHzFromEnv(hz) && hz == 42);  // unset: no setting, value untouched
        setenv("O2G_PACER_HZ", "144", 1);
        CHECK(pacerHzFromEnv(hz) && hz == 144);
        setenv("O2G_PACER_HZ", "fast", 1);
        CHECK(!pacerHzFromEnv(hz));
        unsetenv("O2G_PACER_HZ");
        bool threw = false;
        try {
            TickPacer z(0);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);
    }
}

// Firewall: per-GPU frame times (SplitController) never feed a release time.
// TickPacer's only inputs are its period, its phase and each frame's ready time;
// the tick and off pacers give the same release times whatever GPU rendered a
// frame and whatever the split measured.
static_assert(std::is_same_v<decltype(&TickPacer::schedule), int64_t (TickPacer::*)(int64_t)>,
              "TickPacer::schedule must take only the ready time");
static_assert(!std::is_constructible_v<TickPacer, const SplitController&>, "TickPacer must not take a SplitController");
static_assert(!std::is_constructible_v<TickPacer, int64_t, int64_t, const SplitController&>, "no split input");
static void testPacerFirewall() {
    std::mt19937 rng{99u};
    std::uniform_real_distribution<double> ms(4.0, 30.0);
    std::vector<int64_t> ready;
    int64_t t = 1'000'000'000;
    for (int f = 0; f < 2000; ++f) ready.push_back(t += int64_t(ms(rng) * 1e6));
    for (PacerMode m : {PacerMode::Tick, PacerMode::Off}) {
        for (bool clockGrid : {false, true}) {
            ShowPacerOptions o;
            o.gpuCount = 2;
            o.tickPeriodNs = 6'060'606;
            o.tickPhaseFixed = clockGrid;
            std::vector<std::vector<int64_t>> outs;
            // Three runs: GPU labels alternate / all GPU0 / random, and the split
            // controller sees very different per-GPU times in each run.
            for (int variant = 0; variant < 3; ++variant) {
                SplitController::Options so;
                so.adaptive = true;
                so.gpuCount = 2;
                SplitController split(so);
                auto p = makeShowPacer(m, o);
                std::vector<int64_t> out;
                for (size_t i = 0; i < ready.size(); ++i) {
                    const uint32_t gpu = variant == 0 ? uint32_t(i % 2) : variant == 1 ? 0u : uint32_t(rng() % 2);
                    split.observe(gpu, variant == 2 ? int64_t(ms(rng) * 1e7) : int64_t((variant + 1) * 3'000'000));
                    out.push_back(p->schedule(gpu, ready[i]));
                }
                outs.push_back(out);
            }
            CHECK(outs[0] == outs[1] && outs[1] == outs[2]);
        }
    }
    std::printf("pacer firewall: tick (first-frame and clock grid) and off: release times identical under 3 GPU "
                "labelings and 3 different per-GPU time sets fed to the split (%zu frames each)\n", ready.size());
}

// Tick variants approved for build: divisor (period = N x refresh period),
// constant unshown-frame limit, latest-ready on the grid.
static void testTickVariants() {
    // Divisor parsing and period.
    uint32_t d = 0;
    CHECK(parsePacerDiv("1", d) && d == 1);
    CHECK(parsePacerDiv("3", d) && d == 3);
    CHECK(parsePacerDiv("8", d) && d == 8);
    CHECK(!parsePacerDiv("0", d) && !parsePacerDiv("9", d) && !parsePacerDiv("", d) && !parsePacerDiv(" 2", d) &&
          !parsePacerDiv("2x", d) && !parsePacerDiv("12", d));
    CHECK(tickPeriodNs(165.0, 1) == 6'060'606 && tickPeriodNs(165.0, 2) == 12'121'212 &&
          tickPeriodNs(165.0, 3) == 18'181'818);
    {
        unsetenv("O2G_PACER_DIV");
        uint32_t e = 7;
        CHECK(pacerDivFromEnv(e) && e == 7);
        setenv("O2G_PACER_DIV", "2", 1);
        CHECK(pacerDivFromEnv(e) && e == 2);
        setenv("O2G_PACER_DIV", "zero", 1);
        CHECK(!pacerDivFromEnv(e));
        unsetenv("O2G_PACER_DIV");
    }
    // Unshown limit: a count, never a time.
    {
        UnshownLimit l(3);
        CHECK(l.mayStart(0, 0) && l.mayStart(2, 0) && !l.mayStart(3, 0) && l.mayStart(3, 1) && !l.mayStart(10, 7));
        bool threw = false;
        try { UnshownLimit z(0); } catch (const std::invalid_argument&) { threw = true; }
        CHECK(threw);
    }
    // Start cadence: the first start at any time, then one period after the previous actual start.
    {
        StartCadence c(10'000'000);
        CHECK(c.periodNs() == 10'000'000 && c.earliestNs() == INT64_MIN && c.mayStart(-5) && c.mayStart(0));
        c.started(3'000'000);
        CHECK(c.earliestNs() == 13'000'000 && !c.mayStart(12'999'999) && c.mayStart(13'000'000));
        c.started(20'000'000);  // a late start moves the next one (no grid)
        CHECK(c.earliestNs() == 30'000'000 && !c.mayStart(29'999'999) && c.mayStart(30'000'000));
        bool early = false, zero = false, negative = false, range = false;
        try { c.started(29'999'999); } catch (const std::logic_error&) { early = true; }
        CHECK(early && c.earliestNs() == 30'000'000);  // a refused start changes nothing
        try { StartCadence z(0); } catch (const std::invalid_argument&) { zero = true; }
        try { StartCadence z(-1); } catch (const std::invalid_argument&) { negative = true; }
        StartCadence big(10);
        try { big.started(INT64_MAX - 5); } catch (const std::overflow_error&) { range = true; }
        CHECK(zero && negative && range && big.earliestNs() == INT64_MIN);
    }
    // Start cadence in a queue model: 2 GPUs at 12 ms per frame (+1 ms copy on GPU1), a
    // 165 Hz display, tick-div 2 (82.5 Hz), at most 4 frames started and not shown. Tick
    // alone shows the same frames but they wait in the queue; with starts one tick
    // period apart, the shown rate stays 82.5 and the latency (start to show) drops.
    {
        const int64_t P = tickPeriodNs(165.0, 2);
        auto run = [&](bool cadence, double& fps, int64_t& p99Lat, int64_t& maxGap, int64_t& minGap) {
            ShowPacerOptions o;
            o.gpuCount = 2;
            o.tickPeriodNs = P;
            o.tickPhaseFixed = true;
            auto pacer = makeShowPacer(PacerMode::Tick, o);
            StartCadence cad(P);
            int64_t freeAt[2] = {0, 0};
            std::vector<int64_t> starts, shows, lat;
            std::mt19937 rng{3u};
            std::uniform_real_distribution<double> j(-0.03, 0.03);
            for (size_t i = 0; i < 3000; ++i) {
                const uint32_t g = uint32_t(i % 2);
                int64_t st = freeAt[g];
                if (i >= 4) st = std::max(st, shows[i - 4]);  // 4 frames started and not shown
                if (cadence) st = std::max(st, cad.earliestNs());
                if (cadence) cad.started(st);
                const int64_t done = st + int64_t(12'000'000 * (1.0 + j(rng)));
                freeAt[g] = done;
                const int64_t ready = done + (g == 1 ? 1'000'000 : 0);
                starts.push_back(st);
                shows.push_back(pacer->schedule(g, ready));
            }
            const size_t a = 500;  // skip the start-up
            maxGap = 0;
            minGap = INT64_MAX;
            for (size_t i = a; i < shows.size(); ++i) {
                lat.push_back(shows[i] - starts[i]);
                if (i > a) {
                    maxGap = std::max(maxGap, shows[i] - shows[i - 1]);
                    minGap = std::min(minGap, shows[i] - shows[i - 1]);
                }
            }
            std::sort(lat.begin(), lat.end());
            p99Lat = lat[lat.size() * 99 / 100];
            fps = double(shows.size() - 1 - a) * 1e9 / double(shows.back() - shows[a]);
        };
        double fT = 0, fC = 0;
        int64_t lT = 0, lC = 0, maxT = 0, maxC = 0, minT = 0, minC = 0;
        run(false, fT, lT, maxT, minT);
        run(true, fC, lC, maxC, minC);
        std::printf("start cadence model (12 ms frames, 2 GPUs, 165 Hz / 2): tick %.1f fps p99 latency %.1f ms; "
                    "tick + start cadence %.1f fps p99 latency %.1f ms\n",
                    fT, double(lT) / 1e6, fC, double(lC) / 1e6);
        CHECK(std::fabs(fT - 82.5) < 0.1 && std::fabs(fC - 82.5) < 0.1);
        CHECK(minT == P && maxT == P && minC == P && maxC == P);  // one frame per tick, no tick skipped
        CHECK(lC + 5'000'000 < lT);                                // the cadence takes the queue wait out
        CHECK(lC <= 2 * P + 2'000'000);                            // a frame (12.4 ms max) + its wait for a tick
    }
    // Latest-ready: grid 10 ms, frames ready at 1, 3, 12, 25, 26, 27 ms.
    {
        LatestReadyGrid g(10'000'000, 0);
        CHECK(g.nextTickAtOrAfter(1) == 10'000'000 && g.nextTickAtOrAfter(10'000'000) == 10'000'000);
        g.ready(0, 1'000'000);
        g.ready(1, 3'000'000);
        auto r = g.tick(10'000'000);  // 0 and 1 ready: show 1, drop 0
        CHECK(r.shown && r.frame == 1 && r.dropped == std::vector<uint64_t>{0});
        r = g.tick(20'000'000);  // nothing waiting
        CHECK(!r.shown && r.dropped.empty());
        g.ready(2, 12'000'000);
        g.ready(3, 25'000'000);
        g.ready(4, 26'000'000);
        r = g.tick(20'000'000 + 10'000'000);  // 2, 3, 4 ready by 30 ms: show 4, drop 2 and 3
        CHECK(r.shown && r.frame == 4 && (r.dropped == std::vector<uint64_t>{2, 3}));
        // Out-of-order ready (the later frame's copy finished first): frame 6 ready
        // at 35 ms, frame 5 at 45 ms. At 40 ms: show 6, drop 5 (never shown out of order).
        g.ready(5, 45'000'000);
        g.ready(6, 35'000'000);
        r = g.tick(40'000'000);
        CHECK(r.shown && r.frame == 6 && r.dropped == std::vector<uint64_t>{5});
        bool threw = false;
        try { g.ready(6, 1); } catch (const std::invalid_argument&) { threw = true; }
        CHECK(threw);
    }
    // Latest-ready with 2 GPUs at ~300 fps on a 165 Hz grid: one frame per tick,
    // and the shown frame was ready less than one tick before.
    {
        const int64_t P = tickPeriodNs(165.0, 1);
        LatestReadyGrid g(P, 0);
        std::mt19937 rng{5u};
        std::uniform_real_distribution<double> j(-0.03, 0.03);
        std::vector<int64_t> readyAt;
        int64_t gpuFree[2] = {0, 3'333'333};  // AFR: the GPUs run half a frame apart
        size_t shown = 0, dropped = 0, ticks = 0;
        int64_t maxAge = 0, tick = P;
        uint64_t next = 0;
        while (tick < 2'000'000'000LL) {
            // Start frames freely (both GPUs busy all the time, 6.67 ms each).
            while (true) {
                const int gpu = int(next % 2);
                const int64_t end = gpuFree[gpu] + int64_t(6'666'667 * (1.0 + j(rng)));
                if (end > tick) break;
                gpuFree[gpu] = end;
                g.ready(next, end);
                readyAt.push_back(end);
                ++next;
            }
            auto r = g.tick(tick);
            ++ticks;
            if (r.shown) {
                ++shown;
                maxAge = std::max(maxAge, tick - readyAt[r.frame]);
            }
            dropped += r.dropped.size();
            tick += P;
        }
        std::printf("latest-ready: %zu ticks, %zu shown, %zu dropped (%llu ready), shown frame at most %.2f ms old\n",
                    ticks, shown, dropped, (unsigned long long)next, double(maxAge) / 1e6);
        CHECK(shown + 2 >= ticks && shown <= ticks);
        CHECK(maxAge < P);
        CHECK(dropped > 0);
    }
}

// Firewall cases for the new variants: the same frame stream, three GPU
// labelings and three per-GPU time sets fed to the split -> identical results.
static void testTickVariantsFirewall() {
    std::mt19937 rng{17u};
    std::uniform_real_distribution<double> ms(4.0, 30.0);
    std::vector<int64_t> ready;
    int64_t t = 1'000'000'000;
    for (int f = 0; f < 2000; ++f) ready.push_back(t += int64_t(ms(rng) * 1e6));

    auto runVariant = [&](int variant, auto&& body) {
        SplitController::Options so;
        so.adaptive = true;
        so.gpuCount = 2;
        SplitController split(so);
        std::vector<int64_t> out;
        for (size_t i = 0; i < ready.size(); ++i) {
            const uint32_t gpu = variant == 0 ? uint32_t(i % 2) : variant == 1 ? 0u : uint32_t(rng() % 2);
            split.observe(gpu, variant == 2 ? int64_t(ms(rng) * 1e7) : int64_t((variant + 1) * 3'000'000));
            body(i, gpu, out);
        }
        return out;
    };
    // Divisor: tick at refresh / N on a clock grid.
    for (uint32_t div : {1u, 2u, 3u}) {
        ShowPacerOptions o;
        o.gpuCount = 2;
        o.tickPeriodNs = tickPeriodNs(165.0, div);
        o.tickPhaseFixed = true;
        std::vector<std::vector<int64_t>> outs;
        for (int v = 0; v < 3; ++v) {
            auto p = makeShowPacer(PacerMode::Tick, o);
            outs.push_back(runVariant(v, [&](size_t i, uint32_t gpu, std::vector<int64_t>& out) {
                out.push_back(p->schedule(gpu, ready[i]));
            }));
        }
        CHECK(outs[0] == outs[1] && outs[1] == outs[2]);
    }
    // Unshown limit: start decisions from counts only (resolved = frames whose
    // release time has passed by the i-th ready time).
    {
        std::vector<std::vector<int64_t>> outs;
        for (int v = 0; v < 3; ++v) {
            UnshownLimit lim(3);
            ShowPacerOptions o;
            o.gpuCount = 2;
            o.tickPeriodNs = 6'060'606;
            o.tickPhaseFixed = true;
            auto p = makeShowPacer(PacerMode::Tick, o);
            std::vector<int64_t> rel;
            outs.push_back(runVariant(v, [&](size_t i, uint32_t gpu, std::vector<int64_t>& out) {
                rel.push_back(p->schedule(gpu, ready[i]));
                uint64_t resolved = 0;
                for (int64_t r : rel) resolved += r <= ready[i];
                out.push_back(lim.mayStart(i + 1, resolved) ? 1 : 0);
            }));
        }
        CHECK(outs[0] == outs[1] && outs[1] == outs[2]);
    }
    // Latest-ready: shown frame and drop count per tick.
    {
        std::vector<std::vector<int64_t>> outs;
        for (int v = 0; v < 3; ++v) {
            const int64_t P = 6'060'606;
            LatestReadyGrid g(P, 0);
            int64_t tick = g.nextTickAtOrAfter(ready[0]);
            outs.push_back(runVariant(v, [&](size_t i, uint32_t, std::vector<int64_t>& out) {
                while (tick < ready[i]) {
                    auto r = g.tick(tick);
                    out.push_back(r.shown ? int64_t(r.frame) : -1);
                    out.push_back(int64_t(r.dropped.size()));
                    tick += P;
                }
                g.ready(i, ready[i]);
            }));
        }
        CHECK(outs[0] == outs[1] && outs[1] == outs[2]);
    }
    // Start cadence: start decisions and earliest starts from the period and the starts only.
    {
        std::vector<std::vector<int64_t>> outs;
        for (int v = 0; v < 3; ++v) {
            StartCadence cad(tickPeriodNs(165.0, 2));
            outs.push_back(runVariant(v, [&](size_t i, uint32_t, std::vector<int64_t>& out) {
                const bool ok = cad.mayStart(ready[i]);
                if (ok) cad.started(ready[i]);
                out.push_back(ok ? 1 : 0);
                out.push_back(cad.earliestNs());
            }));
        }
        CHECK(outs[0] == outs[1] && outs[1] == outs[2]);
    }
    std::printf("pacer firewall (variants): divisor 1/2/3, unshown limit 3, latest-ready, start cadence: results identical under 3 "
                "GPU labelings and 3 different per-GPU time sets fed to the split (%zu frames each)\n", ready.size());
}

// Memory of this process in KiB (mem_probe.h: RSS, or live heap under a sanitizer).
static long rssKib() { return o2g::test::memKib(); }  // RSS, or live heap in sanitizer builds

// Flat memory: a long run streamed through FrameLog (both CSVs, every detail
// field set) must not grow resident memory with the frame count. Files go to
// /dev/null so the page cache and tmpfs stay out of the measurement.
static void testFrameLogMemory() {
    std::mt19937_64 rng{7};
    std::lognormal_distribution<double> ln(std::log(6.0), 0.25);
    FrameLog log;
    log.open("/dev/null", "/dev/null", 60);
    const uint64_t warm = 200'000, total = 3'000'000;  // ~2.5 h at 330 fps
    int64_t now = 1'000'000'000;
    long rssWarm = 0;
    for (uint64_t f = 0; f < total; ++f) {
        const int64_t dt = int64_t(ln(rng) * 1e6) + (f % 997 == 0 ? 40'000'000 : 0);
        now += dt;
        FrameRecord r;
        r.frame = f;
        r.presentNs = now;
        r.gpu = int(f % 5 < 2 ? 0 : 1);
        r.gpuBeginNs = now - dt;
        r.gpuEndNs = now - 100'000;
        r.gpuMs = double(dt) / 1e6;
        r.submitNs = now - 2 * dt;
        r.doneNs = r.readyNs = now - 50'000;
        r.waitRenderNs = r.waitCopyNs = r.sleepLateNs = 1'000;
        r.costNs = dt;
        r.share0 = 0.4;
        r.hash = f;
        log.add(r);
        if (f + 1 == warm) rssWarm = rssKib();
    }
    const long rssEnd = rssKib();
    log.close();
    const FrameStats st = log.stats();
    std::printf("framelog memory: %llu frames, %s %ld KiB after %llu, %ld KiB at end (+%ld KiB)\n",
                (unsigned long long)total, o2g::test::memProbeName(), rssWarm, (unsigned long long)warm, rssEnd, rssEnd - rssWarm);
    CHECK(rssWarm > 0 && rssEnd > 0);
    // A FrameRecord is ~150 bytes: keeping 2.8 M more of them would add ~400 MiB.
    // Allow 1 MiB for histogram pages first touched by rare long intervals.
    CHECK(rssEnd - rssWarm < 1024);
    CHECK(st.frames == total - 60 && log.added() == total);
    CHECK(st.p50Ms > 5.0 && st.p50Ms < 7.0 && st.maxMs > 40.0);
}

int main() {
    testPci();
    testRouter();
    testStats();
    testPacer();
    testSplit();
    testDist();
    testFrameLogMemory();
    testPacerChoice();
    testPacerFirewall();
    testTickVariants();
    testTickVariantsFirewall();
    if (g_fail) {
        std::printf("%d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("all core tests passed\n");
    return 0;
}
