// Open2GPU core: wake-up jitter of the pacer's wait (platform::waitUntil) on
// this machine. Not a test: prints a table (docs/portability.md). CPU only.
// Usage: o2g_wait_jitter [--hz 165] [--frames 2000] [--spin-us 0,200,1000]
// Waits for a grid of deadlines at --hz with each spin setting and reports how
// late each wait returned (it never returns early), how far off the system
// timer woke (negative = early, the busy-wait covers it) and the share of the
// time spent busy-waiting.
// SPDX-License-Identifier: MIT
#include "platform/clock.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace o2g::core;

static double pct(std::vector<int64_t> v, double p) {
    std::sort(v.begin(), v.end());
    const size_t i = size_t(double(v.size() - 1) * p / 100.0 + 0.5);
    return double(v[i]) / 1000.0;
}

int main(int argc, char** argv) {
    double hz = 165;
    int frames = 2000;
    std::vector<int64_t> spins = {0, 200, 1000};
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--hz")) hz = std::atof(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--frames")) frames = std::atoi(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--spin-us")) {
            spins.clear();
            for (const char* s = argv[i + 1]; *s;) {
                spins.push_back(std::strtoll(s, const_cast<char**>(&s), 10));
                if (*s == ',') ++s;
                else if (*s) break;
            }
        }
    }
    if (hz <= 0 || hz > 2000 || frames < 10 || spins.empty()) {
        std::fprintf(stderr, "usage: %s [--hz 165] [--frames 2000] [--spin-us 0,200,1000]\n", argv[0]);
        return 2;
    }
    const int64_t period = int64_t(1e9 / hz);
    // The system clock, noting when its timer woke up (to tell the timer's error from the busy-wait).
    struct Noting final : platform::WaitClock {
        int64_t asked = 0, woke = 0;
        bool slept = false;
        int64_t now() override { return monotonicNs(); }
        void sleepUntil(int64_t ns) override {
            asked = ns;
            platform::systemClock().sleepUntil(ns);
            woke = monotonicNs();
            slept = true;
        }
    } clock;
    std::printf("wait jitter: %d deadlines at %.0f Hz per row, timer: %s\n", frames, hz, platform::sleepMethod());
    std::printf("| spin us | late p50 us | p99 us | p99.9 us | max us | late > 1 ms | early | timer wake error p50 / p99 / max us | busy-wait %% of the time |\n");
    std::printf("|---|---|---|---|---|---|---|---|---|\n");
    for (int64_t spinUs : spins) {
        std::vector<int64_t> late, timerErr;
        late.reserve(size_t(frames));
        int early = 0, over1ms = 0;
        int64_t busy = 0;
        const int64_t t0 = monotonicNs();
        int64_t d = t0 + period;
        for (int f = 0; f < frames; ++f, d += period) {
            clock.slept = false;
            const int64_t start = monotonicNs();
            const int64_t l = platform::waitUntil(clock, d, spinUs * 1000);
            const int64_t after = monotonicNs();
            early += after < d;
            over1ms += l > 1'000'000;
            late.push_back(l);
            if (clock.slept) timerErr.push_back(clock.woke - clock.asked);
            busy += after - (clock.slept ? clock.woke : start);
            if (after > d + period) d = after - (after - d) % period;  // missed whole periods: rejoin the grid
        }
        const double total = double(monotonicNs() - t0);
        std::string te = "-";
        if (!timerErr.empty()) {
            char b[96];
            std::snprintf(b, sizeof b, "%.1f / %.1f / %.1f", pct(timerErr, 50), pct(timerErr, 99), pct(timerErr, 100));
            te = b;
        }
        std::printf("| %lld | %.1f | %.1f | %.1f | %.1f | %d | %d | %s | %.1f |\n", (long long)spinUs, pct(late, 50),
                    pct(late, 99), pct(late, 99.9), pct(late, 100), over1ms, early, te.c_str(),
                    100.0 * double(busy) / total);
    }
    return 0;
}
