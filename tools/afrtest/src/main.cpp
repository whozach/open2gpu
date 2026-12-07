// Open2GPU afrtest: headless synthetic scene for AFR work.
//   single GPU:  afrtest --gpu gpu1 [--target-ms 12 | --steps N]
//   two-GPU AFR: afrtest --gpus gpu0,gpu1 --steps N [--split 4:5] [--transport link|cpu]
// Frames go to GPUs by the router; frames of the second GPU are copied to
// the first (display) GPU through a FrameTransport; the pacer spaces them;
// "present" (headless) = the paced time after the frame is complete on the
// display GPU. Writes the METRICS.md frame CSV + summary JSON.
// SPDX-License-Identifier: MIT
#include "afr/cpu_transport.h"
#include "afr/frame_limits.h"
#include "afr/latest_ready.h"
#include "afr/pacer.h"
#include "afr/show_pacer.h"
#include "afr/router.h"
#include "afr/split.h"
#include "afr/transport.h"
#include "link_transport.h"
#include "metrics/frame_log.h"
#include "metrics/submit_trace.h"
#include "scene.h"
#include "vk/check.h"
#include "vk/clock.h"
#include "vk/device.h"
#include "vk/instance.h"
#include "vk/resources.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

using namespace o2g::core;
using afrtest::SyntheticScene;

namespace {

constexpr VkFormat kFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr uint32_t kBpp = 4;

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

void usage() {
    std::printf(
        "afrtest - Open2GPU synthetic scene (headless, no window)\n"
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
bool parseNum(const char* t, double lo, double hi, double& out) {
    char* end = nullptr;
    errno = 0;
    const double v = std::strtod(t, &end);
    if (end == t || *end || errno == ERANGE || !std::isfinite(v) || v < lo || v > hi) return false;
    out = v;
    return true;
}
bool parseInt(const char* t, int64_t lo, int64_t hi, int64_t& out) {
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
    if (a.gpus.size() > 1 && a.steps == 0) {
        std::fprintf(stderr, "AFR needs --steps (calibrate on one GPU first)\n");
        return false;
    }
    return true;
}

uint64_t fnv1a(const uint8_t* p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

void writePpm(const std::string& path, const uint8_t* rgba, uint32_t w, uint32_t h) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) throw std::runtime_error("cannot write " + path);
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    std::vector<uint8_t> row(size_t(w) * 3);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x)
            std::memcpy(&row[size_t(x) * 3], rgba + (size_t(y) * w + x) * 4, 3);
        std::fwrite(row.data(), 1, row.size(), f);
    }
    std::fclose(f);
}

// Below this GPU time per frame, AFR loses 1% lows against one GPU (P1b-2, test PC).
constexpr double kAfrMinFrameMs = 4.0;

double pct(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const double k = double(v.size() - 1) * p / 100.0;
    const size_t lo = size_t(std::floor(k)), hi = size_t(std::ceil(k));
    return v[lo] + (v[hi] - v[lo]) * (k - double(lo));
}

// Sleeps until 'ns' (CLOCK_MONOTONIC). With spinNs > 0 it sleeps until
// ns - spinNs and busy-waits the rest (less wake-up jitter, costs CPU).
// Returns how late it woke up.
int64_t sleepUntil(int64_t ns, int64_t spinNs = 0) {
    const int64_t sleepTo = ns - spinNs;
    if (sleepTo > monotonicNs()) {
        timespec ts{time_t(sleepTo / 1000000000LL), long(sleepTo % 1000000000LL)};
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
        }
    }
    int64_t now = monotonicNs();
    while (now < ns) now = monotonicNs();
    return now - ns;
}

// Copies a shown image (TRANSFER_SRC_OPTIMAL on the display GPU) to the
// host and hashes it. Waits on 'sem >= value' first (the frame's done point).
class Readback {
public:
    Readback(Device& d, uint32_t w, uint32_t h) : d_(d), w_(w), h_(h) {
        const auto vis = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        try {
            buf_ = createBuffer(d_, VkDeviceSize(w) * h * kBpp, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                vis | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        } catch (const std::runtime_error&) {
            buf_ = createBuffer(d_, VkDeviceSize(w) * h * kBpp, VK_BUFFER_USAGE_TRANSFER_DST_BIT, vis,
                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        }
        cb_ = allocateCommandBuffer(d_, d_.graphics());
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        O2G_CHECK(vkCreateFence(d_.handle(), &fci, nullptr, &fence_));
    }
    ~Readback() {
        vkDeviceWaitIdle(d_.handle());
        vkDestroyFence(d_.handle(), fence_, nullptr);
        vkFreeCommandBuffers(d_.handle(), d_.graphics().pool, 1, &cb_);
        destroy(d_, buf_);
    }
    const uint8_t* read(VkImage img, VkSemaphore sem, uint64_t value, std::mutex& queueMu) {
        std::lock_guard<std::mutex> lk(queueMu);
        O2G_CHECK(vkResetCommandBuffer(cb_, 0));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        O2G_CHECK(vkBeginCommandBuffer(cb_, &bi));
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {w_, h_, 1};
        vkCmdCopyImageToBuffer(cb_, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf_.buffer, 1, &region);
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        mb.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cb_, &dep);
        O2G_CHECK(vkEndCommandBuffer(cb_));
        VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        cbi.commandBuffer = cb_;
        VkSemaphoreSubmitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        w.semaphore = sem;
        w.value = value;
        w.stageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        si.waitSemaphoreInfoCount = 1;
        si.pWaitSemaphoreInfos = &w;
        si.commandBufferInfoCount = 1;
        si.pCommandBufferInfos = &cbi;
        O2G_CHECK(vkResetFences(d_.handle(), 1, &fence_));
        {
            SubmitTrace::Call t(SubmitCall::ReadbackSubmit, traceKey(d_.handle()), traceKey(d_.graphics().queue));
            O2G_CHECK(vkQueueSubmit2(d_.graphics().queue, 1, &si, fence_));
        }
        const VkResult r = vkWaitForFences(d_.handle(), 1, &fence_, VK_TRUE, 5'000'000'000ull);
        if (r == VK_TIMEOUT) throw std::runtime_error("readback timed out");
        O2G_CHECK(r);
        return static_cast<const uint8_t*>(buf_.mapped);
    }

private:
    Device& d_;
    uint32_t w_, h_;
    Buffer buf_;
    VkCommandBuffer cb_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
};

// F2 calibration on one GPU: median gap between GPU end timestamps.
uint32_t calibrate(SyntheticScene& scene, Device& dev, double targetMs) {
    uint32_t steps = 64;
    uint64_t f = 1'000'000;  // frame numbers far from the measured run
    for (int it = 0; it < 10; ++it) {
        std::vector<double> ends;
        const uint64_t q = scene.inflight();
        for (uint64_t i = 0; i < 40 + q; ++i) {
            if (i >= q) ends.push_back(double(scene.wait(f + i - q).tsEnd) * dev.timestampPeriodNs());
            if (i < 40) scene.submit(f + i, steps);
        }
        f += 40;
        std::vector<double> iv;
        for (size_t i = 10; i < ends.size(); ++i) iv.push_back((ends[i] - ends[i - 1]) / 1e6);
        const double ms = pct(iv, 50);
        std::printf("calibrate: steps %u -> %.3f ms/frame\n", steps, ms);
        if (std::fabs(ms - targetMs) / targetMs < 0.02) break;
        if (ms <= 0.0) throw std::runtime_error("calibration measured 0 ms");
        const double scale = std::clamp(targetMs / ms, 0.25, 8.0);
        steps = std::max<uint32_t>(1, uint32_t(std::lround(steps * scale)));
        if (steps > 200000) throw std::runtime_error("calibration: steps out of range");
    }
    std::printf("calibrate: using steps %u\n", steps);
    return steps;
}

struct Gpu {
    const GpuInfo* info = nullptr;
    std::unique_ptr<Device> dev;
    std::unique_ptr<SyntheticScene> scene;
    uint32_t inUse = 0;  // frames submitted, not yet shown
};

struct InFlight {
    uint64_t frame;
    uint32_t gpu;  // router index (0 = display GPU)
    int dst;       // display-GPU image index for frames from another GPU, else -1
    FrameTransport::Done done;
    int64_t submitNs;
    double share0;
    uint32_t steps = 0;    // scene cost used for this frame (lower while ramping)
    bool measured = true;  // false: ramp-up / ramp-down frame (not in any result)
};

}  // namespace

int main(int argc, char** argv) {
    Args a;
    if (!parseArgs(argc, argv, a)) {
        usage();
        return 2;
    }
    PacerMode pacerMode = PacerMode::Off;
    parsePacer(a.pacer, pacerMode);  // checked in parseArgs
    char pacerLabel[64];
    if (pacerMode == PacerMode::Tick)
        std::snprintf(pacerLabel, sizeof pacerLabel, "tick (%.1f Hz%s)", a.tickHz / a.tickDiv,
                      a.latestReady ? ", latest-ready" : "");
    else
        std::snprintf(pacerLabel, sizeof pacerLabel, "%s", pacerName(pacerMode));
    if (a.printConfig) {
        std::printf("pacer %s tick_hz %.3f tick_phase %s gpus %zu tick_div %u unshown %u latest_ready %d trace_submit %d\n",
                    pacerName(pacerMode), a.tickHz, a.tickPhaseFirst ? "first" : "clock", a.gpus.size(), a.tickDiv,
                    a.unshown, a.latestReady ? 1 : 0, a.traceSubmit ? 1 : 0);
        return 0;
    }
    try {
        // Declared first so it outlives the link (its worker thread may still record) and the scenes.
        std::unique_ptr<SubmitTrace> trace;
        Instance inst({a.validation, "o2g-afrtest"});
        if (a.list) {
            for (const auto& g : inst.gpus())
                std::printf("gpu%d  %s  %s  %llu MiB  %s %s\n", g.ordinal, g.pci.str().c_str(),
                            g.name.c_str(), (unsigned long long)(g.deviceLocalBytes >> 20),
                            g.driverName.c_str(), g.driverInfo.c_str());
            return 0;
        }
        const bool afr = a.gpus.size() > 1;
        const bool pacerOn = pacerMode != PacerMode::Off;
        const bool autoSplit = a.split == "auto";
        if (autoSplit && !afr) throw std::runtime_error("--split auto needs two GPUs (--gpus)");
        const FrameRouter router = (a.split.empty() || autoSplit)
                                       ? FrameRouter(uint32_t(a.gpus.size()))
                                       : FrameRouter(FrameRouter::parseSplit(a.split));
        if (router.deviceCount() != a.gpus.size())
            throw std::runtime_error("--split needs one weight per GPU");
        // Auto split starts at 1:1 and adapts; a fixed split only uses it to
        // log the measured per-GPU cost.
        SplitController::Options sopts;
        sopts.gpuCount = uint32_t(a.gpus.size());
        sopts.adaptive = autoSplit;
        sopts.headroom = a.headroom;
        sopts.snapPeriod = a.snap;
        std::vector<double> w;
        for (uint32_t x : router.weights()) w.push_back(double(x));
        sopts.initialShares = w;
        SplitController split(sopts);
        const std::string splitName = autoSplit ? std::string("auto") : router.splitString();

        // ---- devices (one per GPU, picked by PCI address) and scenes
        std::vector<Gpu> gpus(a.gpus.size());
        Device::Options dopts;
        dopts.vramCapBytes = a.vramCapMiB << 20;
        if (afr && a.transport == "link") dopts.requiredExtensions = o2g::link::requiredDeviceExtensions();
        for (size_t i = 0; i < gpus.size(); ++i) {
            gpus[i].info = &inst.select(a.gpus[i]);
            for (size_t j = 0; j < i; ++j)
                if (gpus[j].info == gpus[i].info) throw std::runtime_error("the same GPU is listed twice");
            gpus[i].dev = std::make_unique<Device>(inst, *gpus[i].info, dopts);
            uint64_t budget = 0, usage = 0;
            gpus[i].dev->deviceLocalBudget(budget, usage);
            std::printf("device %zu: %s, driver %s %s, VRAM budget %llu MiB, clock %s\n", i,
                        gpus[i].dev->label().c_str(), gpus[i].info->driverName.c_str(),
                        gpus[i].info->driverInfo.c_str(), (unsigned long long)(budget >> 20),
                        gpus[i].dev->hasCalibratedClock() ? "calibrated" : "cpu-only");
            gpus[i].scene = std::make_unique<SyntheticScene>(
                *gpus[i].dev, SyntheticScene::Config{a.width, a.height, a.inflight});
        }
        Device& disp = *gpus[0].dev;

        uint32_t steps = a.steps;
        if (steps == 0) steps = calibrate(*gpus[0].scene, disp, a.targetMs);

        // ---- AFR plumbing: images on the display GPU + transport
        std::unique_ptr<FrameTransport> transport;
        std::vector<Image> dstImages;
        std::vector<bool> dstBusy;
        if (afr) {
            const VkExtent2D ext{a.width, a.height};
            if (a.transport == "link")
                transport = std::make_unique<afrtest::LinkTransport>(
                    *gpus[1].dev, disp, ext, kFormat, kBpp, 3,
                    a.linkSync == "cpu" ? o2g::link::SyncMode::CpuWait : o2g::link::SyncMode::SyncFd);
            else
                transport = std::make_unique<CpuCopyTransport>(*gpus[1].dev, disp, ext, kBpp, 3);
            for (uint32_t i = 0; i < a.inflight; ++i)
                dstImages.push_back(createImage2D(disp, ext, kFormat,
                                                  VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                                  /*shareWithTransfer=*/true));
            dstBusy.assign(dstImages.size(), false);
        }
        for (size_t i = 0; i < gpus.size(); ++i)
            std::printf("gpu%d: VRAM used by test %.1f MiB\n", gpus[i].info->ordinal,
                        double(gpus[i].dev->deviceLocalAllocated()) / (1 << 20));
        std::printf("mode %s, split %s, transport %s, pacer %s, steps %u, %ux%u, %u in flight per GPU\n",
                    afr ? "afr" : "single", splitName.c_str(),
                    transport ? transport->name() : "none", pacerLabel, steps, a.width,
                    a.height, a.inflight);

        ShowPacerOptions popts;
        popts.gpuCount = uint32_t(gpus.size());
        popts.tickPeriodNs = tickPeriodNs(a.tickHz, a.tickDiv);
        popts.tickPhaseFixed = !a.tickPhaseFirst;  // virtual display clock: ticks at k * period
        popts.tickPhaseNs = 0;
        const std::unique_ptr<ShowPacer> pacer = makeShowPacer(pacerMode, popts);
        // --latest-ready: the grid of the tick pacer, one frame per tick, the newest ready frame wins.
        LatestReadyGrid latestGrid(popts.tickPeriodNs, 0);
        int64_t lastShownTick = INT64_MIN / 2, dropTick = 0;  // dropTick: tick at which the previous frame was dropped
        uint64_t droppedAll = 0, droppedCounted = 0;
        std::unique_ptr<UnshownLimit> unshownLimit;
        if (a.unshown > 0) unshownLimit = std::make_unique<UnshownLimit>(a.unshown);
        uint64_t resolved = 0;  // frames shown or dropped (under 'mu')
        std::unique_ptr<Readback> readback;
        if (a.hashEvery > 0 || a.dumpFrame >= 0) readback = std::make_unique<Readback>(disp, a.width, a.height);
        std::filesystem::create_directories(a.out);

        // ---- frame loop: submit ahead in frame order, show in frame order
        // Phases: ramp-up (--ramp-s, cost 10% -> 100%), then warmup + measured frames at full
        // cost, then ramp-down (100% -> 10%). Ramp frames are in frames-detail.csv only.
        // Without --ramp-s the frame numbers and outputs are as before.
        const int64_t rampNs = int64_t(a.rampS * 1e9);
        enum class Phase { Up, Main, Down } phase = rampNs > 0 ? Phase::Up : Phase::Main;
        uint64_t mainStart = rampNs > 0 ? ~0ull : 0;                       // first frame at full cost
        uint64_t mainEnd = rampNs > 0 ? ~0ull : uint64_t(a.warmup) + a.frames;  // first ramp-down frame
        uint64_t total = rampNs > 0 ? ~0ull : mainEnd;                     // frames in the run (known at the end)
        int64_t phaseStart = 0;
        std::atomic<uint64_t> countFrom{rampNs > 0 ? ~0ull : uint64_t(a.warmup)}, countTo{mainEnd};
        FrameLog log;  // streams the CSVs; memory stays flat for long runs
        log.open(a.out + "/frames.csv", a.out + "/frames-detail.csv", rampNs > 0 ? ~0ull : uint64_t(a.warmup));
        if (!a.feed.empty()) log.openFeed(a.feed);  // display only: nothing in the frame loop reads it
        if (a.traceSubmit) {  // diagnostics only: nothing in the frame loop reads it
            const double expect = (double(a.warmup) + a.frames + a.rampS * 2000.0) * 12.0;
            trace = std::make_unique<SubmitTrace>(size_t(std::clamp(expect, 4096.0, double(1 << 21))));
            for (auto& g : gpus) trace->addDevice(traceKey(g.dev->handle()));  // device index = GPU index here
            SubmitTrace::setActive(trace.get());
        }
        bool logRangeSet = rampNs <= 0;
        std::deque<InFlight> q;
        Dist copyMs, holdMs, latMs, readyLatMs, waitRMs, waitCMs, lateMs;  // fixed-size per-frame stats
        std::vector<int64_t> prevEnd(gpus.size(), 0);
        std::vector<Dist> renderMs(gpus.size());
        std::vector<uint64_t> perGpu(gpus.size(), 0);
        uint64_t nextSubmit = 0, hashed = 0;
        const int64_t runStart = monotonicNs();

        // Shared by the present loop and (with --submit-thread) the submit
        // thread: q, nextSubmit, inUse, dstBusy, split routing.
        std::mutex mu, gfx0Mu;  // gfx0Mu: display GPU graphics queue (scene + readback)
        std::condition_variable cv;
        bool stop = false;
        std::string submitError;

        // Reserves the next frame (GPU, display image) under 'mu'; false = no room yet.
        auto reserve = [&](InFlight& x) -> bool {
            if (nextSubmit >= total) return false;
            const int64_t now = monotonicNs();
            if (phaseStart == 0) phaseStart = now;
            if (phase == Phase::Up && now - phaseStart >= rampNs) {
                phase = Phase::Main;
                mainStart = nextSubmit;
                mainEnd = mainStart + a.warmup + a.frames;
                countFrom = mainStart + a.warmup;
                countTo = mainEnd;
            }
            if (phase == Phase::Main && rampNs > 0 && nextSubmit >= mainEnd) {
                phase = Phase::Down;
                phaseStart = now;
            }
            if (phase == Phase::Down && now - phaseStart >= rampNs) {
                total = nextSubmit;  // ramp-down done: no more frames
                return false;
            }
            double costFrac = 1.0;
            if (phase == Phase::Up) costFrac = 0.1 + 0.9 * double(now - phaseStart) / double(rampNs);
            if (phase == Phase::Down) costFrac = 1.0 - 0.9 * double(now - phaseStart) / double(rampNs);
            const uint32_t g = autoSplit ? split.peek() : router.deviceFor(nextSubmit);
            if (gpus[g].inUse >= a.inflight) return false;
            if (unshownLimit && !unshownLimit->mayStart(nextSubmit, resolved)) return false;
            int dst = -1;
            if (g != 0) {
                for (size_t i = 0; i < dstBusy.size(); ++i)
                    if (!dstBusy[i]) {
                        dst = int(i);
                        break;
                    }
                if (dst < 0) return false;
                dstBusy[size_t(dst)] = true;
            }
            x = InFlight{nextSubmit, g, dst, {}, monotonicNs(), split.shares()[0]};
            x.measured = phase == Phase::Main;
            x.steps = x.measured ? steps : std::max<uint32_t>(1, uint32_t(double(steps) * std::clamp(costFrac, 0.1, 1.0)));
            ++gpus[g].inUse;
            if (autoSplit) split.commit();
            ++nextSubmit;
            return true;
        };
        // Records + submits a reserved frame (outside 'mu').
        auto submitFrame = [&](InFlight& x) {
            SubmitTrace::Context traceCtx(x.frame, int32_t(x.gpu));
            if (x.gpu == 0) {
                std::unique_lock<std::mutex> lk(gfx0Mu, std::defer_lock);
                {
                    SubmitTrace::Call t(SubmitCall::QueueLock, traceKey(gpus[0].dev->handle()));
                    lk.lock();
                }
                gpus[0].scene->submit(x.frame, x.steps);
                x.done = {gpus[0].scene->timeline(), x.frame + 1};
            } else {
                gpus[x.gpu].scene->submit(x.frame, x.steps);
                x.done = transport->send(x.frame, gpus[x.gpu].scene->image(x.frame), gpus[x.gpu].scene->timeline(),
                                         x.frame + 1, dstImages[size_t(x.dst)].image,
                                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            }
        };
        std::thread submitter;
        if (a.submitThread) {
            submitter = std::thread([&] {
                try {
                    for (;;) {
                        InFlight x{};
                        {
                            std::unique_lock<std::mutex> lk(mu);
                            cv.wait(lk, [&] { return stop || nextSubmit >= total || reserve(x); });
                            if (stop || x.submitNs == 0) {  // done (nothing reserved)
                                cv.notify_all();  // the frame loop may be waiting for a frame that never comes
                                return;
                            }
                        }
                        submitFrame(x);
                        {
                            std::lock_guard<std::mutex> lk(mu);
                            q.push_back(x);
                        }
                        cv.notify_all();
                    }
                } catch (const std::exception& e) {
                    std::lock_guard<std::mutex> lk(mu);
                    submitError = e.what();
                    stop = true;
                    cv.notify_all();
                }
            });
        }
        struct Joiner {  // stops and joins the submit thread on every exit path
            std::thread& t;
            std::mutex& m;
            std::condition_variable& c;
            bool& stopFlag;
            ~Joiner() {
                if (!t.joinable()) return;
                {
                    std::lock_guard<std::mutex> lk(m);
                    stopFlag = true;
                }
                c.notify_all();
                t.join();
            }
        } joiner{submitter, mu, cv, stop};

        for (uint64_t f = 0;; ++f) {
            {
                std::lock_guard<std::mutex> lk(mu);
                if (f >= total) break;
            }
            const int64_t p0 = monotonicNs();
            if (!a.submitThread) {
                for (;;) {
                    InFlight x{};
                    if (!reserve(x)) break;
                    submitFrame(x);
                    q.push_back(x);
                }
            }
            const int64_t p1 = monotonicNs();
            InFlight x{};
            {
                std::unique_lock<std::mutex> lk(mu);
                cv.wait(lk, [&] { return !q.empty() || stop || f >= total; });
                if (!submitError.empty()) throw std::runtime_error("submit thread: " + submitError);
                if (q.empty() && f >= total) break;  // ramp-down ended while waiting
                if (q.empty() || q.front().frame != f) throw std::logic_error("frame queue out of order");
                x = q.front();
                q.pop_front();
            }

            Gpu& gr = gpus[x.gpu];

            const int64_t w0 = monotonicNs();
            const SyntheticScene::Result r = gr.scene->wait(f);  // rendered (on its GPU)
            const int64_t w1 = monotonicNs();
            if (x.gpu != 0 && waitTimeline(disp, x.done.sem, x.done.value, 5'000'000'000ull) == VK_TIMEOUT)
                throw std::runtime_error("frame " + std::to_string(f) + ": copy to display GPU timed out");
            const int64_t readyNs = monotonicNs();  // complete on the display GPU

            if (f % 60 == 0)
                for (auto& g : gpus)
                    if (g.dev->hasCalibratedClock()) g.dev->calibrateClock();
            FrameRecord rec;
            rec.frame = f;
            rec.gpu = gr.info->ordinal;
            rec.submitNs = x.submitNs;
            rec.doneNs = readyNs;
            rec.gpuMs = double(r.tsEnd - r.tsBegin) * gr.dev->timestampPeriodNs() / 1e6;
            rec.readyNs = readyNs;
            rec.submitPhaseNs = p1 - p0;
            rec.waitRenderNs = w1 - w0;
            rec.waitCopyNs = readyNs - w1;
            rec.share0 = x.share0;
            if (gr.dev->hasCalibratedClock()) {
                rec.gpuBeginNs = gr.dev->ticksToMonotonicNs(r.tsBegin);
                rec.gpuEndNs = gr.dev->ticksToMonotonicNs(r.tsEnd);
                // Busy time: from when this GPU could start it (submitted and
                // its previous frame done) to its end. Desktop work that ran
                // in between counts; idle time does not.
                rec.costNs = rec.gpuEndNs - std::max(prevEnd[x.gpu], x.submitNs);
                prevEnd[x.gpu] = rec.gpuEndNs;
            } else {
                rec.costNs = int64_t(rec.gpuMs * 1e6);
            }
            if (x.measured) {  // ramp frames would bias the automatic split
                std::lock_guard<std::mutex> lk(mu);
                split.observe(x.gpu, rec.costNs);
            }

            int64_t show = 0;
            if (a.latestReady)  // a frame that was ready when the previous one was dropped takes that tick
                show = dropTick ? dropTick : latestGrid.nextTickAtOrAfter(std::max(readyNs, lastShownTick + popts.tickPeriodNs));
            else
                show = pacer->schedule(x.gpu, readyNs);
            dropTick = 0;
            if (a.maxFps > 0.0)  // frame-rate cap (burn load): never faster than maxFps
                show = std::max(show, runStart + int64_t(double(f) * 1e9 / a.maxFps));
            if (show > monotonicNs()) rec.sleepLateNs = sleepUntil(show, int64_t(a.spinUs) * 1000);
            rec.presentNs = (pacerOn || a.maxFps > 0.0) ? std::max(show, monotonicNs()) : readyNs;
            bool dropped = false;
            if (a.latestReady) {  // at the tick: is the next frame finished too? Then it is shown instead.
                std::lock_guard<std::mutex> lk(mu);
                if (!q.empty() && q.front().frame == f + 1 &&
                    waitTimeline(disp, q.front().done.sem, q.front().done.value, 0) == VK_SUCCESS) {
                    dropped = true;
                    dropTick = show;
                } else {
                    lastShownTick = show;
                }
            }

            const bool counted = f >= countFrom.load() && f < countTo.load();
            if (dropped) {
                ++droppedAll;
                if (counted) ++droppedCounted;
                {
                    std::lock_guard<std::mutex> lk(mu);
                    --gr.inUse;
                    if (x.dst >= 0) dstBusy[size_t(x.dst)] = false;
                    ++resolved;
                }
                cv.notify_all();
                continue;
            }
            const bool doHash = readback && ((a.hashEvery && f % a.hashEvery == 0) ||
                                             (a.dumpFrame >= 0 && f == uint64_t(a.dumpFrame)));
            if (doHash) {
                const VkImage img = x.gpu == 0 ? gr.scene->image(f) : dstImages[size_t(x.dst)].image;
                SubmitTrace::Context traceCtx(f, int32_t(x.gpu));
                const uint8_t* px = readback->read(img, x.done.sem, x.done.value, gfx0Mu);
                rec.hash = fnv1a(px, size_t(a.width) * a.height * kBpp);
                ++hashed;
                if (a.dumpFrame >= 0 && f == uint64_t(a.dumpFrame))
                    writePpm(a.out + "/frame-" + std::to_string(f) + ".ppm", px, a.width, a.height);
            }
            if (counted) {
                ++perGpu[x.gpu];
                renderMs[x.gpu].add(rec.gpuMs);
                holdMs.add(double(rec.presentNs - readyNs) / 1e6);
                latMs.add(double(rec.presentNs - rec.submitNs) / 1e6);
                readyLatMs.add(double(readyNs - rec.submitNs) / 1e6);
                waitRMs.add(double(rec.waitRenderNs) / 1e6);
                waitCMs.add(double(rec.waitCopyNs) / 1e6);
                if (rec.sleepLateNs) lateMs.add(double(rec.sleepLateNs) / 1e6);
                if (x.gpu != 0 && rec.gpuEndNs) copyMs.add(double(readyNs - rec.gpuEndNs) / 1e6);
            }
            if (!logRangeSet && countFrom.load() != ~0ull) {  // known once ramp-up is over
                log.setRange(countFrom.load(), countTo.load());
                logRangeSet = true;
            }
            // Copy time for the logs (copy_ns column), read after the present so it
            // cannot delay it; the frame's copy has landed (it was waited for above).
            if (x.gpu != 0 && transport) rec.copyNs = transport->copyNs(f);
            log.add(rec);

            {
                std::lock_guard<std::mutex> lk(mu);
                --gr.inUse;  // shown: its target (and display image) may be reused
                if (x.dst >= 0) dstBusy[size_t(x.dst)] = false;
                ++resolved;
            }
            cv.notify_all();
        }
        const double wallS = double(monotonicNs() - runStart) / 1e9;

        // ---- outputs
        log.close();
        const FrameStats s = log.stats();
        char res[32];
        std::snprintf(res, sizeof res, "%ux%u", a.width, a.height);
        std::string gpuList, gpusJson = "[";
        for (size_t i = 0; i < gpus.size(); ++i) {
            const std::string n = "gpu" + std::to_string(gpus[i].info->ordinal);
            gpuList += (i ? "," : "") + n;
            char buf[256];
            std::snprintf(buf, sizeof buf,
                          "%s{\"index\": %d, \"name\": \"%s\", \"frames\": %llu, \"render_ms_median\": %.4f, "
                          "\"util_avg\": null, \"pcie_tx_avg_mbs\": null, \"pcie_rx_avg_mbs\": null}",
                          i ? ", " : "", gpus[i].info->ordinal, jsonEscape(gpus[i].info->name).c_str(),
                          (unsigned long long)perGpu[i], renderMs[i].pct(50));
            gpusJson += buf;
        }
        gpusJson += "]";
        std::map<std::string, std::string> cfg{
            {"resolution", res}, {"scene", "raymarch-v1"}, {"mode", afr ? "afr" : "single"},
            {"gpu_list", gpuList}, {"split", splitName}, {"headroom", autoSplit ? std::to_string(a.headroom) : "null"},
            {"snap", autoSplit ? std::to_string(a.snap) : "null"},
            {"max_fps", std::to_string(a.maxFps)}, {"spin_us", std::to_string(a.spinUs)},
            {"submit_thread", a.submitThread ? "true" : "false"}, {"ramp_s", std::to_string(a.rampS)},
            {"transport", transport ? transport->name() : "none"}, {"pacer", pacerName(pacerMode)},
            {"tick_hz", pacerMode == PacerMode::Tick ? std::to_string(a.tickHz) : "null"},
            {"tick_phase", pacerMode == PacerMode::Tick ? (a.tickPhaseFirst ? "first" : "clock") : "null"},
            {"tick_div", pacerMode == PacerMode::Tick ? std::to_string(a.tickDiv) : "null"},
            {"unshown", std::to_string(a.unshown)}, {"latest_ready", a.latestReady ? "true" : "false"},
            {"steps", std::to_string(steps)}, {"inflight", std::to_string(a.inflight)},
            {"frames", std::to_string(a.frames)}, {"warmup", std::to_string(a.warmup)},
            {"hash_every", std::to_string(a.hashEvery)}, {"present", "cpu-observed-complete+pacer"},
            {"trace_submit", a.traceSubmit ? "true" : "false"}};
        FrameTransport::Stats ts;
        if (transport) ts = transport->stats();
        char extra[2048];
        std::snprintf(extra, sizeof extra,
                      "\"copy_ms_p50\": %.4f, \"copy_ms_p95\": %.4f, \"transport_copies\": %llu, "
                      "\"transport_ms_p50\": %.4f, \"transport_ms_p95\": %.4f, \"transport_slow\": %llu, "
                      "\"hold_ms_p50\": %.4f, \"hold_ms_p95\": %.4f, \"hold_ms_max\": %.4f, "
                      "\"latency_ms_p50\": %.4f, \"latency_ms_p95\": %.4f, \"latency_ms_p99\": %.4f, "
                      "\"ready_latency_ms_p50\": %.4f, \"ready_latency_ms_p95\": %.4f, "
                      "\"wait_render_ms_p50\": %.4f, \"wait_render_ms_p99\": %.4f, "
                      "\"wait_copy_ms_p50\": %.4f, \"wait_copy_ms_p99\": %.4f, "
                      "\"sleep_late_ms_p50\": %.4f, \"sleep_late_ms_p99\": %.4f, \"sleep_late_ms_max\": %.4f, "
                      "\"split_final\": \"%s\", \"split_updates\": %llu, "
                      "\"cost_ms_gpu0\": %.4f, \"cost_ms_gpu1\": %.4f, "
                      "\"wall_s\": %.3f, \"ema_pacer_instances\": %llu, "
                      "\"dropped_frames\": %llu, \"dropped_frames_counted\": %llu",
                      copyMs.pct(50), copyMs.pct(95), (unsigned long long)ts.copies, ts.p50Ms, ts.p95Ms,
                      (unsigned long long)ts.slowCopies, holdMs.pct(50), holdMs.pct(95), holdMs.pct(100),
                      latMs.pct(50), latMs.pct(95), latMs.pct(99), readyLatMs.pct(50), readyLatMs.pct(95),
                      waitRMs.pct(50), waitRMs.pct(99), waitCMs.pct(50), waitCMs.pct(99), lateMs.pct(50),
                      lateMs.pct(99), lateMs.pct(100), split.sharesString().c_str(),
                      (unsigned long long)split.updates(), split.costNs(0) / 1e6,
                      gpus.size() > 1 ? split.costNs(1) / 1e6 : 0.0, wallS,
                      (unsigned long long)FramePacer::instancesCreated(), (unsigned long long)droppedAll,
                      (unsigned long long)droppedCounted);
        log.writeSummaryJson(a.out + "/summary.json", s, cfg,
                             gpus[0].info->driverName + " " + gpus[0].info->driverInfo, gpusJson, extra);

        std::printf("result: %s %s split %s  steps %u  %zu frames  avg %.2f fps (%.3f ms)  p50 %.3f  p95 %.3f  p99 %.3f ms\n",
                    afr ? "afr" : "single", gpuList.c_str(), splitName.c_str(), steps, s.frames,
                    s.avgFps, 1000.0 / s.avgFps, s.p50Ms, s.p95Ms, s.p99Ms);
        std::printf("        1%% low %.2f fps  0.1%% low %.2f fps  interval_cv %.4f  stutter %.4f  runts %zu\n",
                    s.fps1pctLow, s.fps0p1pctLow, s.intervalCv, s.stutterRatio, s.runts);
        for (size_t i = 0; i < gpus.size(); ++i)
            std::printf("        gpu%d: %llu frames, render %.3f ms median\n", gpus[i].info->ordinal,
                        (unsigned long long)perGpu[i], renderMs[i].pct(50));
        // P1b-2 policy (docs/afr-design.md, section 6): below ~4 ms of GPU time per frame
        // one GPU alone gave better 1% lows than AFR on the test PC.
        double fastestMs = 0.0;
        for (size_t i = 0; i < gpus.size(); ++i)
            if (perGpu[i] && (fastestMs == 0.0 || renderMs[i].pct(50) < fastestMs)) fastestMs = renderMs[i].pct(50);
        if (fastestMs > 0.0 && fastestMs < kAfrMinFrameMs)
            std::printf("        warning: %.2f ms of GPU time per frame is under %.0f ms: here one GPU alone (not the "
                        "display GPU) gives better 1%% lows than AFR (docs/afr-design.md, section 6)\n",
                        fastestMs, kAfrMinFrameMs);
        if (afr)
            std::printf("        copy to display GPU (render end -> ready) p50 %.3f p95 %.3f ms; %s copies %llu p50 %.3f p95 %.3f slow %llu\n",
                        copyMs.pct(50), copyMs.pct(95), transport->name(), (unsigned long long)ts.copies,
                        ts.p50Ms, ts.p95Ms, (unsigned long long)ts.slowCopies);
        std::printf("        pacer hold p50 %.3f p95 %.3f max %.3f ms  hashed %llu  wall %.2f s\n", holdMs.pct(50),
                    holdMs.pct(95), holdMs.pct(100), (unsigned long long)hashed, wallS);
        std::printf("        latency submit->shown p50 %.3f p95 %.3f p99 %.3f ms (submit->ready p50 %.3f)\n",
                    latMs.pct(50), latMs.pct(95), latMs.pct(99), readyLatMs.pct(50));
        std::printf("        split %s (final shares %s, %llu changes), cost/frame gpu0 %.3f gpu1 %.3f ms\n",
                    splitName.c_str(), split.sharesString().c_str(), (unsigned long long)split.updates(),
                    split.costNs(0) / 1e6, gpus.size() > 1 ? split.costNs(1) / 1e6 : 0.0);
        std::printf("        wrote %s/{frames.csv,frames-detail.csv,summary.json}\n", a.out.c_str());

        transport.reset();  // drains copies before the images go away
        for (auto& img : dstImages) destroy(disp, img);
        if (trace) {
            SubmitTrace::setActive(nullptr);
            const std::string tp = a.out + "/submit-trace.csv";
            trace->writeCsv(tp);
            const auto ev = trace->events();
            const auto worst = std::max_element(ev.begin(), ev.end(), [](const SubmitTraceEvent& x, const SubmitTraceEvent& y) {
                return x.durNs < y.durNs;
            });
            std::printf("        submit trace: %zu calls (%llu dropped) -> %s", ev.size(),
                        (unsigned long long)trace->dropped(), tp.c_str());
            if (worst != ev.end())
                std::printf("; longest %s %.3f ms (frame %lld, device %d, submission %llu)", submitCallName(worst->call),
                            worst->durNs / 1e6, worst->frame == ~0ull ? -1LL : (long long)worst->frame, worst->device,
                            (unsigned long long)worst->deviceSubmits);
            std::printf("\n");
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "afrtest: error: %s\n", e.what());
        return 1;
    }
}
