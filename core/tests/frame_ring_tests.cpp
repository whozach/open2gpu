// Open2GPU core: live frame ring tests (CPU only). SPDX-License-Identifier: MIT
#include "metrics/frame_log.h"
#include "metrics/frame_ring.h"

#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <thread>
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

static std::string dir() {
    static std::string d;
    if (d.empty()) {
        char tmpl[] = "/tmp/o2g-ring-XXXXXX";
        d = mkdtemp(tmpl) ? tmpl : "/tmp";
    }
    return d;
}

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

static void testRestart() {
    const std::string p = dir() + "/restart.ring";
    FrameRingReader r;
    CHECK(r.open(p) == FrameRingReader::State::Missing);  // no writer yet
    std::vector<FeedRecord> got;
    CHECK(r.poll(got) == 0);
    {
        FrameRingWriter a;
        a.open(p, 32);
        for (uint64_t f = 0; f < 5; ++f) a.publish(rec(f));
        CHECK(r.poll(got) == 5 && r.restarts() == 0);  // the file appeared: picked up, not a restart
    }  // writer A ends (its file stays)
    FrameRingWriter b;
    b.open(p, 16);  // new run: a new file renamed over the old one
    for (uint64_t f = 100; f < 103; ++f) b.publish(rec(f));
    got.clear();
    CHECK(r.poll(got) == 3 && r.restarts() == 1);
    CHECK(got.size() == 3 && got[0].frame == 100 && got[2].frame == 102 && consistent(got[1]));
    // no temporary files left behind
    int leftovers = 0;
    for (const char* suf : {".new."}) {
        std::string cmd = "ls " + dir() + " | grep -c '" + std::string(suf) + "' >/dev/null";
        leftovers += std::system(cmd.c_str()) == 0;
    }
    CHECK(leftovers == 0);
    std::printf("ring writer restart: reader follows the new file, restarts 1, frames 100..102\n");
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
    log.open("/dev/null", "", 2);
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
    testRestart();
    testInvalid();
    testThreads(n);
    testFrameLogFeed();
    std::system(("rm -rf " + dir()).c_str());
    std::printf("frame ring: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
