// Open2GPU core: long-run CPU soak (simulated frames, no GPU).
// SPDX-License-Identifier: MIT
//
// Two simulated GPUs render alternate frames for M minutes of simulated time
// (default 10) through the real core pieces: SplitController (automatic,
// snapped split) routes each frame and sees its cost, the chosen pacer
// (tick on a 165 Hz clock grid, or ema) picks the show time, a constant
// unshown-frame limit (3) gates starts, and FrameLog streams every frame to
// /dev/null. GPU0 (the display GPU) gets a desktop burst (+40% frame time
// for 2 s) every 30 s. Per simulated minute: frames shown, fps, latency p50,
// display-GPU share, and this process's resident memory.
//
// Pass rules per run:
//   memory  resident memory grows < 1 MiB from the end of minute 1 to the end
//   loss    every started frame is shown, in order
//   grid    (tick) every show time is a whole number of ticks from the phase
//   drift   mean fps of the second half within 0.2% of the first half's, mean
//           latency p50 within 0.5 ms (minute 1 is warm-up), and every minute's
//           fps within 0.5% of minute 2's
//   split   in the second half at most 2 share changes per desktop burst (down and
//           back up) + 2, and every minute's average display share within 0.01
//           of minute 2's (no oscillation, no drift)
// Also printed (no rule): how far the integer-ns tick grid is from an ideal
// 165 Hz clock at the end.
//
// Usage: o2g_soak [--minutes M]
#include "afr/frame_limits.h"
#include "afr/show_pacer.h"
#include "afr/split.h"
#include "metrics/frame_log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <random>
#include <string>
#include <vector>

using namespace o2g::core;

namespace {

long rssKib() {
    FILE* f = std::fopen("/proc/self/status", "r");
    if (!f) return -1;
    char line[256];
    long kib = -1;
    while (std::fgets(line, sizeof line, f))
        if (std::sscanf(line, "VmRSS: %ld kB", &kib) == 1) break;
    std::fclose(f);
    return kib;
}

struct Minute {
    uint64_t shown = 0;
    double latP50 = 0.0;
    double share0 = 0.0;
    long rss = 0;
};

struct Scenario {
    const char* name;
    double gpu0Ms, gpu1Ms;  // base frame time per GPU
};

int soak(const Scenario& sc, PacerMode mode, int minutes) {
    const int64_t kMin = 60'000'000'000LL;
    const int64_t end = int64_t(minutes) * kMin;
    const int64_t period = tickPeriodNs(165.0, 1);
    const int64_t copyNs = 2'000'000;
    std::mt19937_64 rng{42};
    std::uniform_real_distribution<double> jit(-0.05, 0.05);

    SplitController::Options so;
    so.adaptive = true;
    so.gpuCount = 2;
    so.snapPeriod = 5;
    SplitController split(so);
    ShowPacerOptions po;
    po.gpuCount = 2;
    po.tickPeriodNs = period;
    po.tickPhaseFixed = true;
    po.tickPhaseNs = 0;
    auto pacer = makeShowPacer(mode, po);
    const UnshownLimit limit(3);
    FrameLog log;
    log.open("/dev/null", "/dev/null", 0);

    std::vector<Minute> mins(size_t(minutes) + 1);
    // Per-minute latency: one buffer, reserved once and reused (the soak itself must not grow).
    std::vector<double> latBuf;
    latBuf.reserve(200'000);
    size_t latMin = 0;
    auto closeLatMinute = [&] {
        if (latBuf.empty()) return;
        std::nth_element(latBuf.begin(), latBuf.begin() + long(latBuf.size() / 2), latBuf.end());
        mins[latMin].latP50 = latBuf[latBuf.size() / 2];
        latBuf.clear();
    };
    std::deque<int64_t> recentShown;  // show times of the last frames (the limit looks back 3)
    int64_t gpuFree[2] = {0, 0}, lastShown = INT64_MIN, curMin = 0;  // curMin: minute being summed (by start time)
    uint64_t f = 0, offGrid = 0, outOfOrder = 0, updatesAtHalf = 0;
    bool halfSeen = false;
    double shareSum = 0.0;
    uint64_t shareN = 0;
    while (true) {
        // Start: the GPU is free and fewer than 3 frames are started and not yet shown.
        const uint32_t g = split.peek();
        split.commit();
        int64_t start = gpuFree[g];
        // Frames are shown in order, so by time 'start' frames 0..f-3 are resolved if
        // frame f-3 (recentShown.front()) is shown by then, else only 0..f-4.
        if (recentShown.size() == 3) {
            const uint64_t resolved = start >= recentShown.front() ? f - 2 : f - 3;
            if (!limit.mayStart(f, resolved)) start = recentShown.front();
        }
        if (start >= end) break;
        const double t = double(start) / 1e9;
        double ms = (g == 0 ? sc.gpu0Ms : sc.gpu1Ms) * (1.0 + jit(rng));
        if (g == 0 && std::fmod(t, 30.0) < 2.0) ms *= 1.4;  // desktop burst on the display GPU
        const int64_t cost = int64_t(ms * 1e6);
        const int64_t done = start + cost;
        gpuFree[g] = done;
        split.observe(g, cost);
        const int64_t ready = done + (g == 1 ? copyNs : 0);
        int64_t show = pacer->schedule(g, ready);
        if (show < lastShown) {
            ++outOfOrder;
            show = lastShown;
        }
        lastShown = show;
        if (mode == PacerMode::Tick && show % period != 0) ++offGrid;
        recentShown.push_back(show);
        if (recentShown.size() > 3) recentShown.pop_front();

        FrameRecord r;
        r.frame = f;
        r.presentNs = show;
        r.gpu = int(g);
        r.submitNs = start;
        r.readyNs = ready;
        r.costNs = cost;
        r.share0 = split.shares()[0];
        log.add(r);

        const size_t m = size_t(show / kMin);
        if (m < mins.size()) {
            if (m != latMin) {
                closeLatMinute();
                latMin = m;
            }
            ++mins[m].shown;
            if (latBuf.size() < latBuf.capacity()) latBuf.push_back(double(show - start) / 1e6);
        }
        shareSum += split.shares()[0];
        ++shareN;
        // Minute boundary (by start time): record share and memory for the minute that ended.
        const int64_t mEnd = (int64_t(curMin) + 1) * kMin;
        if (start >= mEnd) {
            mins[size_t(curMin)].share0 = shareSum / double(shareN);
            mins[size_t(curMin)].rss = rssKib();
            shareSum = 0.0;
            shareN = 0;
            ++curMin;
        }
        if (!halfSeen && start >= end / 2) {
            halfSeen = true;
            updatesAtHalf = split.updates();
        }
        ++f;
    }
    log.close();
    closeLatMinute();
    if (shareN && size_t(curMin) < mins.size()) {
        mins[size_t(curMin)].share0 = shareSum / double(shareN);
        mins[size_t(curMin)].rss = rssKib();
    }

    std::printf("\n### %s, pacer %s, %d min, %llu frames\n\n| minute | shown | fps | latency p50 ms | display share | RSS KiB |\n|---|---|---|---|---|---|\n",
                sc.name, pacerName(mode), minutes, (unsigned long long)f);
    for (int m = 0; m < minutes; ++m)
        std::printf("| %d | %llu | %.2f | %.2f | %.3f | %ld |\n", m + 1, (unsigned long long)mins[size_t(m)].shown,
                    double(mins[size_t(m)].shown) / 60.0, mins[size_t(m)].latP50, mins[size_t(m)].share0,
                    mins[size_t(m)].rss);

    int fails = 0;
    auto rule = [&](const char* name, bool ok, const std::string& v) {
        std::printf("%s %-7s %s\n", ok ? "ok  " : "FAIL", name, v.c_str());
        fails += !ok;
    };
    char buf[256];
    const long rssGrow = mins[size_t(minutes - 1)].rss - mins[0].rss;
    std::snprintf(buf, sizeof buf, "RSS +%ld KiB from minute 1 to %d", rssGrow, minutes);
    rule("memory", mins[0].rss > 0 && rssGrow < 1024, buf);
    std::snprintf(buf, sizeof buf, "%llu frames, %llu shown out of order, log has %zu", (unsigned long long)f,
                  (unsigned long long)outOfOrder, log.added());
    rule("loss", outOfOrder == 0 && log.added() == f, buf);
    if (mode == PacerMode::Tick) {
        std::snprintf(buf, sizeof buf, "%llu of %llu show times off the grid", (unsigned long long)offGrid,
                      (unsigned long long)f);
        rule("grid", offGrid == 0, buf);
    }
    if (minutes >= 3) {
        const double fps2 = double(mins[1].shown) / 60.0, lat2 = mins[1].latP50;
        double worstFps = 0.0, worstLat = 0.0;
        for (int m = 1; m < minutes; ++m) {
            worstFps = std::max(worstFps, std::fabs(double(mins[size_t(m)].shown) / 60.0 - fps2) / fps2);
            worstLat = std::max(worstLat, std::fabs(mins[size_t(m)].latP50 - lat2));
        }
        // Trend, not noise: the mean of the per-minute values over the first half
        // (minute 1 left out: warm-up) against the second half.
        double fA = 0, fB = 0, lA = 0, lB = 0;
        int nA = 0, nB = 0;
        for (int m = 1; m < minutes; ++m) {
            const double fps = double(mins[size_t(m)].shown) / 60.0, lat = mins[size_t(m)].latP50;
            if (m < (minutes + 1) / 2) { fA += fps; lA += lat; ++nA; }
            else { fB += fps; lB += lat; ++nB; }
        }
        fA /= nA; fB /= nB; lA /= nA; lB /= nB;
        std::snprintf(buf, sizeof buf,
                      "half means: fps %.2f -> %.2f (%+.3f%%), latency p50 %.3f -> %.3f ms; spread: every minute's "
                      "fps within %.3f%% and latency p50 within %.3f ms of minute 2",
                      fA, fB, 100.0 * (fB / fA - 1.0), lA, lB, 100.0 * worstFps, worstLat);
        rule("drift", std::fabs(fB / fA - 1.0) <= 0.002 && std::fabs(lB - lA) <= 0.5 && worstFps <= 0.005, buf);
    }
    // The split follows each desktop burst down and back up (2 changes per burst); more than
    // that, or a minute whose average display share moved, would be oscillation or drift.
    const uint64_t late = split.updates() - updatesAtHalf;
    const uint64_t burstsLate = uint64_t((end - end / 2) / 30'000'000'000LL) + 1;
    double worstShare = 0.0;
    for (int m = 1; m < minutes; ++m) worstShare = std::max(worstShare, std::fabs(mins[size_t(m)].share0 - mins[1].share0));
    std::snprintf(buf, sizeof buf,
                  "%llu share changes in the second half for %llu desktop bursts; minute share within %.4f of "
                  "minute 2; final %s",
                  (unsigned long long)late, (unsigned long long)burstsLate, worstShare, split.sharesString().c_str());
    rule("split", late <= 2 * burstsLate + 2 && worstShare <= 0.01, buf);
    if (mode == PacerMode::Tick) {
        const double ticks = double(end) / (1e9 / 165.0);
        const double gridErrUs = (ticks * double(period) - double(end)) / 1e3;
        std::printf("note    integer tick period %lld ns vs ideal %.3f ns: grid is %.1f us behind an ideal 165 Hz "
                    "clock after %d min (a real swapchain follows the display's vblank instead)\n",
                    (long long)period, 1e9 / 165.0, -gridErrUs, minutes);
    }
    return fails;
}

}  // namespace

int main(int argc, char** argv) {
    int minutes = 10;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--minutes") == 0 && i + 1 < argc) minutes = std::atoi(argv[++i]);
    if (minutes < 3 || minutes > 100000) {
        std::fprintf(stderr, "usage: o2g_soak [--minutes M]  (3..100000)\n");
        return 2;
    }
    const Scenario above{"above refresh (GPU0 12 ms, GPU1 10 ms: about 180 fps)", 12.0, 10.0};
    const Scenario below{"below refresh (GPU0 20 ms, GPU1 15 ms: about 120 fps)", 20.0, 15.0};
    int fails = 0;
    for (const Scenario* sc : {&above, &below})
        for (PacerMode m : {PacerMode::Tick, PacerMode::Ema}) fails += soak(*sc, m, minutes);
    std::printf("\nsoak: %d simulated minutes x 4 runs, %d rule(s) failed\n", minutes, fails);
    return fails ? 1 : 0;
}
