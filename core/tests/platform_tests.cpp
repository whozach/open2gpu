// Open2GPU core: platform layer tests (CPU only): the wait algorithm on a fake
// clock, counter conversions, the real clock and timer, file mappings, host
// memory for GPU imports.
// SPDX-License-Identifier: MIT
#include "platform/clock.h"
#include "platform/file_map.h"
#include "platform/host_memory.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

using namespace o2g::core;
namespace fs = std::filesystem;

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                          \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(c)) {                                                       \
            ++g_fail;                                                     \
            std::printf("FAIL %s:%d  %s\n", __func__, __LINE__, #c);     \
        }                                                                 \
    } while (0)

// A clock that moves only when read (by 'step') or slept on. Its timer wakes
// 'timerError' ns off the asked time (late > 0, early < 0), like a coarse or
// early-firing system timer.
struct FakeClock final : platform::WaitClock {
    int64_t t = 0, step = 50, timerError = 0;
    int sleeps = 0, reads = 0;
    int64_t lastSleepTarget = -1;
    int64_t now() override {
        ++reads;
        return t += step;
    }
    void sleepUntil(int64_t ns) override {
        ++sleeps;
        lastSleepTarget = ns;
        const int64_t wake = ns + timerError;
        if (wake > t) t = wake;
    }
};

static void testWaitFakeClock() {
    struct Case {
        const char* name;
        int64_t start, deadline, spin, timerError;
        int sleeps;          // expected timer sleeps
        int64_t lateMax;     // expected lateness bound
    };
    const Case cases[] = {
        {"exact timer, no spin", 0, 6'000'000, 0, 0, 1, 50},
        {"timer 1.2 ms late, no spin (coarse timer)", 0, 6'000'000, 0, 1'200'000, 1, 1'200'050},
        {"timer 300 us early, no spin (spin covers it)", 0, 6'000'000, 0, -300'000, 1, 50},
        {"spin 500 us, timer 200 us late", 0, 6'000'000, 500'000, 200'000, 1, 50},
        {"spin 500 us, timer 700 us late", 0, 6'000'000, 500'000, 700'000, 1, 200'050},
        {"deadline inside the spin window: no sleep", 0, 300'000, 500'000, 0, 0, 50},
        {"deadline already passed: no sleep", 9'000'000, 6'000'000, 0, 0, 0, 3'000'050},
        {"negative spin treated as 0", 0, 6'000'000, -5, 0, 1, 50},
    };
    for (const Case& c : cases) {
        FakeClock k;
        k.t = c.start;
        k.timerError = c.timerError;
        const int64_t late = platform::waitUntil(k, c.deadline, c.spin);
        const bool notEarly = k.t >= c.deadline && late == k.t - c.deadline && late >= 0;
        const bool target = c.sleeps == 0 || k.lastSleepTarget == c.deadline - (c.spin > 0 ? c.spin : 0);
        CHECK(notEarly);
        CHECK(k.sleeps == c.sleeps);
        CHECK(target);
        CHECK(late <= c.lateMax && late >= c.lateMax - 50);
        std::printf("fake clock: %-46s late %7lld ns, sleeps %d, clock reads %d\n", c.name, (long long)late,
                    k.sleeps, k.reads);
    }
    // A grid of 1000 deadlines (165 Hz) with a randomly late or early timer:
    // never before a deadline, and with 1 ms spin never more than one clock step late.
    std::mt19937 rng(11);
    std::uniform_int_distribution<int64_t> err(-400'000, 900'000);
    FakeClock k;
    int early = 0, overStep = 0;
    for (int i = 1; i <= 1000; ++i) {
        k.timerError = err(rng);
        const int64_t d = int64_t(i) * 6'060'606;
        const int64_t late = platform::waitUntil(k, d, 1'000'000);
        early += k.t < d;
        overStep += late > k.step;
    }
    CHECK(early == 0 && overStep == 0);
    std::printf("fake clock: 1000 deadlines at 165 Hz, timer -0.4..+0.9 ms off, spin 1 ms: early %d, late > 1 step %d\n",
                early, overStep);
}

static void testConversions() {
    CHECK(platform::ticksToNs(0, 10'000'000) == 0);
    CHECK(platform::ticksToNs(10'000'000, 10'000'000) == 1'000'000'000);
    CHECK(platform::ticksToNs(1, 10'000'000) == 100);
    CHECK(platform::ticksToNs(3, 3) == 1'000'000'000);
    CHECK(platform::ticksToNs(1, 3) == 333'333'333);
    CHECK(platform::ticksToNs(12345, 0) == 0);
    // Large counts (years of uptime) at common counter rates: exact against 128-bit math, no overflow.
    bool exact = true;
    for (uint64_t f : {10'000'000ull, 24'000'000ull, 3'579'545ull, 1'000'000'000ull, 3'000'000'000ull})
        for (uint64_t t : {uint64_t(1) << 40, uint64_t(1) << 52, (uint64_t(1) << 62) - 7}) {
            if (t / f > uint64_t(9'000'000'000)) continue;  // result beyond int64 ns
            const unsigned __int128 want = (unsigned __int128)t * 1'000'000'000u / f;
            exact = exact && platform::ticksToNs(t, f) == int64_t(want);
        }
    CHECK(exact);
    // Windows waitable timer due times: negative 100 ns units, rounded so the timer never fires early.
    CHECK(platform::relativeDue100ns(1000, 1000) == 0);
    CHECK(platform::relativeDue100ns(500, 1000) == 0);
    CHECK(platform::relativeDue100ns(1001, 1000) == -1);
    CHECK(platform::relativeDue100ns(1100, 1000) == -1);
    CHECK(platform::relativeDue100ns(1101, 1000) == -2);
    CHECK(platform::relativeDue100ns(6'000'000, 0) == -60'000);
    std::printf("conversions: counter ticks -> ns exact up to 2^62 ticks; timer due times never early\n");
}

static void testRealClock() {
    // Monotonic: 200k reads never go back.
    int64_t prev = monotonicNs(), back = 0;
    for (int i = 0; i < 200000; ++i) {
        const int64_t n = monotonicNs();
        back += n < prev;
        prev = n;
    }
    CHECK(back == 0);
#ifdef _WIN32
    // The calibrated-timestamp host domain (raw QPC) converts to the same clock.
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    const int64_t viaRaw = platform::hostTimestampToNs(uint64_t(q.QuadPart));
    const int64_t direct = monotonicNs();
    CHECK(direct >= viaRaw && direct - viaRaw < 50'000'000);
#else
    CHECK(platform::hostTimestampToNs(123456789) == 123456789);  // CLOCK_MONOTONIC ns as is
#endif
    CHECK(platform::processId() != 0);
    CHECK(platform::wallClockNs() > int64_t(1'600'000'000) * 1'000'000'000);  // after 2020
    // The real timer: 20 waits of 2 ms; never early; generous bound for loaded CI machines.
    int early = 0;
    int64_t worst = 0;
    for (int i = 0; i < 20; ++i) {
        const int64_t d = monotonicNs() + 2'000'000;
        const int64_t late = platform::waitUntil(platform::systemClock(), d, 0);
        early += monotonicNs() < d || late < 0;
        worst = late > worst ? late : worst;
    }
    CHECK(early == 0 && worst < 1'000'000'000);
    std::printf("real clock: monotonic over 200k reads, 20 waits of 2 ms never early, worst late %.3f ms (%s)\n",
                double(worst) / 1e6, platform::sleepMethod());
}

static void testFileMap(const fs::path& dir) {
    const std::string p = (dir / "map.bin").string();
    platform::FileId id0{}, id1{};
    CHECK(!platform::fileId(p, &id0));
    // read-write: created, sized, shared
    platform::Mapping w = platform::mapReadWrite(p, 4096, true);
    CHECK(w.base && w.size == 4096 && fs::file_size(p) == 4096);
    std::memcpy(w.base, "O2G-PLATFORM", 12);
    CHECK(platform::fileId(p, &id0));
    // read-only view of the same file sees the bytes; the callback got the head and the size
    platform::Mapping r;
    size_t sawN = 0;
    uint64_t sawSize = 0;
    const auto st = platform::mapReadOnly(p, 16, [&](const uint8_t* h, size_t n, uint64_t sz) -> size_t {
        sawN = n;
        sawSize = sz;
        return std::memcmp(h, "O2G-PLATFORM", 12) == 0 ? 4096 : 0;
    }, &r, &id1);
    CHECK(st == platform::MapStatus::Ok && sawN == 16 && sawSize == 4096 && id1 == id0);
    w.base[100] = 42;
    CHECK(r.base && r.base[100] == 42);  // one file, two views
    // growing while the other view is mapped is fine; it never shrinks
    platform::Mapping w2 = platform::mapReadWrite(p, 8192, false);
    CHECK(fs::file_size(p) == 8192 && w2.base[100] == 42);
    platform::unmap(w2);
    platform::Mapping w3 = platform::mapReadWrite(p, 1024, false);
    CHECK(fs::file_size(p) == 8192);
    platform::unmap(w3);
    // invalid and missing
    platform::Mapping x;
    CHECK(platform::mapReadOnly(p, 16, [](const uint8_t*, size_t, uint64_t) -> size_t { return 0; }, &x, nullptr) ==
          platform::MapStatus::Invalid);
    CHECK(platform::mapReadOnly(p, 16, [](const uint8_t*, size_t, uint64_t) -> size_t { return 1 << 20; }, &x,
                                nullptr) == platform::MapStatus::Invalid);  // more than the file holds
    CHECK(platform::mapReadOnly((dir / "none.bin").string(), 16,
                                [](const uint8_t*, size_t, uint64_t) -> size_t { return 1; }, &x,
                                nullptr) == platform::MapStatus::Missing);
    CHECK(platform::mapReadOnly(dir.string(), 16, [](const uint8_t*, size_t, uint64_t) -> size_t { return 1; }, &x,
                                nullptr) != platform::MapStatus::Ok);  // a directory
    platform::unmap(r);
    platform::unmap(w);
    CHECK(w.base == nullptr && r.base == nullptr);
    // replace: a new file takes the path, with a new identity
    const std::string q = (dir / "map.new").string();
    { std::ofstream(q) << "new"; }
    std::string err;
    CHECK(platform::replaceFile(q, p, &err));
    platform::FileId id2{};
    CHECK(platform::fileId(p, &id2) && id2 != id0 && fs::file_size(p) == 3 && !fs::exists(q));
    CHECK(!platform::replaceFile((dir / "nothing").string(), p, &err) && !err.empty());
    platform::removeFile(p);
    CHECK(!fs::exists(p));
    bool threw = false;
    try { platform::mapReadWrite((dir / "no-dir" / "x.bin").string(), 64, true); } catch (const std::runtime_error&) { threw = true; }
    CHECK(threw);
    std::printf("file map: create, share between views, grow while mapped, never shrink, replace, refuse invalid\n");
}

static void testHostMemory() {
    const size_t page = platform::pageSize();
    CHECK(page >= 4096 && (page & (page - 1)) == 0);
    const size_t align = platform::allocationAlignment();
    CHECK(align >= page && align % page == 0);
    std::string err;
    platform::HostMemory none = platform::allocHostMemory(0, false, &err);
    CHECK(!none && none.bytes == 0);
    platform::freeHostMemory(none);  // safe on an empty block
    // rounded up to whole pages, aligned, zeroed, writable to the last byte
    for (size_t want : {size_t(1), page - 1, page, 3 * page + 5, size_t(3) * 1440 * 2560 * 4}) {
        platform::HostMemory m = platform::allocHostMemory(want, false, &err);
        CHECK(m && m.bytes >= want && m.bytes % page == 0 && m.bytes - want < page && !m.locked);
        if (!m) continue;
        CHECK(reinterpret_cast<uintptr_t>(m.base) % align == 0);
        auto* b = static_cast<unsigned char*>(m.base);
        size_t nonzero = 0;
        for (size_t i = 0; i < m.bytes; i += 997) nonzero += b[i] != 0;
        CHECK(nonzero == 0 && b[m.bytes - 1] == 0);
        std::memset(b, 0xA5, m.bytes);
        CHECK(b[0] == 0xA5 && b[m.bytes - 1] == 0xA5);
        platform::freeHostMemory(m);
        CHECK(!m && m.bytes == 0);
    }
    // a lock either holds or says why; the memory is usable either way
    platform::HostMemory l = platform::allocHostMemory(64 * 1024, true, &err);
    CHECK(l && (l.locked || !err.empty()));
    const bool held = l.locked;
    if (l) {
        static_cast<unsigned char*>(l.base)[l.bytes - 1] = 1;
        platform::freeHostMemory(l);
    }
    std::printf("host memory: page %zu, alignment %zu, 64 KiB lock %s\n", page, align,
                held ? "held" : ("not held (" + err + ")").c_str());
    // many blocks at once, freed in another order
    std::vector<platform::HostMemory> v;
    for (int i = 0; i < 16; ++i) v.push_back(platform::allocHostMemory(size_t(i + 1) * page));
    for (size_t i = 0; i < v.size(); ++i) CHECK(v[i] && v[i].bytes == (i + 1) * page);
    for (size_t i = 0; i < v.size(); i += 2) platform::freeHostMemory(v[i]);
    for (size_t i = 1; i < v.size(); i += 2) platform::freeHostMemory(v[i]);
    size_t left = 0;
    for (auto& m : v) left += m.base != nullptr;
    CHECK(left == 0);
}

int main() {
    testWaitFakeClock();
    testHostMemory();
    testConversions();
    testRealClock();
    std::mt19937_64 rng(uint64_t(platform::wallClockNs()) ^ platform::processId());
    const fs::path dir = fs::temp_directory_path() / ("o2g-platform-" + std::to_string(rng() % 1000000000));
    fs::create_directories(dir);
    try {
        testFileMap(dir);
    } catch (const std::exception& e) {
        ++g_fail;
        std::printf("FAIL file map: %s\n", e.what());
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("platform: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
