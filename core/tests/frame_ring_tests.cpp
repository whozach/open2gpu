// Open2GPU core: live frame ring tests (CPU only; Linux and, cross-built, Windows).
// Restarts are tested both ways: a new file renamed over the path (Linux
// default) and re-initialised in place (the Windows way). SPDX-License-Identifier: MIT
#include "metrics/frame_log.h"
#include "metrics/frame_ring.h"
#include "platform/clock.h"
#include "platform/file_map.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <utility>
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

namespace fs = std::filesystem;
static std::string dir() {
    static std::string d;
    if (d.empty()) {
        std::mt19937_64 rng(uint64_t(o2g::core::platform::wallClockNs()) ^ o2g::core::platform::processId());
        const fs::path p = fs::temp_directory_path() / ("o2g-ring-" + std::to_string(rng() % 1000000000));
        fs::create_directories(p);
        d = p.string();
    }
    return d;
}
static const char* modeName(RingRestart m) { return m == RingRestart::InPlace ? "in place" : "rename"; }

// A record whose fields all follow from its frame number: a reader can tell a torn one.
static FeedRecord rec(uint64_t f) {
    FeedRecord r;
    r.frame = f;
    r.presentNs = int64_t(f) * 7'000'003 + 11;
    r.gpu = int32_t(f % 2);
    r.presentCallNs = r.presentNs - 5;
    r.gpuDoneNs = r.presentNs - 9;
    r.copyNs = r.gpu ? int64_t(2'500'000 + f % 1000) : 0;
    r.fields = FeedRecord::kPresentCall | FeedRecord::kGpuDone | (r.gpu ? FeedRecord::kCopy : 0u);
    return r;
}
static bool consistent(const FeedRecord& r) {
    const FeedRecord w = rec(r.frame);
    return r.presentNs == w.presentNs && r.gpu == w.gpu && r.presentCallNs == w.presentCallNs &&
           r.gpuDoneNs == w.gpuDoneNs && r.copyNs == w.copyNs && r.fields == w.fields;
}

static void testBasic() {
    const std::string p = dir() + "/basic.ring";
    FrameRingWriter w;
    w.open(p, 16);
    for (uint64_t f = 0; f < 10; ++f) w.publish(rec(f));
    FrameRingReader r;
    CHECK(r.open(p) == FrameRingReader::State::Ok);
    std::vector<FeedRecord> got;
    CHECK(r.poll(got) == 10);
    bool ok = got.size() == 10;
    for (size_t i = 0; ok && i < got.size(); ++i) ok = got[i].frame == i && consistent(got[i]);
    CHECK(ok);
    CHECK(r.poll(got) == 0 && r.lost() == 0);
    w.publish(rec(10));
    CHECK(r.poll(got) == 1 && got.back().frame == 10);
    std::printf("ring basic: 11 records in order, all fields intact\n");
}

static void testWrapAndSlowReader() {
    const std::string p = dir() + "/wrap.ring";
    FrameRingWriter w;
    w.open(p, 8);
    FrameRingReader r;
    CHECK(r.open(p) == FrameRingReader::State::Ok);
    for (uint64_t f = 0; f < 20; ++f) w.publish(rec(f));
    std::vector<FeedRecord> got;
    CHECK(r.poll(got) == 8);  // only the last 8 are still there
    CHECK(got.front().frame == 12 && got.back().frame == 19 && r.lost() == 12);
    // slow reader: takes 2 per poll while the writer adds 5 per round
    uint64_t written = 20, read = got.size();
    for (int round = 0; round < 50; ++round) {
        for (int k = 0; k < 5; ++k) w.publish(rec(written++));
        std::vector<FeedRecord> g;
        read += r.poll(g, 2);
        for (auto& x : g) CHECK(consistent(x));
    }
    std::vector<FeedRecord> rest;
    read += r.poll(rest);
    CHECK(read + r.lost() == written);
    CHECK(!rest.empty() && rest.back().frame == written - 1);
    // a reader opening late starts at the oldest record still in the ring
    FrameRingReader late;
    late.open(p);
    std::vector<FeedRecord> g2;
    CHECK(late.poll(g2) == 8 && g2.front().frame == written - 8);
    std::printf("ring wrap / slow reader: %llu written, %llu read, %llu lost (read + lost = written)\n",
                (unsigned long long)written, (unsigned long long)read, (unsigned long long)r.lost());
}

static void testTorn() {
    const std::string p = dir() + "/torn.ring";
    // Reader side: the writer laps the slot while the reader is copying it.
    {
        FrameRingWriter w;
        w.open(p, 4);
        for (uint64_t f = 0; f < 4; ++f) w.publish(rec(f));
        FrameRingReader r;
        r.open(p);
        uint64_t f = 4;
        bool once = false;
        r.testBetweenReads = [&] {
            if (!once) {
                once = true;
                w.publish(rec(f++));  // reuses slot 0 while record 0 is being read
            }
        };
        std::vector<FeedRecord> got;
        r.poll(got);
        bool none0 = true, ok = true;
        for (auto& x : got) {
            none0 = none0 && x.frame != 0;
            ok = ok && consistent(x);
        }
        CHECK(none0 && ok && r.lost() >= 1);
        std::printf("ring torn (lapped while reading): record 0 dropped, %zu returned intact, lost %llu\n",
                    got.size(), (unsigned long long)r.lost());
    }
    // Writer side: a slot caught half-written (seq odd) is never returned.
    {
        FrameRingWriter w;
        w.open(p, 4);
        for (uint64_t f = 0; f < 4; ++f) w.publish(rec(f));
        FrameRingReader r;
        r.open(p);
        std::vector<FeedRecord> got;
        w.testMidWrite = [&] { r.poll(got); };  // record 4 is going into slot 0 right now
        w.publish(rec(4));
        w.testMidWrite = nullptr;
        bool has0 = false;
        for (auto& x : got) has0 = has0 || x.frame == 0;
        CHECK(!has0 && got.size() == 3 && r.lost() == 1);
        r.poll(got);
        CHECK(got.back().frame == 4 && consistent(got.back()));
        std::printf("ring torn (half-written slot): skipped and counted, next record read intact\n");
    }
}

static void testRestart(RingRestart mode) {
    const std::string p = dir() + "/restart-" + (mode == RingRestart::InPlace ? "inplace" : "rename") + ".ring";
    FrameRingReader r;
    CHECK(r.open(p) == FrameRingReader::State::Missing);  // no writer yet
    std::vector<FeedRecord> got;
    CHECK(r.poll(got) == 0);
    {
        FrameRingWriter a;
        a.open(p, 32, mode);
        for (uint64_t f = 0; f < 5; ++f) a.publish(rec(f));
        CHECK(r.poll(got) == 5 && r.restarts() == 0);  // the file appeared: picked up, not a restart
    }  // writer A ends (its file stays)
    FrameRingWriter b;
    b.open(p, 16, mode);  // new run with fewer slots (in place: the file keeps its size)
    for (uint64_t f = 100; f < 103; ++f) b.publish(rec(f));
    got.clear();
    CHECK(r.poll(got) == 3 && r.restarts() == 1);
    CHECK(got.size() == 3 && got[0].frame == 100 && got[2].frame == 102 && consistent(got[1]));
    // a third run with more slots than the file holds: it grows while the reader has it mapped
    FrameRingWriter c;
    c.open(p, 64, mode);
    for (uint64_t f = 200; f < 260; ++f) c.publish(rec(f));
    got.clear();
    CHECK(r.poll(got) == 60 && r.restarts() == 2 && r.lost() == 0);
    CHECK(got.front().frame == 200 && got.back().frame == 259 && consistent(got[30]));
    // no temporary files left behind
    int leftovers = 0;
    for (const auto& e : fs::directory_iterator(dir())) leftovers += e.path().filename().string().find(".new.") != std::string::npos;
    CHECK(leftovers == 0);
    std::printf("ring writer restart (%s): reader follows 32 -> 16 -> 64 slots, restarts 2, no lost, no temp files\n",
                modeName(mode));
}

// In place: while the header is being set up (magic 0) a reader takes nothing
// and counts nothing; a new generation is a restart; a batch read across the
// change is dropped, not mixed.
static void testInPlaceHeader() {
    const std::string p = dir() + "/header.ring";
    FrameRingWriter w;
    w.open(p, 8, RingRestart::InPlace);
    for (uint64_t f = 0; f < 4; ++f) w.publish(rec(f));
    FrameRingReader r;
    CHECK(r.open(p) == FrameRingReader::State::Ok);
    o2g::core::platform::Mapping m = o2g::core::platform::mapReadWrite(p, 64 + 8 * 64, false);
    uint64_t* h = reinterpret_cast<uint64_t*>(m.base);
    const uint64_t magic = __atomic_load_n(&h[0], __ATOMIC_SEQ_CST);
    __atomic_store_n(&h[0], uint64_t(0), __ATOMIC_SEQ_CST);  // "being set up"
    std::vector<FeedRecord> got;
    CHECK(r.poll(got) == 0 && r.lost() == 0 && r.restarts() == 0 && r.next() == 0);
    FrameRingReader late;
    CHECK(late.open(p) == FrameRingReader::State::Invalid);  // a reader arriving now waits too
    __atomic_store_n(&h[0], magic, __ATOMIC_SEQ_CST);
    CHECK(r.poll(got) == 4 && got.back().frame == 3 && r.restarts() == 0);
    std::vector<FeedRecord> g2;
    CHECK(late.poll(g2) == 4 && late.restarts() == 0);  // picked up once complete: not a restart
    // the generation changes while a batch is being read: the batch is dropped
    for (uint64_t f = 4; f < 8; ++f) w.publish(rec(f));
    bool once = false;
    r.testBetweenReads = [&] {
        if (!once) {
            once = true;
            __atomic_store_n(&h[3], __atomic_load_n(&h[3], __ATOMIC_SEQ_CST) + 1, __ATOMIC_SEQ_CST);
        }
    };
    got.clear();
    CHECK(r.poll(got) == 0 && got.empty());
    r.testBetweenReads = nullptr;
    CHECK(r.poll(got) == 8 && r.restarts() == 1 && got.front().frame == 0);  // followed as a new run from record 0
    o2g::core::platform::unmap(m);
    std::printf("ring in place: header being set up -> nothing read or counted; generation change mid-batch -> "
                "batch dropped, then a restart\n");
}

// A writer restarting over and over while a reader polls: every record
// returned is intact, frames only go forward (each run starts above the last).
static void testRestartStress(RingRestart mode, int runs, int perRun) {
    const std::string p = dir() + "/stress-" + (mode == RingRestart::InPlace ? "inplace" : "rename") + ".ring";
    FrameRingWriter w;
    w.open(p, 64, mode);
    FrameRingReader r;
    r.open(p);
    std::atomic<bool> done{false};
    uint64_t read = 0, bad = 0, order = 0;
    std::thread reader([&] {
        uint64_t last = 0;
        bool any = false;
        std::vector<FeedRecord> got;
        for (;;) {
            const bool fin = done.load();
            got.clear();
            r.poll(got);
            for (auto& x : got) {
                bad += !consistent(x);
                order += any && x.frame <= last;
                last = x.frame;
                any = true;
            }
            read += got.size();
            if (fin) break;
        }
    });
    uint64_t written = 0;
    for (int run = 0; run < runs; ++run) {
        if (run) w.open(p, run % 3 == 0 ? 32 : 64, mode);
        for (int k = 0; k < perRun; ++k, ++written) w.publish(rec(uint64_t(run) * 1'000'000 + uint64_t(k)));
    }
    done = true;
    reader.join();
    CHECK(bad == 0 && order == 0 && read > 0 && read <= written && r.restarts() >= 1);
    std::printf("ring restart stress (%s): %d runs x %d records, reader got %llu intact, restarts seen %llu, "
                "torn returned %llu, out of order %llu\n", modeName(mode), runs, perRun, (unsigned long long)read,
                (unsigned long long)r.restarts(), (unsigned long long)bad, (unsigned long long)order);
}

static void writeBytes(const std::string& p, const std::vector<uint8_t>& b) {
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
}

static void testInvalid() {
    const std::string p = dir() + "/bad.ring";
    FrameRingReader r;
    writeBytes(p, {});
    CHECK(r.open(p) == FrameRingReader::State::Invalid);  // empty
    std::mt19937 rng(7);
    std::vector<uint8_t> junk(4096);
    for (auto& c : junk) c = uint8_t(rng());
    writeBytes(p, junk);
    CHECK(r.open(p) == FrameRingReader::State::Invalid);  // random bytes
    writeBytes(p, std::vector<uint8_t>(64, 0));
    CHECK(r.open(p) == FrameRingReader::State::Invalid);  // zero header
    // a valid header that claims more slots than the file holds
    std::vector<uint8_t> hdr(64 + 64 * 4, 0);
    const uint64_t words[3] = {feed::kMagic, uint64_t(feed::kVersion) | (uint64_t(feed::kRecordSize) << 32), 4096};
    std::memcpy(hdr.data(), words, sizeof words);
    writeBytes(p, hdr);
    CHECK(r.open(p) == FrameRingReader::State::Invalid);
    // wrong version, wrong record size, absurd slot count
    for (auto [ver, slots] : {std::pair<uint64_t, uint64_t>{2 | (uint64_t(64) << 32), 4},
                              {1 | (uint64_t(32) << 32), 4},
                              {1 | (uint64_t(64) << 32), 0},
                              {1 | (uint64_t(64) << 32), ~0ull}}) {
        const uint64_t w2[3] = {feed::kMagic, ver, slots};
        std::memcpy(hdr.data(), w2, sizeof w2);
        writeBytes(p, hdr);
        CHECK(r.open(p) == FrameRingReader::State::Invalid);
    }
    // the right header again: valid
    const uint64_t ok[3] = {feed::kMagic, uint64_t(feed::kVersion) | (uint64_t(feed::kRecordSize) << 32), 4};
    std::memcpy(hdr.data(), ok, sizeof ok);
    writeBytes(p, hdr);
    CHECK(r.open(p) == FrameRingReader::State::Ok);
    std::vector<FeedRecord> got;
    CHECK(r.poll(got) == 0);
    // writer refuses absurd sizes
    FrameRingWriter w;
    bool threw0 = false, threwBig = false;
    try { w.open(dir() + "/x.ring", 0); } catch (const std::exception&) { threw0 = true; }
    try { w.open(dir() + "/x.ring", feed::kMaxSlots + 1); } catch (const std::exception&) { threwBig = true; }
    CHECK(threw0 && threwBig);
    std::printf("ring invalid files: empty, random, zero, short, wrong version / record size / slots -> Invalid\n");
}

static void testThreads(uint64_t n) {
    const std::string p = dir() + "/threads.ring";
    FrameRingWriter w;
    w.open(p, 64);
    FrameRingReader r;
    r.open(p);
    std::atomic<bool> done{false};
    uint64_t read = 0, bad = 0, order = 0;
    std::thread reader([&] {
        uint64_t last = 0;
        bool any = false;
        std::vector<FeedRecord> got;
        for (;;) {
            const bool fin = done.load();
            got.clear();
            r.poll(got);
            for (auto& x : got) {
                bad += !consistent(x);
                order += any && x.frame <= last;
                last = x.frame;
                any = true;
            }
            read += got.size();
            if (fin) break;
        }
    });
    for (uint64_t f = 0; f < n; ++f) w.publish(rec(f));
    done = true;
    reader.join();
    CHECK(bad == 0 && order == 0);
    CHECK(read + r.lost() == n);
    CHECK(read > 0);
    std::printf("ring threads: writer %llu records into 64 slots, reader got %llu intact, lost %llu, torn returned %llu, "
                "out of order %llu\n", (unsigned long long)n, (unsigned long long)read, (unsigned long long)r.lost(),
                (unsigned long long)bad, (unsigned long long)order);
}

static void testFrameLogFeed() {
    const std::string p = dir() + "/log.ring";
    FrameLog log;
    log.open(dir() + "/log.csv", "", 2);
    log.openFeed(p, 16);
    for (uint64_t f = 0; f < 6; ++f) {
        FrameRecord fr;
        fr.frame = f;
        fr.presentNs = int64_t(f + 1) * 7'000'000;
        fr.gpu = int(f % 2);
        fr.copyNs = fr.gpu ? 2'600'000 : 0;
        log.add(fr);
    }
    FrameRingReader r;
    r.open(p);
    std::vector<FeedRecord> got;
    CHECK(r.poll(got) == 6);  // warmup frames too: the feed is live, the CSV counts
    CHECK(got[1].copyNs == 2'600'000 && (got[1].fields & FeedRecord::kCopy) && !(got[0].fields & FeedRecord::kCopy));
    CHECK(log.fedRecords() == 6);
    log.close();
    std::printf("frame log -> ring: 6 records with copy time on GPU1 frames\n");
}

int main(int argc, char** argv) {
    const uint64_t n = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 300000;
    testBasic();
    testWrapAndSlowReader();
    testTorn();
    testRestart(RingRestart::Rename);
    testRestart(RingRestart::InPlace);
    testInPlaceHeader();
    testInvalid();
    testThreads(n);
    testRestartStress(RingRestart::Rename, 100, 3000);
    testRestartStress(RingRestart::InPlace, 100, 3000);
    testFrameLogFeed();
    std::error_code ec;
    fs::remove_all(dir(), ec);
    std::printf("frame ring: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
