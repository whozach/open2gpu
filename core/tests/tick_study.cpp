// Open2GPU: CPU study of frame pacing with two simulated GPUs (no GPU use).
// SPDX-License-Identifier: MIT
//
// Two GPUs render alternate frames (AFR 1:1). Frame f starts when its GPU is
// free and when frame f - Q has been shown (Q images, like a swapchain; Q = 3,
// or 2 in the "2 unshown" case: a constant unshown-frame limit), takes
// the GPU's current frame time, and GPU1's frames reach the display GPU 2 ms
// later (the copy). The pacer then picks the show time; frames are shown in
// order. Printed per scenario and pacer: average fps, 1% low fps, interval cv,
// runts, share of intervals that differ from the median by > 25%, and latency
// from frame start to shown (p50 / p99).
//
// Pacers: tick at fixed rates on a clock grid (165 Hz, 165/2, 165/3: rates a
// user or a display would set), tick 165 Hz latest-ready (at a frame's tick, if
// the next frame is finished too, the next one is shown instead and this one is
// dropped; a dropped frame frees its image like a shown one), ema (FramePacer), off.
//
// Usage: o2g_tick_study [--csv]
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "afr/show_pacer.h"
#include "metrics/frame_log.h"

using namespace o2g::core;

namespace {

struct Scenario {
    std::string name;
    // Per-GPU frame time in ms at time t (s) for frame f.
    std::function<double(double t, int f, std::mt19937& rng)> frameMs;
};

struct PacerCase {
    std::string name;
    PacerMode mode;
    double hz;  // tick only
    bool latest = false;
    int unshown = 3;  // frames started and not yet shown or dropped (constant)
};

struct Result {
    double fps, low1, cv, offMedian, latP50, latP99;
    size_t runts;
    double dropShare;
};

double pct(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const double k = (double(v.size()) - 1.0) * p / 100.0;
    const size_t lo = size_t(std::floor(k)), hi = size_t(std::ceil(k));
    return v[lo] + (v[hi] - v[lo]) * (k - double(lo));
}

Result simulate(const Scenario& sc, const PacerCase& pc, int frames, uint32_t seed) {
    const int Q = pc.unshown;
    const int64_t copyNs = 2'000'000;
    std::mt19937 rng{seed};
    ShowPacerOptions o;
    o.gpuCount = 2;
    o.tickPeriodNs = pc.hz > 0.0 ? int64_t(1e9 / pc.hz) : 0;  // ema/off cases have no tick rate (hz 0)
    o.tickPhaseFixed = true;
    o.tickPhaseNs = 0;
    auto pacer = makeShowPacer(pc.mode, o);
    std::vector<int64_t> start(frames), shown(frames), readyAt(frames);
    std::vector<char> dropped(frames, 0);
    int64_t gpuFree[2] = {0, 0};
    int64_t lastTick = INT64_MIN / 2, dropTick = 0;
    const int64_t P = o.tickPeriodNs;
    auto nextTick = [P](int64_t ns) { return ns <= 0 ? 0 : (ns + P - 1) / P * P; };
    // latest-ready: frame f - 1 is resolved once frame f's ready time is known.
    auto resolve = [&](int f, bool last) {
        const int64_t t = dropTick ? dropTick : nextTick(std::max(readyAt[f], lastTick + P));
        dropTick = 0;
        if (!last && readyAt[f + 1] <= t) {
            dropped[f] = 1;
            dropTick = t;
        } else {
            lastTick = t;
        }
        shown[f] = t;  // shown or dropped at this tick (frees its image)
    };
    for (int f = 0; f < frames; ++f) {
        const int g = f % 2;
        int64_t s = gpuFree[g];
        if (f >= Q) s = std::max(s, shown[f - Q]);
        const double ms = sc.frameMs(double(s) / 1e9, f, rng);
        const int64_t end = s + int64_t(ms * 1e6);
        gpuFree[g] = end;
        const int64_t ready = end + (g == 1 ? copyNs : 0);
        start[f] = s;
        readyAt[f] = ready;
        if (pc.latest) {
            if (f > 0) resolve(f - 1, false);
            if (f == frames - 1) resolve(f, true);
            continue;
        }
        int64_t show = pacer->schedule(uint32_t(g), ready);
        if (f > 0) show = std::max(show, shown[f - 1]);  // shown in order
        start[f] = s;
        shown[f] = show;
    }
    const int skip = frames / 10;
    std::vector<int64_t> pres;
    size_t drops = 0;
    for (int f = skip; f < frames; ++f) {
        if (dropped[f]) ++drops;
        else pres.push_back(shown[f]);
    }
    const FrameStats st = computeStats(pres);
    std::vector<double> iv, lat;
    for (size_t i = 1; i < pres.size(); ++i) iv.push_back(double(pres[i] - pres[i - 1]) / 1e6);
    for (int f = skip; f < frames; ++f)
        if (!dropped[f]) lat.push_back(double(shown[f] - start[f]) / 1e6);
    const double med = pct(iv, 50);
    size_t off = 0;
    for (double x : iv) off += std::fabs(x - med) > 0.25 * med;
    return {st.avgFps, st.fps1pctLow, st.intervalCv, double(off) / double(iv.size()), pct(lat, 50), pct(lat, 99),
            st.runts, double(drops) / double(frames - skip)};
}

}  // namespace

int main(int argc, char** argv) {
    const bool csv = argc > 1 && std::strcmp(argv[1], "--csv") == 0;
    std::vector<Scenario> scenarios;
    // Steady: both GPUs equal, combined rate R fps -> per-GPU frame time 2000/R ms.
    for (double r : {300.0, 200.0, 165.0, 150.0, 130.0, 110.0, 90.0, 70.0, 55.0}) {
        char n[64];
        std::snprintf(n, sizeof n, "steady %.0f fps", r);
        scenarios.push_back({n, [r](double, int, std::mt19937& rng) {
                                 std::uniform_real_distribution<double> j(-0.03, 0.03);
                                 return 2000.0 / r * (1.0 + j(rng));
                             }});
    }
    // Variable: ~130 fps on average, +-25% over a 2 s cycle, +-10% per frame.
    scenarios.push_back({"variable 130 fps +-25% (2 s) +-10%", [](double t, int, std::mt19937& rng) {
                             std::uniform_real_distribution<double> j(-0.10, 0.10);
                             const double r = 130.0 * (1.0 + 0.25 * std::sin(2.0 * 3.14159265358979323846 * t / 2.0));
                             return 2000.0 / r * (1.0 + j(rng));
                         }});
    // Step: 200 fps, then 120 fps after 5 s.
    scenarios.push_back({"step 200 -> 120 fps at 5 s", [](double t, int, std::mt19937& rng) {
                             std::uniform_real_distribution<double> j(-0.03, 0.03);
                             return 2000.0 / (t < 5.0 ? 200.0 : 120.0) * (1.0 + j(rng));
                         }});
    // Unequal: GPU0 (display, desktop work) 30% slower than GPU1.
    scenarios.push_back({"unequal 120 fps, GPU0 30% slower", [](double, int f, std::mt19937& rng) {
                             std::uniform_real_distribution<double> j(-0.05, 0.05);
                             // combined 120 fps with T0 = 1.3 T1: 1/T0 + 1/T1 = 120/1000
                             const double t1 = (1.0 + 1.0 / 1.3) / 0.120;
                             return (f % 2 == 0 ? 1.3 * t1 : t1) * (1.0 + j(rng));
                         }});
    const std::vector<PacerCase> pacers = {{"tick 165 Hz", PacerMode::Tick, 165.0},
                                           {"tick 82.5 Hz", PacerMode::Tick, 82.5},
                                           {"tick 55 Hz", PacerMode::Tick, 55.0},
                                           {"tick 165 Hz latest-ready", PacerMode::Tick, 165.0, true},
                                           {"tick 165 Hz, 2 unshown", PacerMode::Tick, 165.0, false, 2},
                                           {"ema", PacerMode::Ema, 0.0},
                                           {"off", PacerMode::Off, 0.0}};
    if (csv)
        std::printf("scenario,pacer,fps,low1,cv,runts,off_median,lat_p50_ms,lat_p99_ms,dropped\n");
    for (const auto& sc : scenarios) {
        if (!csv) {
            std::printf("\n### %s\n\n| pacer | avg fps | 1%% low | interval cv | runts | intervals off median >25%% | latency p50 / p99 ms | dropped |\n|---|---|---|---|---|---|---|---|\n",
                        sc.name.c_str());
        }
        for (const auto& pc : pacers) {
            const Result r = simulate(sc, pc, 4000, 7u);
            if (csv)
                std::printf("%s,%s,%.1f,%.1f,%.3f,%zu,%.3f,%.2f,%.2f,%.3f\n", sc.name.c_str(), pc.name.c_str(), r.fps,
                            r.low1, r.cv, r.runts, r.offMedian, r.latP50, r.latP99, r.dropShare);
            else
                std::printf("| %s | %.1f | %.1f | %.3f | %zu | %.1f%% | %.1f / %.1f | %.1f%% |\n", pc.name.c_str(), r.fps,
                            r.low1, r.cv, r.runts, 100.0 * r.offMedian, r.latP50, r.latP99, 100.0 * r.dropShare);
        }
    }
    return 0;
}
