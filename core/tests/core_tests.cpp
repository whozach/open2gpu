// Open2GPU core unit tests (no GPU needed). SPDX-License-Identifier: MIT
#include "afr/pacer.h"
#include "afr/router.h"
#include "metrics/frame_log.h"
#include "vk/instance.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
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

int main() {
    testPci();
    testRouter();
    testStats();
    testPacer();
    if (g_fail) {
        std::printf("%d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("all core tests passed\n");
    return 0;
}
