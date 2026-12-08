// Open2GPU afrtest: the command line (see args.h). SPDX-License-Identifier: MIT
#include "args.h"

#include "afr/router.h"
#include "afr/show_pacer.h"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
#include <vector>

using namespace o2g::core;

namespace afrtest {

void usage(const char* title) {
    std::printf("%s\n", title ? title : "afrtest - Open2GPU synthetic scene (headless, no window)");
    std::printf(
        "  --list                 list GPUs (sorted by PCI address) and exit\n"
        "  --gpu SPEC             single GPU: gpu0 | gpu1 | PCI address like 07:00.0 (default gpu0)\n"
        "  --gpus A,B             AFR on two GPUs; A shows the frames (display GPU), e.g. gpu0,gpu1\n"
        "  --split a:b|auto       frames per GPU in each round, e.g. 4:5 (default 1:1); auto = measure\n"
        "                         each GPU and keep adjusting (display GPU loaded to --headroom)\n"
        "  --headroom X           --split auto: target load of the display GPU, 0.5-1 (default 0.85)\n"
        "  --ramp-s S             ramp the frame cost up (10%% -> 100%%) over S s before the warmup and down\n"
        "                         over S s after the last frame; ramp frames are in no result (default 0)\n"
        "  --snap N               --split auto: only short frame patterns, display share a/b with\n"
        "                         b <= N (1:1, 2:3, 1:2, ...; default 5); 0 = any share (irregular order)\n"
        "  --max-fps N            cap the frame rate (e.g. a background burn load), 0 = off\n"
        "  --spin-us N            pacer: busy-wait the last N us before a show time (default 0)\n"
        "  --submit-thread        submit frames from a separate thread, so a slow submit never delays\n"
        "                         showing a finished frame (default: one loop does both)\n"
        "  --transport link|cpu   how B's frames reach A: pinned host ring (default) or CPU memcpy\n"
        "  --link-sync syncfd|cpu hand-off inside the link (default syncfd)\n"
        "  --pacer tick|ema|off   frame pacing (default: $O2G_PACER, else tick with 2 GPUs, off with 1):\n"
        "                         tick = show on the display refresh grid, one frame per tick;\n"
        "                         ema = hold early frames to an even spacing from recent per-GPU frame times;\n"
        "                         off = show every frame when ready\n"
        "  --tick-hz X            pacer tick: display refresh rate in Hz, 1..1000 (default: $O2G_PACER_HZ,\n"
        "                         else 165). Headless the grid is a virtual display clock: ticks at\n"
        "                         whole multiples of the period on CLOCK_MONOTONIC, not the real display\n"
        "  --tick-phase clock|first  pacer tick: grid on the clock (default) or from the first frame\n"
        "  --tick-div N           pacer tick: tick at the refresh rate / N, 1..8 (a lower rate; default:\n"
        "                         $O2G_PACER_DIV, else 1). A user setting: no tool sets it from GPU timings\n"
        "  --unshown N            start a frame only while fewer than N frames are started and not yet\n"
        "                         shown or dropped (a constant count; default 0 = no limit)\n"
        "  --latest-ready         pacer tick: at each tick show the newest finished frame and drop older\n"
        "                         waiting ones (frames are not shown late; dropped frames are counted)\n"
        "  --fixed-start          pacer tick: start a frame no earlier than one tick period (refresh\n"
        "                         period x --tick-div) after the previous frame's start (default off)\n"
        "  --print-config         print the resolved pacer settings and exit (touches no GPU)\n"
        "  --size WxH             render size (default 2560x1440)\n"
        "  --steps N              cost knob: raymarch steps per pixel\n"
        "  --target-ms X          single GPU: calibrate steps to X ms/frame first (default 12)\n"
        "  --frames N             measured frames (default 600)\n"
        "  --warmup N             unmeasured frames first (default 60)\n"
        "  --inflight N           frames queued per GPU (default 3)\n"
        "  --hash-every N         read back + hash every Nth shown frame on the display GPU (adds a copy)\n"
        "  --dump-frame N         write shown frame N as frame-N.ppm into --out\n"
        "  --out DIR              output folder (default ./afrtest-out)\n"
        "  --feed FILE            also publish every shown frame to a live frame ring (memory-mapped\n"
        "                         file, docs/frame-feed.md) for the app's overlay panel\n"
        "  --trace-submit         time every call of the submit path (command buffer reset and record,\n"
        "                         queue submissions, link slot wait, sync-fd export and import) with the\n"
        "                         running submission count per device and queue, into --out/submit-trace.csv\n"
        "  --vram-cap-mib N       VRAM cap per GPU (default 1024)\n"
        "  --validation           enable the Khronos validation layer if installed\n"
        "Env O2G_GPU0 / O2G_GPU1 = PCI address remaps the gpu0/gpu1 aliases.\n");
}

std::vector<std::string> splitList(const std::string& s, char sep) {
    std::vector<std::string> v;
    size_t pos = 0;
    while (true) {
        const size_t c = s.find(sep, pos);
        v.push_back(s.substr(pos, c == std::string::npos ? std::string::npos : c - pos));
        if (c == std::string::npos) break;
        pos = c + 1;
    }
    return v;
}

// Strict number parsing for the command line: the whole text must be a number in [lo, hi].
static bool parseNum(const char* t, double lo, double hi, double& out) {
    char* end = nullptr;
    errno = 0;
    const double v = std::strtod(t, &end);
    if (end == t || *end || errno == ERANGE || !std::isfinite(v) || v < lo || v > hi) return false;
    out = v;
    return true;
}
static bool parseInt(const char* t, int64_t lo, int64_t hi, int64_t& out) {
    if (!*t || !(std::isdigit(static_cast<unsigned char>(t[0])) || (t[0] == '-' && std::isdigit(static_cast<unsigned char>(t[1])))))
        return false;
    char* end = nullptr;
    errno = 0;
    const long long v = std::strtoll(t, &end, 10);
    if (*end || errno == ERANGE || v < lo || v > hi) return false;
    out = v;
    return true;
}

bool parseArgs(int argc, char** argv, Args& a) {
    for (int i = 1; i < argc; ++i) {
        const std::string k = argv[i];
        auto val = [&]() -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", k.c_str());
                std::exit(2);
            }
            // A value that looks like an option means the value was left out
            // ("--gpu --print-config"): refuse instead of taking the option as the value.
            if (argv[i + 1][0] == '-' && argv[i + 1][1] == '-') {
                std::fprintf(stderr, "missing value for %s (got %s)\n", k.c_str(), argv[i + 1]);
                std::exit(2);
            }
            return argv[++i];
        };
        // Numeric options: whole value must be a number in range, else exit 2 (no GPU touched).
        auto dbl = [&](double lo, double hi, double& out) -> bool {
            const char* t = val();
            if (parseNum(t, lo, hi, out)) return true;
            std::fprintf(stderr, "invalid %s value '%s' (%g..%g)\n", k.c_str(), t, lo, hi);
            return false;
        };
        auto u32 = [&](int64_t lo, int64_t hi, uint32_t& out) -> bool {
            const char* t = val();
            int64_t v = 0;
            if (!parseInt(t, lo, hi, v)) {
                std::fprintf(stderr, "invalid %s value '%s' (%lld..%lld)\n", k.c_str(), t, (long long)lo, (long long)hi);
                return false;
            }
            out = uint32_t(v);
            return true;
        };
        if (k == "--list") a.list = true;
        else if (k == "--gpu") a.gpus = {val()};
        else if (k == "--gpus") a.gpus = splitList(val(), ',');
        else if (k == "--split") {
            a.split = val();
            if (a.split.empty()) return false;
        }
        else if (k == "--headroom") { if (!dbl(0.5, 1.0, a.headroom)) return false; }
        else if (k == "--ramp-s") { if (!dbl(0.0, 10.0, a.rampS)) return false; }
        else if (k == "--snap") { if (!u32(0, 12, a.snap)) return false; }
        else if (k == "--max-fps") { if (!dbl(0.0, 10000.0, a.maxFps)) return false; }
        else if (k == "--spin-us") { if (!u32(0, 5000, a.spinUs)) return false; }
        else if (k == "--submit-thread") a.submitThread = true;
        else if (k == "--trace-submit") a.traceSubmit = true;
        else if (k == "--transport") a.transport = val();
        else if (k == "--link-sync") a.linkSync = val();
        else if (k == "--pacer") {
            a.pacer = val();
            PacerMode m;
            if (!parsePacer(a.pacer, m)) {
                std::fprintf(stderr, "invalid --pacer value '%s' (tick | ema | off)\n", a.pacer.c_str());
                return false;
            }
        } else if (k == "--tick-hz") {
            if (!parsePacerHz(val(), a.tickHz)) {
                std::fprintf(stderr, "invalid --tick-hz value (1..1000)\n");
                return false;
            }
        }
        else if (k == "--print-config") a.printConfig = true;
        else if (k == "--tick-div") {
            if (!parsePacerDiv(val(), a.tickDiv)) {
                std::fprintf(stderr, "invalid --tick-div value (1..8)\n");
                return false;
            }
        } else if (k == "--unshown") {
            if (!u32(0, 16, a.unshown)) return false;
        } else if (k == "--latest-ready") a.latestReady = true;
        else if (k == "--fixed-start") a.fixedStart = true;
        else if (k == "--tick-phase") {
            const std::string v = val();
            if (v != "clock" && v != "first") return false;
            a.tickPhaseFirst = v == "first";
        }
        else if (k == "--size") {
            const std::string v = val();
            const size_t x = v.find('x');
            int64_t w = 0, h = 0;
            if (x == std::string::npos || !parseInt(v.substr(0, x).c_str(), 1, 8192, w) ||
                !parseInt(v.substr(x + 1).c_str(), 1, 8192, h)) {
                std::fprintf(stderr, "invalid --size value '%s' (WxH, 1..8192)\n", v.c_str());
                return false;
            }
            a.width = uint32_t(w);
            a.height = uint32_t(h);
        } else if (k == "--steps") { if (!u32(0, 100000, a.steps)) return false; }
        else if (k == "--target-ms") { if (!dbl(0.1, 1000.0, a.targetMs)) return false; }
        else if (k == "--frames") { if (!u32(10, 100'000'000, a.frames)) return false; }
        else if (k == "--warmup") { if (!u32(0, 10'000'000, a.warmup)) return false; }
        else if (k == "--inflight") { if (!u32(2, 8, a.inflight)) return false; }
        else if (k == "--hash-every") { if (!u32(0, 100'000'000, a.hashEvery)) return false; }
        else if (k == "--dump-frame") {
            const char* t = val();
            if (!parseInt(t, -1, 1'000'000'000, a.dumpFrame)) {
                std::fprintf(stderr, "invalid --dump-frame value '%s' (-1..1000000000)\n", t);
                return false;
            }
        } else if (k == "--out") {
            a.out = val();
            if (a.out.empty()) return false;
        } else if (k == "--feed") {
            a.feed = val();
            if (a.feed.empty()) return false;
        } else if (k == "--vram-cap-mib") {
            const char* t = val();
            int64_t v = 0;
            if (!parseInt(t, 64, 1'048'576, v)) {
                std::fprintf(stderr, "invalid --vram-cap-mib value '%s' (64..1048576)\n", t);
                return false;
            }
            a.vramCapMiB = uint64_t(v);
        }
        else if (k == "--validation") a.validation = true;
        else if (k == "-h" || k == "--help") {
            usage();
            std::exit(0);
        } else {
            std::fprintf(stderr, "unknown option %s\n", k.c_str());
            return false;
        }
    }
    if (a.gpus.empty() || a.gpus.size() > 2) return false;
    for (size_t i = 0; i < a.gpus.size(); ++i) {
        if (a.gpus[i].empty()) return false;
        for (size_t j = 0; j < i; ++j)
            if (a.gpus[j] == a.gpus[i]) {
                std::fprintf(stderr, "--gpus names %s twice\n", a.gpus[i].c_str());
                return false;
            }
    }
    // Split: checked here so a bad value never reaches device creation.
    if (a.split == "auto") {
        if (a.gpus.size() < 2) {
            std::fprintf(stderr, "--split auto needs two GPUs (--gpus)\n");
            return false;
        }
    } else if (!a.split.empty()) {
        try {
            const FrameRouter r(FrameRouter::parseSplit(a.split));
            if (r.deviceCount() != a.gpus.size()) {
                std::fprintf(stderr, "--split needs one weight per GPU\n");
                return false;
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "invalid --split value '%s': %s\n", a.split.c_str(), e.what());
            return false;
        }
    }
    if (a.transport != "link" && a.transport != "cpu") return false;
    if (a.linkSync != "syncfd" && a.linkSync != "cpu") return false;
    if (a.width == 0 || a.height == 0 || a.width > 8192 || a.height > 8192) return false;
    if (a.headroom < 0.5 || a.headroom > 1.0 || a.maxFps < 0.0 || a.spinUs > 5000 || a.snap > 12 || a.rampS < 0.0 || a.rampS > 10.0) return false;
    if (a.frames < 10 || a.inflight < 2 || a.inflight > 8) return false;
    if (a.tickHz < 0.0) {  // no --tick-hz: O2G_PACER_HZ, else 165
        double hz = 165.0;
        if (!pacerHzFromEnv(hz)) {
            std::fprintf(stderr, "invalid O2G_PACER_HZ value '%s' (1..1000)\n", std::getenv("O2G_PACER_HZ"));
            return false;
        }
        a.tickHz = hz;
    }
    if (!(a.tickHz >= 1.0 && a.tickHz <= 1000.0)) return false;
    if (a.tickDiv == 0) {  // no --tick-div: O2G_PACER_DIV, else 1
        uint32_t d = 1;
        if (!pacerDivFromEnv(d)) {
            std::fprintf(stderr, "invalid O2G_PACER_DIV value '%s' (1..8)\n", std::getenv("O2G_PACER_DIV"));
            return false;
        }
        a.tickDiv = d;
    }
    if (a.pacer.empty()) {  // no --pacer: O2G_PACER, else the default for the GPU count
        const char* env = std::getenv("O2G_PACER");
        if (env && *env) {
            PacerMode m;
            if (!parsePacer(env, m)) {
                std::fprintf(stderr, "invalid O2G_PACER value '%s' (tick | ema | off)\n", env);
                return false;
            }
            a.pacer = env;
        } else {
            a.pacer = a.gpus.size() > 1 ? pacerName(kDefaultPacer) : "off";  // one GPU: nothing to even out
        }
    }
    if (a.latestReady && a.pacer != pacerName(PacerMode::Tick)) {
        std::fprintf(stderr, "--latest-ready needs the tick pacer\n");
        return false;
    }
    if (a.fixedStart && a.pacer != pacerName(PacerMode::Tick)) {
        std::fprintf(stderr, "--fixed-start needs the tick pacer\n");
        return false;
    }
    if (a.gpus.size() > 1 && a.steps == 0) {
        std::fprintf(stderr, "AFR needs --steps (calibrate on one GPU first)\n");
        return false;
    }
    return true;
}

}  // namespace afrtest
