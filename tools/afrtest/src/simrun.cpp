// Open2GPU o2g_simrun: afrtest's run files from SIMULATED GPU timings (CPU only, no GPU,
// no Vulkan call, no driver). Takes afrtest's command line (args.h) and writes what afrtest
// writes into --out: frames.csv, frames-detail.csv, summary.json, submit-trace.csv
// (--trace-submit), the live frame ring (--feed), plus a SIMULATED marker file. The frame
// path is the real core: the router or the automatic split (SplitController), the pacer
// (makeShowPacer: tick / ema / off), the unshown-frame limit, the fixed start, the frame log and the submit
// trace; only the GPUs are a model: per-frame cost = steps x ms-per-step x pixels, a desktop
// load on GPU0, seeded jitter, a copy to the display GPU on a serial link, a late wake-up of
// the present thread. Every output says "simulated": nothing here is a measurement, and the
// report and analysis tools refuse it unless asked (--allow-simulated). See docs/rehearsal.md.
//
// Simulation options (also from $O2G_SIM_ARGS, read first; the command line wins):
//   --sim-ms-per-step A[,B]  ms per raymarch step at 2560x1440 for GPU0[,GPU1] (default 0.0205)
//   --sim-desktop-pct P      extra cost on GPU0 for the desktop it drives (default 5)
//   --sim-jitter X           uniform cost jitter +-X (default 0.03)
//   --sim-copy-ms X          copy of a frame to the display GPU (default: size / 6 GB/s)
//   --sim-late-us X          mean late wake-up of the present thread after a sleep (default 60)
//   --sim-spike-every N      every Nth frame on GPU0 costs --sim-spike-ms more (default 0 = never)
//   --sim-spike-ms X         (default 8)
//   --sim-stall-every N      every Nth render submission on GPU1 blocks --sim-stall-ms (default 0)
//   --sim-stall-ms X         (default 2)
//   --sim-seed S             random seed (default 1)
//   --sim-realtime           show each frame at its simulated time on the real clock (a live
//                            stream for the frame ring and the app's Live page); default: write at once
// $O2G_SIM_BURN = DELAY_S:DUR_S:PCT: GPU0 costs PCT % more from DELAY_S to DELAY_S + DUR_S after
//   the start (the burn load of the runners' burn parts; not applied to a --max-fps run, which
//   is the burner itself).
// Exit: 0 done, 1 error, 2 invalid or unsimulated option (--list, --dump-frame, --latest-ready).
// SPDX-License-Identifier: MIT
#include "args.h"

#include "afr/frame_limits.h"
#include "afr/pacer.h"
#include "afr/router.h"
#include "afr/show_pacer.h"
#include "afr/split.h"
#include "metrics/dist.h"
#include "metrics/frame_log.h"
#include "metrics/submit_trace.h"
#include "platform/clock.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <map>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace o2g::core;

namespace {

struct Sim {
    std::vector<double> msPerStep{0.0205, 0.0205};
    double desktopPct = 5.0, jitter = 0.03, copyMs = -1.0, lateUs = 60.0, spikeMs = 8.0, stallMs = 2.0;
    uint64_t spikeEvery = 0, stallEvery = 0, seed = 1;
    bool realtime = false;
    double burnDelayS = -1.0, burnDurS = 0.0, burnPct = 0.0;
};

bool num(const std::string& t, double lo, double hi, double& out) {
    char* end = nullptr;
    errno = 0;
    const double v = std::strtod(t.c_str(), &end);
    if (t.empty() || *end || errno == ERANGE || !std::isfinite(v) || v < lo || v > hi) return false;
    out = v;
    return true;
}

// Takes the --sim-* options out of 'args' into 's'; false (message printed) on a bad one.
bool takeSimArgs(std::vector<std::string>& args, Sim& s) {
    std::vector<std::string> rest;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& k = args[i];
        if (k.rfind("--sim-", 0) != 0) {
            rest.push_back(k);
            continue;
        }
        if (k == "--sim-realtime") {
            s.realtime = true;
            continue;
        }
        if (i + 1 >= args.size()) {
            std::fprintf(stderr, "missing value for %s\n", k.c_str());
            return false;
        }
        const std::string v = args[++i];
        double d = 0;
        bool ok = true;
        if (k == "--sim-ms-per-step") {
            s.msPerStep.clear();
            for (const std::string& p : afrtest::splitList(v, ',')) {
                ok = ok && num(p, 1e-6, 10.0, d);
                s.msPerStep.push_back(d);
            }
            ok = ok && s.msPerStep.size() <= 2;
            if (ok && s.msPerStep.size() == 1) s.msPerStep.push_back(s.msPerStep[0]);
        } else if (k == "--sim-desktop-pct") ok = num(v, 0, 1000, s.desktopPct);
        else if (k == "--sim-jitter") ok = num(v, 0, 0.9, s.jitter);
        else if (k == "--sim-copy-ms") ok = num(v, 0, 1000, s.copyMs);
        else if (k == "--sim-late-us") ok = num(v, 0, 1e6, s.lateUs);
        else if (k == "--sim-spike-ms") ok = num(v, 0, 10000, s.spikeMs);
        else if (k == "--sim-stall-ms") ok = num(v, 0, 10000, s.stallMs);
        else if (k == "--sim-spike-every" || k == "--sim-stall-every" || k == "--sim-seed") {
            ok = num(v, 0, 1e15, d) && d == std::floor(d);
            (k == "--sim-spike-every" ? s.spikeEvery : k == "--sim-stall-every" ? s.stallEvery : s.seed) = uint64_t(d);
        } else {
            std::fprintf(stderr, "unknown option %s\n", k.c_str());
            return false;
        }
        if (!ok) {
            std::fprintf(stderr, "invalid %s value '%s'\n", k.c_str(), v.c_str());
            return false;
        }
    }
    args = rest;
    return true;
}

bool parseBurn(const char* env, Sim& s) {
    if (!env || !*env) return true;
    const std::vector<std::string> p = afrtest::splitList(env, ':');
    return p.size() == 3 && num(p[0], 0, 1e6, s.burnDelayS) && num(p[1], 0, 1e6, s.burnDurS) &&
           num(p[2], 0, 10000, s.burnPct);
}

uint64_t frameHash(uint64_t frame, uint32_t steps, uint32_t w, uint32_t h) {
    // The image a frame number gives: the same on every GPU (as the real scene's is).
    uint64_t x = 1469598103934665603ull;
    for (uint64_t v : {frame, uint64_t(steps), uint64_t(w) << 32 | h}) {
        for (int i = 0; i < 8; ++i) {
            x ^= (v >> (8 * i)) & 0xff;
            x *= 1099511628211ull;
        }
    }
    return x | 1;
}

std::string fmt(const char* f, double v) {
    char b[64];
    std::snprintf(b, sizeof b, f, v);
    return b;
}

constexpr const char* kSimHelp =
    "Simulation (o2g_simrun only; also from $O2G_SIM_ARGS, read first; the command line wins):\n"
    "  --sim-ms-per-step A[,B]  ms per raymarch step at 2560x1440 for GPU0[,GPU1] (default 0.0205)\n"
    "  --sim-desktop-pct P      extra cost on GPU0 for the desktop it drives, 0-1000 (default 5)\n"
    "  --sim-jitter X           uniform cost jitter +-X, 0-0.9 (default 0.03)\n"
    "  --sim-copy-ms X          copy of a frame to the display GPU (default: frame size / 6 GB/s)\n"
    "  --sim-late-us X          mean late wake-up of the present thread after a sleep (default 60)\n"
    "  --sim-spike-every N      every Nth frame on GPU0 costs --sim-spike-ms more (default 0 = never)\n"
    "  --sim-spike-ms X         (default 8)\n"
    "  --sim-stall-every N      every Nth render submission on GPU1 blocks --sim-stall-ms (default 0)\n"
    "  --sim-stall-ms X         (default 2)\n"
    "  --sim-seed S             random seed (default 1)\n"
    "  --sim-realtime           show each frame at its simulated time on the real clock (live stream)\n"
    "Env O2G_SIM_BURN = DELAY_S:DUR_S:PCT: GPU0 costs PCT % more from DELAY_S to DELAY_S + DUR_S.\n"
    "Not simulated (exit 2): --list, --dump-frame, --latest-ready.\n";
constexpr const char* kSimNote = "SIMULATED run (o2g_simrun): GPU timings come from a model, not from a GPU. Not a measurement.";

}  // namespace

int main(int argc, char** argv) {
    // $O2G_SIM_ARGS first, then the command line (a later option wins).
    std::vector<std::string> args;
    if (const char* e = std::getenv("O2G_SIM_ARGS")) {
        std::string cur;
        for (const char* p = e;; ++p) {
            if (*p == ' ' || *p == '\t' || !*p) {
                if (!cur.empty()) args.push_back(cur);
                cur.clear();
                if (!*p) break;
            } else {
                cur += *p;
            }
        }
    }
    for (int i = 1; i < argc; ++i) args.push_back(argv[i]);
    Sim sim;
    if (!takeSimArgs(args, sim)) return 2;
    if (!parseBurn(std::getenv("O2G_SIM_BURN"), sim)) {
        std::fprintf(stderr, "invalid O2G_SIM_BURN value (DELAY_S:DUR_S:PCT)\n");
        return 2;
    }
    for (const std::string& k : args) {
        if (k == "--list" || k == "--dump-frame" || k == "--latest-ready") {
            std::fprintf(stderr, "o2g_simrun: %s is not simulated\n", k.c_str());
            return 2;
        }
        if (k == "-h" || k == "--help") {
            afrtest::usage("o2g_simrun - afrtest's run files from SIMULATED GPU timings (no GPU, no driver; docs/rehearsal.md)");
            std::fputs(kSimHelp, stdout);
            return 0;
        }
    }
    std::vector<char*> av{argv[0]};
    for (std::string& s : args) av.push_back(s.data());
    afrtest::Args a;
    if (!afrtest::parseArgs(int(av.size()), av.data(), a)) {
        afrtest::usage("o2g_simrun - afrtest's run files from SIMULATED GPU timings");
        return 2;
    }
    PacerMode pacerMode = PacerMode::Off;
    parsePacer(a.pacer, pacerMode);
    if (a.printConfig) {
        std::printf("pacer %s tick_hz %.3f tick_phase %s gpus %zu tick_div %u unshown %u latest_ready %d trace_submit %d fixed_start %d simulated 1\n",
                    pacerName(pacerMode), a.tickHz, a.tickPhaseFirst ? "first" : "clock", a.gpus.size(), a.tickDiv,
                    a.unshown, 0, a.traceSubmit ? 1 : 0, a.fixedStart ? 1 : 0);
        return 0;
    }
    try {
        std::printf("SIMULATED: o2g_simrun, no GPU is used; every number below comes from a model\n");
        const bool afr = a.gpus.size() > 1;
        const bool pacerOn = pacerMode != PacerMode::Off;
        const bool autoSplit = a.split == "auto";
        const FrameRouter router = (a.split.empty() || autoSplit) ? FrameRouter(uint32_t(a.gpus.size()))
                                                                  : FrameRouter(FrameRouter::parseSplit(a.split));
        SplitController::Options sopts;
        sopts.gpuCount = uint32_t(a.gpus.size());
        sopts.adaptive = autoSplit;
        sopts.headroom = a.headroom;
        sopts.snapPeriod = a.snap;
        for (uint32_t x : router.weights()) sopts.initialShares.push_back(double(x));
        SplitController split(sopts);
        const std::string splitName = autoSplit ? std::string("auto") : router.splitString();

        // The model's GPUs: GPUn is the PCI-ordered alias; a PCI address counts as GPU1 unless it is the first.
        std::vector<int> ord;
        for (size_t i = 0; i < a.gpus.size(); ++i)
            ord.push_back(a.gpus[i] == "gpu0" ? 0 : a.gpus[i] == "gpu1" ? 1 : int(i));
        const double pix = double(a.width) * a.height / (2560.0 * 1440.0);
        auto baseMs = [&](size_t i, uint32_t steps) {
            double ms = steps * sim.msPerStep[size_t(std::min(ord[i], 1))] * pix;
            if (ord[i] == 0) ms *= 1.0 + sim.desktopPct / 100.0;
            return ms;
        };
        uint32_t steps = a.steps;
        if (steps == 0) {  // afrtest calibrates on its one GPU; the model knows its cost per step
            steps = std::max<uint32_t>(1, uint32_t(std::lround(a.targetMs / baseMs(0, 1))));
            std::printf("calibrate: steps %u -> %.3f ms/frame (simulated)\n", steps, baseMs(0, steps));
            std::printf("calibrate: using steps %u\n", steps);
        }
        const double copyMs = sim.copyMs >= 0 ? sim.copyMs : double(a.width) * a.height * 4 / 6e9 * 1e3;
        char pacerLabel[64];
        if (pacerMode == PacerMode::Tick)
            std::snprintf(pacerLabel, sizeof pacerLabel, "tick (%.1f Hz%s)", a.tickHz / a.tickDiv,
                          a.fixedStart ? ", fixed start" : "");
        else
            std::snprintf(pacerLabel, sizeof pacerLabel, "%s", pacerName(pacerMode));
        for (size_t i = 0; i < a.gpus.size(); ++i)
            std::printf("gpu%d: SIMULATED, %.3f ms per frame at steps %u\n", ord[i], baseMs(i, steps), steps);
        std::printf("mode %s, split %s, transport %s, pacer %s, steps %u, %ux%u, %u in flight per GPU\n",
                    afr ? "afr" : "single", splitName.c_str(), afr ? "simulated" : "none", pacerLabel, steps,
                    a.width, a.height, a.inflight);

        ShowPacerOptions popts;
        popts.gpuCount = uint32_t(a.gpus.size());
        popts.tickPeriodNs = tickPeriodNs(a.tickHz, a.tickDiv);
        popts.tickPhaseFixed = !a.tickPhaseFirst;
        popts.tickPhaseNs = 0;
        const std::unique_ptr<ShowPacer> pacer = makeShowPacer(pacerMode, popts);
        std::unique_ptr<UnshownLimit> unshownLimit;
        if (a.unshown > 0) unshownLimit = std::make_unique<UnshownLimit>(a.unshown);
        std::unique_ptr<StartCadence> startCadence;  // --fixed-start
        if (a.fixedStart) startCadence = std::make_unique<StartCadence>(popts.tickPeriodNs);

        std::filesystem::create_directories(a.out);
        {
            FILE* m = std::fopen((a.out + "/SIMULATED").c_str(), "w");
            if (!m) throw std::runtime_error("cannot write " + a.out + "/SIMULATED");
            std::fprintf(m, "%s\nmodel: ms_per_step %.5f,%.5f desktop_pct %.1f jitter %.3f copy_ms %.3f late_us %.0f "
                            "spike %llu/%.1f ms stall %llu/%.1f ms seed %llu burn %s\n",
                         kSimNote, sim.msPerStep[0], sim.msPerStep[1], sim.desktopPct, sim.jitter, copyMs, sim.lateUs,
                         (unsigned long long)sim.spikeEvery, sim.spikeMs, (unsigned long long)sim.stallEvery,
                         sim.stallMs, (unsigned long long)sim.seed,
                         sim.burnDelayS >= 0 ? (std::to_string(sim.burnDelayS) + "+" + std::to_string(sim.burnDurS) + "s " +
                                                std::to_string(sim.burnPct) + "%").c_str()
                                             : "none");
            std::fclose(m);
        }
        const int64_t rampNs = int64_t(a.rampS * 1e9);
        FrameLog log;
        log.open(a.out + "/frames.csv", a.out + "/frames-detail.csv", rampNs > 0 ? ~0ull : uint64_t(a.warmup));
        if (!a.feed.empty()) log.openFeed(a.feed);
        static int64_t simNow = 0;  // the trace's clock: simulated time
        std::unique_ptr<SubmitTrace> trace;
        const uint64_t devKey[2] = {0x5100, 0x5101}, gfxQ[2] = {0x5200, 0x5201}, xferQ[2] = {0x5300, 0x5301};
        if (a.traceSubmit) {
            const double expect = (double(a.warmup) + a.frames + a.rampS * 2000.0) * 12.0;
            trace = std::make_unique<SubmitTrace>(size_t(std::clamp(expect, 4096.0, double(1 << 21))),
                                                  [] { return simNow; });
            for (size_t i = 0; i < a.gpus.size(); ++i) trace->addDevice(devKey[i]);
        }

        std::mt19937_64 rng(sim.seed);
        std::uniform_real_distribution<double> jit(-sim.jitter, sim.jitter), u01(0.0, 1.0);
        std::exponential_distribution<double> lateDist(sim.lateUs > 0 ? 1.0 / sim.lateUs : 1.0);
        auto us = [&](double lo, double hi) { return int64_t((lo + (hi - lo) * u01(rng)) * 1000.0); };

        const int64_t t0 = monotonicNs();
        enum class Phase { Up, Main, Down } phase = rampNs > 0 ? Phase::Up : Phase::Main;
        uint64_t mainEnd = rampNs > 0 ? ~0ull : uint64_t(a.warmup) + a.frames;
        uint64_t countFrom = rampNs > 0 ? ~0ull : uint64_t(a.warmup), countTo = mainEnd;
        int64_t phaseStart = t0;
        bool rangeSet = rampNs <= 0;
        const size_t n = a.gpus.size();
        std::vector<int64_t> gpuFree(n, t0), prevEnd(n, 0);
        std::vector<std::deque<int64_t>> outstanding(n);  // present times of each GPU's frames in flight
        std::deque<int64_t> presents;                     // the last frames' present times (unshown limit)
        int64_t copyFree = t0, prevPresent = t0, prevSubmit = t0;
        uint64_t subs1 = 0, hashed = 0;
        Dist copyD, holdD, latD, readyLatD, waitRD, waitCD, lateD;
        std::vector<Dist> renderD(n);
        std::vector<uint64_t> perGpu(n, 0);
        uint64_t f = 0;
        for (;; ++f) {
            const uint32_t g = autoSplit ? split.peek() : router.deviceFor(f);
            // Submit: in order, when the GPU has a free slot and the unshown limit allows it.
            int64_t sub = std::max(prevSubmit, t0);
            if (outstanding[g].size() >= a.inflight) {
                sub = std::max(sub, outstanding[g].front());
                outstanding[g].pop_front();
            }
            if (unshownLimit && presents.size() >= a.unshown)
                sub = std::max(sub, presents[presents.size() - a.unshown]);
            if (startCadence) sub = std::max(sub, startCadence->earliestNs());
            if (phase == Phase::Up && sub - phaseStart >= rampNs) {
                phase = Phase::Main;
                mainEnd = f + a.warmup + a.frames;
                countFrom = f + a.warmup;
                countTo = mainEnd;
            }
            if (phase == Phase::Main && rampNs > 0 && f >= mainEnd) {
                phase = Phase::Down;
                phaseStart = sub;
            }
            if (phase == Phase::Down && sub - phaseStart >= rampNs) break;
            if (phase == Phase::Main && rampNs <= 0 && f >= mainEnd) break;
            if (startCadence) startCadence->started(sub);
            double costFrac = 1.0;
            if (phase == Phase::Up) costFrac = 0.1 + 0.9 * double(sub - phaseStart) / double(rampNs);
            if (phase == Phase::Down) costFrac = 1.0 - 0.9 * double(sub - phaseStart) / double(rampNs);
            const bool measured = phase == Phase::Main;
            const uint32_t fsteps = measured ? steps : std::max<uint32_t>(1, uint32_t(double(steps) * std::clamp(costFrac, 0.1, 1.0)));
            if (autoSplit) split.commit();
            const double share0 = split.shares()[0];

            // The submit path's calls (and the trace of them).
            SubmitTrace::Context traceCtx(f, int32_t(g));
            int64_t t = sub;
            auto call = [&](SubmitCall c, size_t dev, uint64_t q, int64_t dur) {
                if (trace) trace->record(c, t, t + dur, devKey[dev], q);
                t += dur;
            };
            if (g == 0) call(SubmitCall::QueueLock, 0, 0, us(0.5, 3));
            call(SubmitCall::CmdReset, g, 0, us(2, 8));
            call(SubmitCall::CmdRecord, g, 0, us(15, 40));
            int64_t submitDur = us(25, 80);
            if (g != 0 && sim.stallEvery && ++subs1 % sim.stallEvery == 0) submitDur += int64_t(sim.stallMs * 1e6);
            call(SubmitCall::QueueSubmit, g, gfxQ[g], submitDur);
            const int64_t renderQueued = t;
            if (g != 0) {
                call(SubmitCall::LinkSlotWait, g, 0, us(1, 5));
                call(SubmitCall::LinkRecordSrc, g, 0, us(5, 15));
                call(SubmitCall::LinkSubmitSrc, g, xferQ[g], us(20, 60));
                call(SubmitCall::SemFdExport, g, 0, us(4, 15));
                call(SubmitCall::SemFdImport, 0, 0, us(4, 15));
                call(SubmitCall::LinkRecordDst, 0, 0, us(5, 15));
                call(SubmitCall::LinkSubmitDst, 0, xferQ[0], us(20, 60));
            }
            prevSubmit = t;

            // The GPU: cost from the model.
            double ms = baseMs(g, fsteps) * (1.0 + jit(rng));
            const double el = double(sub - t0) / 1e9;
            if (ord[g] == 0 && sim.burnDelayS >= 0 && a.maxFps <= 0 && el >= sim.burnDelayS &&
                el < sim.burnDelayS + sim.burnDurS)
                ms *= 1.0 + sim.burnPct / 100.0;
            if (ord[g] == 0 && sim.spikeEvery && f % sim.spikeEvery == sim.spikeEvery - 1) ms += sim.spikeMs;
            const int64_t cost = int64_t(ms * 1e6);
            const int64_t start = std::max(renderQueued, gpuFree[g]);
            const int64_t done = start + cost;
            gpuFree[g] = done;
            int64_t ready = done, copyStart = done;
            if (g != 0) {  // one copy at a time on the link
                copyStart = std::max(done, copyFree);
                ready = copyFree = copyStart + int64_t(copyMs * 1e6 * (1.0 + jit(rng) / 2));
            }
            FrameRecord rec;
            rec.frame = f;
            rec.gpu = ord[g];
            rec.submitNs = sub;
            rec.gpuBeginNs = start;
            rec.gpuEndNs = done;
            rec.gpuMs = double(cost) / 1e6;
            rec.costNs = done - std::max(prevEnd[g], sub);
            prevEnd[g] = done;
            if (measured) split.observe(g, rec.costNs);
            // The present loop waits for this frame after showing the previous one.
            const int64_t loopAt = prevPresent;
            const int64_t readyObs = std::max(ready, loopAt) + us(5, 30);
            rec.readyNs = rec.doneNs = readyObs;
            rec.waitRenderNs = std::max<int64_t>(0, done - loopAt);
            rec.waitCopyNs = std::max<int64_t>(0, readyObs - std::max(done, loopAt));
            rec.submitPhaseNs = t - sub;
            rec.share0 = share0;
            if (g != 0) rec.copyNs = ready - copyStart;
            int64_t show = pacer->schedule(g, readyObs);
            if (a.maxFps > 0.0) show = std::max(show, t0 + int64_t(double(f) * 1e9 / a.maxFps));
            if (pacerOn || a.maxFps > 0.0) {
                if (show > readyObs) rec.sleepLateNs = int64_t(lateDist(rng) * 1000.0 * (sim.lateUs > 0));
                rec.presentNs = std::max(show, readyObs) + rec.sleepLateNs;
            } else {
                rec.presentNs = readyObs;
            }
            if (a.hashEvery && f % a.hashEvery == 0) {
                rec.hash = frameHash(f, fsteps, a.width, a.height);
                simNow = rec.presentNs;
                if (trace) trace->record(SubmitCall::ReadbackSubmit, rec.presentNs, rec.presentNs + us(20, 50),
                                         devKey[0], gfxQ[0]);
                ++hashed;
            }
            prevPresent = rec.presentNs;
            outstanding[g].push_back(rec.presentNs);
            presents.push_back(rec.presentNs);
            if (presents.size() > 32) presents.pop_front();

            const bool counted = f >= countFrom && f < countTo;
            if (counted) {
                ++perGpu[g];
                renderD[g].add(rec.gpuMs);
                holdD.add(double(rec.presentNs - readyObs) / 1e6);
                latD.add(double(rec.presentNs - sub) / 1e6);
                readyLatD.add(double(readyObs - sub) / 1e6);
                waitRD.add(double(rec.waitRenderNs) / 1e6);
                waitCD.add(double(rec.waitCopyNs) / 1e6);
                if (rec.sleepLateNs) lateD.add(double(rec.sleepLateNs) / 1e6);
                if (g != 0) copyD.add(double(ready - done) / 1e6);
            }
            if (!rangeSet && countFrom != ~0ull) {
                log.setRange(countFrom, countTo);
                rangeSet = true;
            }
            if (sim.realtime) platform::waitUntil(platform::systemClock(), rec.presentNs, 200'000);
            log.add(rec);
        }
        log.close();
        const double wallS = double(prevPresent - t0) / 1e9;
        const FrameStats s = log.stats();

        char res[32];
        std::snprintf(res, sizeof res, "%ux%u", a.width, a.height);
        std::string gpuList, gpusJson = "[";
        for (size_t i = 0; i < n; ++i) {
            gpuList += (i ? ",gpu" : "gpu") + std::to_string(ord[i]);
            char buf[256];
            std::snprintf(buf, sizeof buf,
                          "%s{\"index\": %d, \"name\": \"SIMULATED gpu%d\", \"frames\": %llu, \"render_ms_median\": %.4f, "
                          "\"util_avg\": null, \"pcie_tx_avg_mbs\": null, \"pcie_rx_avg_mbs\": null, \"pci\": \"simulated\"}",
                          i ? ", " : "", ord[i], ord[i], (unsigned long long)perGpu[i], renderD[i].pct(50));
            gpusJson += buf;
        }
        gpusJson += "]";
        std::map<std::string, std::string> cfg{
            {"resolution", res}, {"scene", "raymarch-v1"}, {"mode", afr ? "afr" : "single"},
            {"gpu_list", gpuList}, {"split", splitName}, {"headroom", autoSplit ? std::to_string(a.headroom) : "null"},
            {"snap", autoSplit ? std::to_string(a.snap) : "null"},
            {"max_fps", std::to_string(a.maxFps)}, {"spin_us", std::to_string(a.spinUs)},
            {"submit_thread", a.submitThread ? "true" : "false"}, {"ramp_s", std::to_string(a.rampS)},
            {"transport", afr ? "simulated" : "none"}, {"pacer", pacerName(pacerMode)},
            {"tick_hz", pacerMode == PacerMode::Tick ? std::to_string(a.tickHz) : "null"},
            {"tick_phase", pacerMode == PacerMode::Tick ? (a.tickPhaseFirst ? "first" : "clock") : "null"},
            {"tick_div", pacerMode == PacerMode::Tick ? std::to_string(a.tickDiv) : "null"},
            {"unshown", std::to_string(a.unshown)}, {"latest_ready", "false"},
            {"fixed_start", a.fixedStart ? "true" : "false"},
            {"steps", std::to_string(steps)}, {"inflight", std::to_string(a.inflight)},
            {"frames", std::to_string(a.frames)}, {"warmup", std::to_string(a.warmup)},
            {"hash_every", std::to_string(a.hashEvery)}, {"present", "simulated"},
            {"trace_submit", a.traceSubmit ? "true" : "false"}, {"simulated", "true"}};
        std::string extra =
            "\"simulated\": true, \"simulation\": {\"tool\": \"o2g_simrun\", \"note\": \"" + std::string(kSimNote) +
            "\", \"ms_per_step\": [" + fmt("%.5f", sim.msPerStep[0]) + ", " + fmt("%.5f", sim.msPerStep[1]) +
            "], \"desktop_pct\": " + fmt("%.2f", sim.desktopPct) + ", \"jitter\": " + fmt("%.4f", sim.jitter) +
            ", \"copy_ms\": " + fmt("%.4f", copyMs) + ", \"late_us\": " + fmt("%.1f", sim.lateUs) +
            ", \"seed\": " + std::to_string(sim.seed) + ", \"realtime\": " + (sim.realtime ? "true" : "false") + "}";
        char more[2048];
        std::snprintf(more, sizeof more,
                      ", \"copy_ms_p50\": %.4f, \"copy_ms_p95\": %.4f, \"transport_copies\": %llu, "
                      "\"transport_ms_p50\": %.4f, \"transport_ms_p95\": %.4f, \"transport_slow\": 0, "
                      "\"hold_ms_p50\": %.4f, \"hold_ms_p95\": %.4f, \"hold_ms_max\": %.4f, "
                      "\"latency_ms_p50\": %.4f, \"latency_ms_p95\": %.4f, \"latency_ms_p99\": %.4f, "
                      "\"ready_latency_ms_p50\": %.4f, \"ready_latency_ms_p95\": %.4f, "
                      "\"wait_render_ms_p50\": %.4f, \"wait_render_ms_p99\": %.4f, "
                      "\"wait_copy_ms_p50\": %.4f, \"wait_copy_ms_p99\": %.4f, "
                      "\"sleep_late_ms_p50\": %.4f, \"sleep_late_ms_p99\": %.4f, \"sleep_late_ms_max\": %.4f, "
                      "\"split_final\": \"%s\", \"split_updates\": %llu, "
                      "\"cost_ms_gpu0\": %.4f, \"cost_ms_gpu1\": %.4f, "
                      "\"wall_s\": %.3f, \"ema_pacer_instances\": %llu, "
                      "\"dropped_frames\": 0, \"dropped_frames_counted\": 0",
                      copyD.pct(50), copyD.pct(95), (unsigned long long)copyD.count(), copyD.pct(50), copyD.pct(95),
                      holdD.pct(50), holdD.pct(95), holdD.pct(100), latD.pct(50), latD.pct(95), latD.pct(99),
                      readyLatD.pct(50), readyLatD.pct(95), waitRD.pct(50), waitRD.pct(99), waitCD.pct(50),
                      waitCD.pct(99), lateD.pct(50), lateD.pct(99), lateD.pct(100), split.sharesString().c_str(),
                      (unsigned long long)split.updates(), split.costNs(0) / 1e6, n > 1 ? split.costNs(1) / 1e6 : 0.0,
                      wallS, (unsigned long long)FramePacer::instancesCreated());
        extra += more;
        log.writeSummaryJson(a.out + "/summary.json", s, cfg, "SIMULATED (no GPU, no driver)", gpusJson, extra);

        std::printf("result: %s %s split %s  steps %u  %zu frames  avg %.2f fps (%.3f ms)  p50 %.3f  p95 %.3f  p99 %.3f ms  SIMULATED\n",
                    afr ? "afr" : "single", gpuList.c_str(), splitName.c_str(), steps, s.frames, s.avgFps,
                    s.avgFps > 0 ? 1000.0 / s.avgFps : 0.0, s.p50Ms, s.p95Ms, s.p99Ms);
        std::printf("        1%% low %.2f fps  0.1%% low %.2f fps  interval_cv %.4f  stutter %.4f  runts %zu\n",
                    s.fps1pctLow, s.fps0p1pctLow, s.intervalCv, s.stutterRatio, s.runts);
        for (size_t i = 0; i < n; ++i)
            std::printf("        gpu%d: %llu frames, render %.3f ms median\n", ord[i], (unsigned long long)perGpu[i],
                        renderD[i].pct(50));
        std::printf("        pacer hold p50 %.3f p95 %.3f max %.3f ms  hashed %llu  wall %.2f s (simulated)\n",
                    holdD.pct(50), holdD.pct(95), holdD.pct(100), (unsigned long long)hashed, wallS);
        std::printf("        latency submit->shown p50 %.3f p95 %.3f p99 %.3f ms (submit->ready p50 %.3f)\n",
                    latD.pct(50), latD.pct(95), latD.pct(99), readyLatD.pct(50));
        std::printf("        split %s (final shares %s, %llu changes), cost/frame gpu0 %.3f gpu1 %.3f ms\n",
                    splitName.c_str(), split.sharesString().c_str(), (unsigned long long)split.updates(),
                    split.costNs(0) / 1e6, n > 1 ? split.costNs(1) / 1e6 : 0.0);
        std::printf("        wrote %s/{frames.csv,frames-detail.csv,summary.json,SIMULATED}\n", a.out.c_str());
        if (trace) {
            const std::string tp = a.out + "/submit-trace.csv";
            trace->writeCsv(tp);
            std::printf("        submit trace: %zu calls (%llu dropped) -> %s (simulated)\n", trace->events().size(),
                        (unsigned long long)trace->dropped(), tp.c_str());
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "o2g_simrun: error: %s\n", e.what());
        return 1;
    }
}
