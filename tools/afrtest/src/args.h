// Open2GPU afrtest: the command line (shared by afrtest and o2g_simrun, which writes the
// same run files from simulated GPU timings). Parsing touches no GPU.
// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace afrtest {

struct Args {
    bool list = false;
    std::vector<std::string> gpus{"gpu0"};  // first = display GPU
    std::string split;                      // "" = equal, "auto" = SplitController
    double headroom = 0.85;                 // --split auto: target load of the display GPU
    double rampS = 0.0;                     // ramp-up / ramp-down length in s (0 = none)
    uint32_t snap = 5;                      // --split auto: display share a/b with b <= snap (0 = continuous)
    double maxFps = 0.0;                    // single GPU: cap the frame rate (burn load), 0 = off
    uint32_t spinUs = 0;                    // pacer sleep: spin the last N us instead of sleeping
    bool submitThread = false;              // submit frames on their own thread (present loop never blocks on a submit)
    std::string transport = "link";         // link | cpu
    std::string linkSync = "syncfd";        // syncfd | cpu
    std::string pacer;                      // tick | ema | off; "" = O2G_PACER, else tick (2 GPUs) / off (1)
    double tickHz = -1.0;                   // pacer tick: display refresh rate; < 0 = O2G_PACER_HZ, else 165
    bool tickPhaseFirst = false;            // pacer tick: grid from the first frame instead of the clock
    uint32_t tickDiv = 0;                   // pacer tick: period = N x refresh period; 0 = O2G_PACER_DIV, else 1
    uint32_t unshown = 0;                   // start a frame only while < N are started and not shown/dropped; 0 = off
    bool latestReady = false;               // pacer tick: at each tick show the newest ready frame, drop older ones
    bool fixedStart = false;                // pacer tick: start frames one tick period (refresh x tick-div) apart
    bool printConfig = false;               // print the resolved settings and exit (no GPU use)
    uint32_t width = 2560, height = 1440;
    uint32_t steps = 0;                     // 0 = calibrate to targetMs (single GPU only)
    double targetMs = 12.0;
    uint32_t frames = 600, warmup = 60;
    uint32_t inflight = 3;
    uint32_t hashEvery = 0;
    int64_t dumpFrame = -1;
    std::string out = "afrtest-out";
    std::string feed;                       // live frame ring file (docs/frame-feed.md), empty = none
    bool traceSubmit = false;               // time each submit-path call into submit-trace.csv (GPU-PLAN.md section 5)
    uint64_t vramCapMiB = 1024;
    bool validation = false;
};

// Prints the options; title replaces the first line (nullptr = afrtest's).
void usage(const char* title = nullptr);
// Parses argv (and O2G_PACER, O2G_PACER_HZ, O2G_PACER_DIV) into a; false = invalid (message printed).
// Exits 0 after --help (usage) and 2 on a missing value.
bool parseArgs(int argc, char** argv, Args& a);
std::vector<std::string> splitList(const std::string& s, char sep);

}  // namespace afrtest
