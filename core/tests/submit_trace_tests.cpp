// Open2GPU core: submit-path trace tests with a fake queue (CPU only). SPDX-License-Identifier: MIT
//
// The fake driver mirrors afrtest's submit path (render on GPU0 or GPU1 in a 2:3
// pattern; a GPU1 frame also goes through the link: slot wait, copy-out record
// and submit on GPU1, sync-fd export and import, copy-in record and submit on
// GPU0) on a fake clock. It stalls 2 ms at every 1,021st queue submission of a
// device (any queue: what the P1b logs suggest) and, separately, 1.5 ms at every
// 700th sync-fd export. The trace must name exactly those calls, frames,
// devices and submission numbers.
//
// Usage: o2g_submit_trace_tests [--csv PATH]   (PATH: keep the fake run's trace for the Python check)
#include "metrics/submit_trace.h"

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

using namespace o2g::core;

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                          \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(c)) {                                                       \
            ++g_fail;                                                     \
            std::printf("FAIL %s:%d  %s\n", __func__, __LINE__, #c);     \
        }                                                                 \
    } while (0)

static std::atomic<int64_t> g_now{1'000'000'000};
static std::atomic<uint64_t> g_clockCalls{0};
static int64_t fakeClock() {
    g_clockCalls.fetch_add(1, std::memory_order_relaxed);
    return g_now.load(std::memory_order_relaxed);
}
static void advance(int64_t ns) { g_now.fetch_add(ns, std::memory_order_relaxed); }

// ---------------------------------------------------------------- fake driver

constexpr uint64_t kStallEvery = 1021;
constexpr int64_t kStallNs = 2'000'000;
constexpr uint64_t kExportStallEvery = 700;
constexpr int64_t kExportStallNs = 1'500'000;

struct FakeDevice {
    uint64_t key, gfxQueue, xferQueue;
    uint64_t submits = 0;
};

using Truth = std::tuple<uint64_t, std::string, int, uint64_t>;  // frame, call, device index, device submission

struct FakeDriver {
    FakeDevice dev[2] = {{0x7f00'0000'1000ull, 0x7f00'0000'1100ull, 0x7f00'0000'1200ull},
                         {0x7f00'0000'2000ull, 0x7f00'0000'2100ull, 0x7f00'0000'2200ull}};
    uint64_t exports = 0;
    std::vector<Truth> stalls;  // what the fake driver did, for comparison with the trace

    void submit(uint64_t frame, SubmitCall call, int d, uint64_t queue) {
        SubmitTrace::Call t(call, dev[d].key, queue);
        const uint64_t n = ++dev[d].submits;
        if (n % kStallEvery == 0) {
            advance(kStallNs);
            stalls.emplace_back(frame, submitCallName(call), d, n);
        } else {
            advance(30'000);
        }
    }
    void step(SubmitCall call, int d, int64_t ns) {
        SubmitTrace::Call t(call, dev[d].key);
        advance(ns);
    }

    // One frame through the submit path, like afrtest's submitFrame (sync-fd link).
    void frame(uint64_t f, int g) {
        SubmitTrace::Context ctx(f, g);
        if (g == 0) step(SubmitCall::QueueLock, 0, 500);
        step(SubmitCall::CmdReset, g, 3'000);
        step(SubmitCall::CmdRecord, g, 15'000);
        submit(f, SubmitCall::QueueSubmit, g, dev[g].gfxQueue);
        if (g == 0) return;
        step(SubmitCall::LinkSlotWait, 1, 1'000);
        step(SubmitCall::LinkRecordSrc, 1, 8'000);
        submit(f, SubmitCall::LinkSubmitSrc, 1, dev[1].xferQueue);
        {
            SubmitTrace::Call t(SubmitCall::SemFdExport, dev[1].key);
            if (++exports % kExportStallEvery == 0) {
                advance(kExportStallNs);
                stalls.emplace_back(f, "semfd_export", 1, 0);
            } else {
                advance(4'000);
            }
        }
        step(SubmitCall::SemFdImport, 0, 4'000);
        step(SubmitCall::LinkRecordDst, 0, 8'000);
        submit(f, SubmitCall::LinkSubmitDst, 0, dev[0].xferQueue);
    }
};

static int gpuFor(uint64_t f) { return (f % 5 == 0 || f % 5 == 2) ? 0 : 1; }  // 2:3, evenly spread

// -------------------------------------------------------------------- tests

static void testOff() {
    SubmitTrace::setActive(nullptr);
    const uint64_t before = g_clockCalls.load();
    FakeDriver drv;
    for (uint64_t f = 0; f < 100; ++f) drv.frame(f, gpuFor(f));
    CHECK(g_clockCalls.load() == before);  // no trace: the probes never read the clock
    SubmitTrace t(16, fakeClock);           // made but not active: records nothing
    for (uint64_t f = 0; f < 100; ++f) drv.frame(f, gpuFor(f));
    CHECK(t.recorded() == 0 && t.dropped() == 0);
}

static void testFakeQueue(const char* csvPath) {
    const uint64_t frames = 5200;
    SubmitTrace trace(frames * 12, fakeClock);
    SubmitTrace::setActive(&trace);
    FakeDriver drv;
    for (uint64_t f = 0; f < frames; ++f) drv.frame(f, gpuFor(f));
    SubmitTrace::setActive(nullptr);

    const auto ev = trace.events();
    CHECK(trace.dropped() == 0);
    // 2 frames in 5 on GPU0 (4 events), 3 on GPU1 (10 events)
    CHECK(ev.size() == frames / 5 * (2 * 4 + 3 * 10));

    // Every slow call (> 1 ms) is one the fake driver stalled, and every stall is found.
    std::vector<Truth> found;
    for (const auto& e : ev)
        if (e.durNs > 1'000'000)
            found.emplace_back(e.frame, submitCallName(e.call), e.device,
                               isQueueSubmission(e.call) ? e.deviceSubmits : 0);
    CHECK(!drv.stalls.empty());
    CHECK(found == drv.stalls);
    size_t subStalls = 0, exportStalls = 0;
    for (const auto& s : drv.stalls) (std::get<1>(s) == "semfd_export" ? exportStalls : subStalls)++;
    std::printf("fake queue: %zu frames, %zu events, %zu submit stalls (every %llu submissions per device), "
                "%zu export stalls; all found, no others\n",
                size_t(frames), ev.size(), subStalls, (unsigned long long)kStallEvery, exportStalls);
    CHECK(subStalls >= 8 && exportStalls >= 4);

    // The submit stalls fall on whole multiples of 1,021 per device.
    for (const auto& s : drv.stalls)
        if (std::get<1>(s) != "semfd_export") CHECK(std::get<3>(s) % kStallEvery == 0);

    // Submission numbers: 1, 2, 3, ... per device and per queue, in event order; none on other calls.
    std::map<int, uint64_t> lastDev, lastQueue;
    bool contiguous = true, onlySubmits = true;
    for (const auto& e : ev) {
        if (!isQueueSubmission(e.call)) {
            onlySubmits &= e.deviceSubmits == 0 && e.queueSubmits == 0;
            continue;
        }
        contiguous &= e.deviceSubmits == ++lastDev[e.device] && e.queueSubmits == ++lastQueue[e.queue];
    }
    CHECK(contiguous && onlySubmits);
    CHECK(lastDev[0] == drv.dev[0].submits && lastDev[1] == drv.dev[1].submits);
    CHECK(lastQueue.size() == 4);  // two graphics and two transfer queues
    // Devices are numbered in order of first use: frame 0 is on GPU0.
    bool devMatches = true, ctx = true, durOk = true;
    for (const auto& e : ev) {
        if (e.call == SubmitCall::QueueSubmit || e.call == SubmitCall::CmdReset) devMatches &= e.device == e.gpu;
        ctx &= e.frame < frames && e.gpu == gpuFor(e.frame) && e.thread == 0;
        durOk &= e.durNs > 0;
    }
    CHECK(devMatches && ctx && durOk);

    if (csvPath) trace.writeCsv(csvPath);
}

static void testContextAndCsv() {
    SubmitTrace t(64, fakeClock);
    SubmitTrace::setActive(&t);
    { SubmitTrace::Call c(SubmitCall::LinkSubmitDst, 0x10, 0x11); advance(10); }  // no context: frame unknown
    {
        SubmitTrace::Context a(7, 1);
        {
            SubmitTrace::Context b(8, 0);
            SubmitTrace::Call c(SubmitCall::QueueSubmit, 0x20, 0x21);
            advance(20);
        }
        SubmitTrace::Call c(SubmitCall::CmdReset, 0x20);  // back to frame 7
        advance(5);
    }
    { SubmitTrace::Call c(SubmitCall::ReadbackSubmit, 0x20, 0x21); advance(1); }
    SubmitTrace::setActive(nullptr);
    const auto ev = t.events();
    CHECK(ev.size() == 4);
    if (ev.size() == 4) {
        CHECK(ev[0].frame == ~0ull && ev[0].gpu == -1 && ev[0].device == 0 && ev[0].deviceSubmits == 1);
        CHECK(ev[1].frame == 8 && ev[1].gpu == 0 && ev[1].device == 1 && ev[1].queue == 1 && ev[1].durNs == 20);
        CHECK(ev[2].frame == 7 && ev[2].gpu == 1 && ev[2].queue == -1 && ev[2].deviceSubmits == 0);
        CHECK(ev[3].frame == ~0ull && ev[3].deviceSubmits == 2 && ev[3].queueSubmits == 2);  // readback counts too
    }

    char tmpl[] = "/tmp/o2g-trace-XXXXXX";
    const std::string d = mkdtemp(tmpl) ? tmpl : "/tmp";
    const std::string p = d + "/submit-trace.csv";
    t.writeCsv(p);
    std::ifstream in(p);
    std::vector<std::string> lines;
    for (std::string l; std::getline(in, l);) lines.push_back(l);
    CHECK(lines.size() == 5);
    if (lines.size() == 5) {
        CHECK(lines[0] == "frame,gpu,thread,call,device,queue,device_submits,queue_submits,start_ns,dur_ns");
        CHECK(lines[1].rfind(",,0,link_submit_dst,0,0,1,1,", 0) == 0);
        CHECK(lines[3].rfind("7,1,0,cmd_reset,1,,,,", 0) == 0);
    }
    std::remove(p.c_str());
    rmdir(d.c_str());
    bool threw = false;
    try {
        t.writeCsv("/nonexistent-dir-o2g/submit-trace.csv");
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
}

static void testCapacityAndKeys() {
    SubmitTrace t(100, fakeClock);
    SubmitTrace::setActive(&t);
    for (int i = 0; i < 150; ++i) {
        SubmitTrace::Call c(SubmitCall::QueueSubmit, 0x99, 0x98);
        advance(1);
    }
    for (uint64_t k = 1; k <= 20; ++k) t.record(SubmitCall::CmdReset, 0, 1, 0x1000 + k, 0);
    SubmitTrace::setActive(nullptr);
    CHECK(t.recorded() == 100 && t.dropped() == 70);
    const auto ev = t.events();
    CHECK(!ev.empty() && ev.back().deviceSubmits == 100);
    // Dropped submissions still count: one more is number 151.
    t.record(SubmitCall::QueueSubmit, 0, 1, 0x99, 0x98);
    CHECK(t.dropped() == 71);
    SubmitTrace t2(4, fakeClock);
    for (uint64_t k = 1; k <= 20; ++k) t2.record(SubmitCall::CmdReset, 0, 1, k, 0);
    const auto e2 = t2.events();
    CHECK(e2.size() == 4 && e2[3].device == 3);
    SubmitTrace t3(32, fakeClock);
    for (uint64_t k = 1; k <= 20; ++k) t3.record(SubmitCall::CmdReset, 0, 1, k, 0);
    CHECK(t3.events().back().device == int16_t(SubmitTrace::kMaxKeys - 1));  // past 16 keys: the last index
}

static void testThreads() {
    const int kThreads = 4, kCalls = 20000;
    SubmitTrace t(size_t(kThreads) * kCalls);  // real clock
    SubmitTrace::setActive(&t);
    std::vector<std::thread> th;
    for (int i = 0; i < kThreads; ++i)
        th.emplace_back([i] {
            for (int k = 0; k < kCalls; ++k) {
                SubmitTrace::Context c(uint64_t(i) * 1'000'000 + uint64_t(k), i);
                SubmitTrace::Call s(SubmitCall::QueueSubmit, 0x5000, 0x5100 + uint64_t(i));
            }
        });
    for (auto& x : th) x.join();
    SubmitTrace::setActive(nullptr);
    const auto ev = t.events();
    CHECK(ev.size() == size_t(kThreads) * kCalls && t.dropped() == 0);
    std::map<uint16_t, int> gpuOfThread;
    bool consistent = true, contiguous = true;
    uint64_t lastDev = 0;
    std::map<int16_t, uint64_t> lastQ;
    for (const auto& e : ev) {
        auto it = gpuOfThread.emplace(e.thread, e.gpu).first;
        consistent &= it->second == e.gpu && e.frame / 1'000'000 == uint64_t(e.gpu) && e.durNs >= 0;
        contiguous &= e.deviceSubmits == ++lastDev && e.queueSubmits == ++lastQ[e.queue];
    }
    CHECK(consistent && contiguous && gpuOfThread.size() == size_t(kThreads));
}

static void testDestructorDeactivates() {
    {
        SubmitTrace t(4, fakeClock);
        SubmitTrace::setActive(&t);
        CHECK(SubmitTrace::active() == &t);
    }
    CHECK(SubmitTrace::active() == nullptr);
    SubmitTrace keep(4, fakeClock);
    SubmitTrace::setActive(&keep);
    { SubmitTrace other(4, fakeClock); }  // another trace going away leaves the active one alone
    CHECK(SubmitTrace::active() == &keep);
    SubmitTrace::setActive(nullptr);
}

int main(int argc, char** argv) {
    const char* csv = nullptr;
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--csv") == 0) csv = argv[i + 1];
    testOff();
    testFakeQueue(csv);
    testContextAndCsv();
    testCapacityAndKeys();
    testThreads();
    testDestructorDeactivates();
    std::printf("submit trace: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
