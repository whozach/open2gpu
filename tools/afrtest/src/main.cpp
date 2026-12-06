// Open2GPU afrtest: headless synthetic scene for AFR work.
// P1/F2: renders on ONE chosen GPU, calibrates the cost knob, writes the
// frame CSV + summary JSON (specs/METRICS.md). Two-GPU AFR comes in F4.
// SPDX-License-Identifier: MIT
#include "metrics/frame_log.h"
#include "scene.h"
#include "vk/check.h"
#include "vk/clock.h"
#include "vk/device.h"
#include "vk/instance.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

using namespace o2g::core;
using afrtest::SyntheticScene;

namespace {

struct Args {
    bool list = false;
    std::string gpu = "gpu0";
    uint32_t width = 2560, height = 1440;
    uint32_t steps = 0;        // 0 = calibrate to targetMs
    double targetMs = 12.0;
    uint32_t frames = 600, warmup = 60;
    uint32_t inflight = 2;
    uint32_t hashEvery = 0;
    int64_t dumpFrame = -1;
    std::string out = "afrtest-out";
    uint64_t vramCapMiB = 1024;
    bool validation = false;
};

void usage() {
    std::printf(
        "afrtest - Open2GPU synthetic scene (headless, no window)\n"
        "  --list                 list GPUs (sorted by PCI address) and exit\n"
        "  --gpu SPEC             gpu0 | gpu1 | PCI address like 07:00.0 (default gpu0)\n"
        "  --size WxH             render size (default 2560x1440)\n"
        "  --steps N              cost knob: raymarch steps per pixel\n"
        "  --target-ms X          calibrate steps to X ms/frame first (default 12, used when no --steps)\n"
        "  --frames N             measured frames (default 600)\n"
        "  --warmup N             unmeasured frames first (default 60)\n"
        "  --inflight N           frames queued on the GPU (default 2)\n"
        "  --hash-every N         read back + hash every Nth frame (default 0 = off; adds copy cost)\n"
        "  --dump-frame N         write frame N as frame-N.ppm into --out\n"
        "  --out DIR              output folder (default ./afrtest-out)\n"
        "  --vram-cap-mib N       VRAM cap for this run (default 1024)\n"
        "  --validation           enable the Khronos validation layer if installed\n"
        "Env O2G_GPU0 / O2G_GPU1 = PCI address remaps the gpu0/gpu1 aliases.\n");
}

bool parseArgs(int argc, char** argv, Args& a) {
    for (int i = 1; i < argc; ++i) {
        const std::string k = argv[i];
        auto val = [&]() -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", k.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (k == "--list") a.list = true;
        else if (k == "--gpu") a.gpu = val();
        else if (k == "--size") {
            if (std::sscanf(val(), "%ux%u", &a.width, &a.height) != 2) return false;
        } else if (k == "--steps") a.steps = uint32_t(std::strtoul(val(), nullptr, 10));
        else if (k == "--target-ms") a.targetMs = std::strtod(val(), nullptr);
        else if (k == "--frames") a.frames = uint32_t(std::strtoul(val(), nullptr, 10));
        else if (k == "--warmup") a.warmup = uint32_t(std::strtoul(val(), nullptr, 10));
        else if (k == "--inflight") a.inflight = uint32_t(std::strtoul(val(), nullptr, 10));
        else if (k == "--hash-every") a.hashEvery = uint32_t(std::strtoul(val(), nullptr, 10));
        else if (k == "--dump-frame") a.dumpFrame = std::strtoll(val(), nullptr, 10);
        else if (k == "--out") a.out = val();
        else if (k == "--vram-cap-mib") a.vramCapMiB = std::strtoull(val(), nullptr, 10);
        else if (k == "--validation") a.validation = true;
        else if (k == "-h" || k == "--help") {
            usage();
            std::exit(0);
        } else {
            std::fprintf(stderr, "unknown option %s\n", k.c_str());
            return false;
        }
    }
    if (a.width == 0 || a.height == 0 || a.frames < 10 || a.inflight == 0 || a.inflight > 8)
        return false;
    if (a.width > 8192 || a.height > 8192) return false;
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

double median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

// Runs frames [first, first+count) with 'inflight' queued; calls onDone per frame in order.
template <class OnDone>
void runFrames(SyntheticScene& scene, uint64_t first, uint64_t count, uint32_t steps,
               const std::function<bool(uint64_t)>& wantCopy, OnDone onDone) {
    const uint64_t q = scene.inflight();
    std::vector<int64_t> submitNs(q, 0);
    for (uint64_t i = 0; i < count + q; ++i) {
        if (i >= q) {
            const uint64_t f = first + i - q;
            auto r = scene.wait(f);
            onDone(r, submitNs[f % q], monotonicNs());
        }
        if (i < count) {
            const uint64_t f = first + i;
            submitNs[f % q] = monotonicNs();
            scene.submit(f, steps, wantCopy(f));
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    Args a;
    if (!parseArgs(argc, argv, a)) {
        usage();
        return 2;
    }
    try {
        Instance inst({a.validation, "o2g-afrtest"});
        if (a.list) {
            for (const auto& g : inst.gpus())
                std::printf("gpu%d  %s  %s  %llu MiB  %s %s\n", g.ordinal, g.pci.str().c_str(),
                            g.name.c_str(), (unsigned long long)(g.deviceLocalBytes >> 20),
                            g.driverName.c_str(), g.driverInfo.c_str());
            return 0;
        }

        const GpuInfo& gpu = inst.select(a.gpu);
        Device::Options dopts;
        dopts.vramCapBytes = a.vramCapMiB << 20;
        Device dev(inst, gpu, dopts);
        uint64_t budget = 0, usage = 0;
        dev.deviceLocalBudget(budget, usage);
        std::printf("device: %s, driver %s %s, VRAM budget %llu MiB, clock %s\n", dev.label().c_str(),
                    gpu.driverName.c_str(), gpu.driverInfo.c_str(),
                    (unsigned long long)(budget >> 20),
                    dev.hasCalibratedClock() ? "gpu-timestamp->monotonic" : "cpu-completion");

        const bool readback = a.hashEvery > 0 || a.dumpFrame >= 0;
        SyntheticScene scene(dev, {a.width, a.height, a.inflight, readback});
        std::printf("scene: %ux%u RGBA8, %u in flight, VRAM used by test %.1f MiB\n", a.width,
                    a.height, a.inflight, double(scene.vramBytes()) / (1 << 20));

        const double tickNs = dev.timestampPeriodNs();
        uint64_t nextFrame = 0;

        // ---- calibration: find steps so one frame takes ~targetMs
        uint32_t steps = a.steps;
        if (steps == 0) {
            steps = 64;
            auto noCopy = [](uint64_t) { return false; };
            for (int it = 0; it < 10; ++it) {
                std::vector<double> ends;
                runFrames(scene, nextFrame, 40, steps, noCopy,
                          [&](const SyntheticScene::Result& r, int64_t, int64_t) {
                              ends.push_back(double(r.tsEnd) * tickNs);
                          });
                nextFrame += 40;
                std::vector<double> iv;
                for (size_t i = 10; i < ends.size(); ++i) iv.push_back((ends[i] - ends[i - 1]) / 1e6);
                const double ms = median(iv);
                std::printf("calibrate: steps %u -> %.3f ms/frame\n", steps, ms);
                if (std::fabs(ms - a.targetMs) / a.targetMs < 0.02) break;
                if (ms <= 0.0) throw std::runtime_error("calibration measured 0 ms");
                const double scale = std::clamp(a.targetMs / ms, 0.25, 8.0);
                steps = std::max<uint32_t>(1, uint32_t(std::lround(steps * scale)));
                if (steps > 200000) throw std::runtime_error("calibration: steps out of range");
            }
            std::printf("calibrate: using steps %u\n", steps);
        }

        // ---- measured run
        FrameLog log;
        const uint64_t first = nextFrame;
        const uint64_t total = uint64_t(a.warmup) + a.frames;
        auto wantCopy = [&](uint64_t f) {
            const uint64_t rel = f - first;
            if (a.dumpFrame >= 0 && rel == uint64_t(a.dumpFrame)) return true;
            return a.hashEvery > 0 && rel % a.hashEvery == 0;
        };
        std::filesystem::create_directories(a.out);
        std::vector<double> wakeMs;
        uint64_t hashed = 0;
        const int64_t runStart = monotonicNs();
        runFrames(scene, first, total, steps, wantCopy,
                  [&](const SyntheticScene::Result& r, int64_t submitNs, int64_t doneNs) {
                      const uint64_t rel = r.frame - first;
                      if (rel % 60 == 0 && dev.hasCalibratedClock()) dev.calibrateClock();
                      FrameRecord rec;
                      rec.frame = rel;
                      rec.gpu = gpu.ordinal;
                      rec.submitNs = submitNs;
                      rec.doneNs = doneNs;
                      rec.gpuMs = double(r.tsEnd - r.tsBegin) * tickNs / 1e6;
                      if (dev.hasCalibratedClock()) {
                          rec.gpuBeginNs = dev.ticksToMonotonicNs(r.tsBegin);
                          rec.gpuEndNs = dev.ticksToMonotonicNs(r.tsEnd);
                          rec.presentNs = rec.gpuEndNs;
                          wakeMs.push_back(double(doneNs - rec.gpuEndNs) / 1e6);
                      } else {
                          rec.presentNs = doneNs;
                      }
                      if (r.hasPixels) {
                          rec.hash = fnv1a(r.pixels, size_t(a.width) * a.height * 4);
                          ++hashed;
                          if (a.dumpFrame >= 0 && rel == uint64_t(a.dumpFrame))
                              writePpm(a.out + "/frame-" + std::to_string(rel) + ".ppm", r.pixels,
                                       a.width, a.height);
                      }
                      log.add(rec);
                  });
        const double wallS = double(monotonicNs() - runStart) / 1e9;

        const FrameStats s = log.stats(a.warmup);
        std::vector<double> gpuMs;
        for (const auto& r : log.records())
            if (r.frame >= a.warmup) gpuMs.push_back(r.gpuMs);
        const double gpuMsMed = median(gpuMs);

        log.writeCsv(a.out + "/frames.csv", a.warmup);
        log.writeDetailCsv(a.out + "/frames-detail.csv");
        char res[32];
        std::snprintf(res, sizeof res, "%ux%u", a.width, a.height);
        const std::string gpuName = "gpu" + std::to_string(gpu.ordinal);
        std::map<std::string, std::string> cfg{
            {"resolution", res},          {"scene", "raymarch-v1"},
            {"mode", "single"},           {"gpu_list", gpuName},
            {"steps", std::to_string(steps)}, {"inflight", std::to_string(a.inflight)},
            {"frames", std::to_string(a.frames)}, {"warmup", std::to_string(a.warmup)},
            {"hash_every", std::to_string(a.hashEvery)},
            {"clock", dev.hasCalibratedClock() ? "gpu-timestamp" : "cpu-completion"}};
        const std::string gpusJson = "[{\"index\": " + std::to_string(gpu.ordinal) + ", \"name\": \"" +
                                     jsonEscape(gpu.name) + "\", \"util_avg\": null, " +
                                     "\"pcie_tx_avg_mbs\": null, \"pcie_rx_avg_mbs\": null}]";
        char extra[256];
        std::snprintf(extra, sizeof extra,
                      "\"gpu_ms_median\": %.4f, \"vram_mib\": %.1f, \"wake_ms_median\": %.4f, \"wall_s\": %.3f",
                      gpuMsMed, double(scene.vramBytes()) / (1 << 20), median(wakeMs), wallS);
        log.writeSummaryJson(a.out + "/summary.json", s, cfg,
                             gpu.driverName + " " + gpu.driverInfo, gpusJson, extra);

        std::printf("result: %s steps %u  %zu frames  avg %.2f fps (%.3f ms)  p50 %.3f  p95 %.3f  p99 %.3f ms\n",
                    gpuName.c_str(), steps, s.frames, s.avgFps, 1000.0 / s.avgFps, s.p50Ms, s.p95Ms,
                    s.p99Ms);
        std::printf("        1%% low %.2f fps  0.1%% low %.2f fps  interval_cv %.4f  stutter %.4f  runts %zu\n",
                    s.fps1pctLow, s.fps0p1pctLow, s.intervalCv, s.stutterRatio, s.runts);
        std::printf("        gpu_ms median %.3f  cpu wake after gpu end median %.3f ms  hashed %llu  wall %.2f s\n",
                    gpuMsMed, median(wakeMs), (unsigned long long)hashed, wallS);
        std::printf("        wrote %s/{frames.csv,frames-detail.csv,summary.json}\n", a.out.c_str());
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "afrtest: error: %s\n", e.what());
        return 1;
    }
}
