// Open2GPU core: live frame feed, a ring of fixed-size records in a
// memory-mapped file (docs/frame-feed.md). SPDX-License-Identifier: MIT
//
// One writer (the process that shows frames) publishes one record per shown
// frame; any number of readers (the app's overlay panel) poll it. The writer
// never waits for a reader: a slow reader loses the oldest records and is told
// how many. Display only: pacing never reads this feed (pacer firewall test).
//
// File layout, little-endian, 64-byte header then 'slots' 64-byte slots:
//   header: magic "O2GFEED1" | version u32 | record size u32 (64) | slots u64 |
//           generation u64 | write count u64 | reserved
//   slot:   seq u64 | frame | present_ns | gpu | present_call_ns |
//           gpu_done_ns | copy_ns | fields (bit mask of the optional values)
// Each slot is a sequence lock: seq = 2*i+1 while record i is being written,
// 2*i+2 once it is complete. A reader takes record i only if seq reads 2*i+2
// before and after copying it; anything else is a torn or overwritten slot,
// counted as lost, never returned.
//
// A writer (re)start, two ways (RingRestart):
//   Rename (Linux default): builds a new file next to the old one and renames it
//     over the path, so a reader never sees a shrinking file (no SIGBUS); the
//     reader notices the new file (inode change) and starts over on it.
//   InPlace (Windows, where a mapped file cannot be replaced): re-initialises the
//     existing file, grown if needed and never shrunk. The header's magic reads 0
//     while it is set up, then a new generation is stored and the magic last;
//     readers wait out the 0, follow the new generation (re-reading the slot
//     count) and drop a batch read while the header changed.
// The file mapping itself is the platform layer (platform/file_map.h).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace o2g::core {

struct FeedRecord {
    enum Field : uint32_t { kPresentCall = 1, kGpuDone = 2, kCopy = 4 };
    uint64_t frame = 0;
    int64_t presentNs = 0;
    int32_t gpu = -1;  // -1 = unknown
    int64_t presentCallNs = 0, gpuDoneNs = 0, copyNs = 0;  // valid only with their bit in 'fields'
    uint32_t fields = 0;
};

namespace feed {
constexpr uint64_t kMagic = 0x314445454647324fULL;  // "O2GFEED1" read as little-endian u64
constexpr uint32_t kVersion = 1;
constexpr uint32_t kRecordSize = 64;
constexpr uint64_t kHeaderSize = 64;
constexpr uint64_t kMaxSlots = uint64_t(1) << 22;  // 256 MiB; more is refused
constexpr uint64_t kDefaultSlots = 4096;           // 256 KiB, ~25 s at 165 fps
}  // namespace feed

enum class RingRestart { Rename, InPlace };
#ifdef _WIN32
constexpr RingRestart kDefaultRingRestart = RingRestart::InPlace;  // the only way on Windows
#else
constexpr RingRestart kDefaultRingRestart = RingRestart::Rename;
#endif

class FrameRingWriter {
public:
    FrameRingWriter() = default;
    ~FrameRingWriter();
    FrameRingWriter(const FrameRingWriter&) = delete;
    FrameRingWriter& operator=(const FrameRingWriter&) = delete;

    // Creates a fresh ring at 'path', replacing any old one (see RingRestart;
    // on Windows always InPlace). Throws on failure.
    void open(const std::string& path, uint64_t slots = feed::kDefaultSlots,
              RingRestart how = kDefaultRingRestart);
    void publish(const FeedRecord& r);  // never blocks
    void close();
    bool isOpen() const { return base_ != nullptr; }
    uint64_t written() const { return count_; }
    uint64_t slots() const { return slots_; }

    // Tests only: called after the slot is marked "being written" and before
    // its payload is stored (to tear a write deliberately).
    std::function<void()> testMidWrite;

private:
    uint8_t* base_ = nullptr;
    size_t size_ = 0;
    uint64_t slots_ = 0, count_ = 0;
};

class FrameRingReader {
public:
    enum class State { Ok, Missing, Invalid };
    FrameRingReader() = default;
    ~FrameRingReader();
    FrameRingReader(const FrameRingReader&) = delete;
    FrameRingReader& operator=(const FrameRingReader&) = delete;

    // Maps 'path' if it holds a valid ring. Missing or Invalid: use the CSV instead.
    State open(const std::string& path);
    // Appends new complete records (at most 'max') to 'out'; returns how many.
    // Starts with the oldest record still in the ring. Re-opens the file when
    // the writer replaced it (restart).
    size_t poll(std::vector<FeedRecord>& out, size_t max = SIZE_MAX);
    State state() const { return state_; }
    uint64_t lost() const { return lost_; }          // overwritten or torn before they were read
    uint64_t restarts() const { return restarts_; }  // writer restarts seen
    uint64_t next() const { return next_; }          // index of the next record to read

    // Tests only: called after a slot's payload was copied, before its seq is checked again.
    std::function<void()> testBetweenReads;

private:
    bool mapFile();
    bool remap();  // mapFile(), counting a restart when a ring was mapped before
    void unmap();
    std::string path_;
    State state_ = State::Missing;
    uint8_t* base_ = nullptr;
    size_t size_ = 0;
    uint64_t slots_ = 0, generation_ = 0, next_ = 0, lost_ = 0, restarts_ = 0;
    uint64_t ino_ = 0, dev_ = 0;  // file identity (platform::FileId)
    bool mappedOnce_ = false;
};

}  // namespace o2g::core
