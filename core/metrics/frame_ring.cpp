// Open2GPU core: live frame feed ring (see frame_ring.h). SPDX-License-Identifier: MIT
// Platform-neutral: the shared file mapping comes from platform/file_map.h.
#include "metrics/frame_ring.h"

#include "platform/clock.h"
#include "platform/file_map.h"

#include <cstring>
#include <stdexcept>

namespace o2g::core {

namespace {

// Header words (u64 index): 0 magic, 1 version | record size << 32, 2 slots, 3 generation, 4 write count.
enum : size_t { kHMagic = 0, kHVersion = 1, kHSlots = 2, kHGeneration = 3, kHCount = 4 };
// Slot words: 0 seq, 1 frame, 2 present, 3 gpu, 4 present call, 5 gpu done, 6 copy, 7 fields.
constexpr size_t kSlotWords = feed::kRecordSize / 8;

// Shared with other processes: every access is an atomic of a naturally aligned
// 64-bit word (lock-free and address-free on the 64-bit targets we build for).
// Slot accesses are all sequentially consistent: in that single total order a
// reader whose second seq load still sees 2i+2 did all its payload loads before
// the writer's next "being written" store, so no fences are needed (and the
// ThreadSanitizer build checks exactly what runs). The same holds for the
// header during an in-place restart: a reader that loads magic, then
// generation, after a batch and sees the values it started with read no slot
// of the new run. One record per frame: the cost is a few nanoseconds.
constexpr int kSC = __ATOMIC_SEQ_CST;
inline uint64_t ld(const uint64_t* p, int order) { return __atomic_load_n(p, order); }
inline void st(uint64_t* p, uint64_t v, int order) { __atomic_store_n(p, v, order); }

uint64_t* words(uint8_t* base) { return reinterpret_cast<uint64_t*>(base); }
uint64_t* slotAt(uint8_t* base, uint64_t slots, uint64_t index) {
    return reinterpret_cast<uint64_t*>(base + feed::kHeaderSize + (index % slots) * feed::kRecordSize);
}

uint64_t newGeneration(uint64_t old) {
    uint64_t g = uint64_t(platform::wallClockNs()) + platform::processId();
    while (g == old || g == 0) ++g;
    return g;
}

// Sets up the header (and, for a live file, clears every slot). Readers see
// magic 0 until it is done, then the new generation, then the magic.
void initRing(uint8_t* base, uint64_t slots, bool live) {
    uint64_t* h = words(base);
    const uint64_t old = ld(&h[kHGeneration], kSC);
    st(&h[kHMagic], 0, kSC);
    st(&h[kHVersion], uint64_t(feed::kVersion) | (uint64_t(feed::kRecordSize) << 32), kSC);
    st(&h[kHSlots], slots, kSC);
    st(&h[kHCount], 0, kSC);
    if (live)
        for (uint64_t i = 0; i < slots; ++i) {
            uint64_t* s = slotAt(base, slots, i);
            for (size_t k = 0; k < kSlotWords; ++k) st(&s[k], 0, kSC);  // seq first: no slot reads as complete
        }
    st(&h[kHGeneration], newGeneration(old), kSC);
    st(&h[kHMagic], feed::kMagic, kSC);
}

}  // namespace

// ------------------------------------------------------------------ writer

FrameRingWriter::~FrameRingWriter() { close(); }

void FrameRingWriter::open(const std::string& path, uint64_t slots, RingRestart how) {
    close();
    if (slots == 0 || slots > feed::kMaxSlots) throw std::invalid_argument("frame ring: slots must be 1.." + std::to_string(feed::kMaxSlots));
    const size_t size = size_t(feed::kHeaderSize + slots * feed::kRecordSize);
#ifdef _WIN32
    how = RingRestart::InPlace;  // a file another process has mapped cannot be replaced on Windows
#endif
    platform::Mapping m;
    if (how == RingRestart::InPlace) {
        try {
            m = platform::mapReadWrite(path, size, false);
        } catch (const std::exception& e) {
            throw std::runtime_error(std::string("frame ring: ") + e.what());
        }
        initRing(m.base, slots, true);
    } else {
        const std::string tmp = path + ".new." + std::to_string(platform::processId());
        try {
            m = platform::mapReadWrite(tmp, size, true);
        } catch (const std::exception& e) {
            platform::removeFile(tmp);
            throw std::runtime_error(std::string("frame ring: ") + e.what());
        }
        initRing(m.base, slots, false);  // a new, all-zero file
        std::string err;
        if (!platform::replaceFile(tmp, path, &err)) {
            platform::unmap(m);
            platform::removeFile(tmp);
            throw std::runtime_error("frame ring: cannot rename to " + path + ": " + err);
        }
    }
    base_ = m.base;
    size_ = m.size;
    slots_ = slots;
    count_ = 0;
}

void FrameRingWriter::publish(const FeedRecord& r) {
    if (!base_) return;
    const uint64_t i = count_;
    uint64_t* s = slotAt(base_, slots_, i);
    st(&s[0], 2 * i + 1, kSC);  // "being written"
    if (testMidWrite) testMidWrite();
    st(&s[1], r.frame, kSC);
    st(&s[2], uint64_t(r.presentNs), kSC);
    st(&s[3], uint64_t(int64_t(r.gpu)), kSC);
    st(&s[4], uint64_t(r.presentCallNs), kSC);
    st(&s[5], uint64_t(r.gpuDoneNs), kSC);
    st(&s[6], uint64_t(r.copyNs), kSC);
    st(&s[7], r.fields, kSC);
    st(&s[0], 2 * i + 2, kSC);  // complete
    count_ = i + 1;
    st(&words(base_)[kHCount], count_, __ATOMIC_RELEASE);
}

void FrameRingWriter::close() {
    platform::Mapping m{base_, size_};
    platform::unmap(m);
    base_ = nullptr;
    size_ = 0;
}

// ------------------------------------------------------------------ reader

FrameRingReader::~FrameRingReader() { unmap(); }

void FrameRingReader::unmap() {
    platform::Mapping m{base_, size_};
    platform::unmap(m);
    base_ = nullptr;
    size_ = 0;
}

bool FrameRingReader::mapFile() {
    unmap();
    uint64_t hdr[5] = {};
    platform::Mapping m;
    platform::FileId id;
    const platform::MapStatus ms = platform::mapReadOnly(
        path_, sizeof hdr,
        [&](const uint8_t* head, size_t n, uint64_t fileSize) -> size_t {
            if (n < sizeof hdr || fileSize < feed::kHeaderSize) return 0;
            std::memcpy(hdr, head, sizeof hdr);
            if (hdr[kHMagic] != feed::kMagic || uint32_t(hdr[kHVersion]) != feed::kVersion ||
                uint32_t(hdr[kHVersion] >> 32) != feed::kRecordSize || hdr[kHSlots] == 0 ||
                hdr[kHSlots] > feed::kMaxSlots || fileSize < feed::kHeaderSize + hdr[kHSlots] * feed::kRecordSize)
                return 0;
            return size_t(feed::kHeaderSize + hdr[kHSlots] * feed::kRecordSize);
        },
        &m, &id);
    if (ms != platform::MapStatus::Ok) {
        state_ = ms == platform::MapStatus::Missing ? State::Missing : State::Invalid;
        return false;
    }
    base_ = m.base;
    size_ = m.size;
    slots_ = hdr[kHSlots];
    uint64_t* h = words(base_);
    // An in-place restart may have begun since the header was read: take the
    // ring only if it is complete and still has that slot count.
    if (ld(&h[kHMagic], kSC) != feed::kMagic || ld(&h[kHSlots], kSC) != slots_) {
        unmap();
        state_ = State::Invalid;
        return false;
    }
    generation_ = ld(&h[kHGeneration], kSC);
    ino_ = id.index;
    dev_ = id.volume;
    const uint64_t wc = ld(&h[kHCount], __ATOMIC_ACQUIRE);
    next_ = wc > slots_ ? wc - slots_ : 0;  // the oldest record still in the ring
    state_ = State::Ok;
    mappedOnce_ = true;
    return true;
}

bool FrameRingReader::remap() {
    const bool seen = mappedOnce_;
    if (!mapFile()) return false;
    if (seen) {
        ++restarts_;
        next_ = 0;  // the new writer starts at record 0
    }
    return true;
}

FrameRingReader::State FrameRingReader::open(const std::string& path) {
    path_ = path;
    lost_ = restarts_ = 0;
    mappedOnce_ = false;
    mapFile();
    return state_;
}

size_t FrameRingReader::poll(std::vector<FeedRecord>& out, size_t max) {
    // A renamed restart puts a new file at the path: follow it. (A missing path
    // keeps the old mapping: its records stay readable.)
    platform::FileId id;
    if (platform::fileId(path_, &id) && (!base_ || id != platform::FileId{dev_, ino_})) remap();
    if (!base_) return 0;
    uint64_t* h = words(base_);
    if (ld(&h[kHMagic], kSC) != feed::kMagic) return 0;  // being re-initialised in place: wait
    if (ld(&h[kHGeneration], kSC) != generation_) {      // re-initialised in place: new run, maybe another slot count
        if (!remap()) return 0;
        h = words(base_);
    }
    const uint64_t wc = ld(&h[kHCount], __ATOMIC_ACQUIRE);
    if (wc < next_) {  // count went back: treat as a restart
        next_ = 0;
        ++restarts_;
    }
    if (wc - next_ > slots_) {  // the writer lapped us: the oldest ones are gone
        lost_ += wc - slots_ - next_;
        next_ = wc - slots_;
    }
    const size_t out0 = out.size();
    const uint64_t next0 = next_, lost0 = lost_;
    size_t n = 0;
    while (next_ < wc && n < max) {
        const uint64_t i = next_++;
        const uint64_t* s = slotAt(base_, slots_, i);
        const uint64_t want = 2 * i + 2;
        const uint64_t s1 = ld(&s[0], kSC);
        if (s1 != want) {  // overwritten already (or never completed)
            ++lost_;
            continue;
        }
        FeedRecord r;
        r.frame = ld(&s[1], kSC);
        r.presentNs = int64_t(ld(&s[2], kSC));
        r.gpu = int32_t(int64_t(ld(&s[3], kSC)));
        r.presentCallNs = int64_t(ld(&s[4], kSC));
        r.gpuDoneNs = int64_t(ld(&s[5], kSC));
        r.copyNs = int64_t(ld(&s[6], kSC));
        r.fields = uint32_t(ld(&s[7], kSC));
        if (testBetweenReads) testBetweenReads();
        if (ld(&s[0], kSC) != want) {  // torn: the writer reused the slot meanwhile
            ++lost_;
            continue;
        }
        out.push_back(r);
        ++n;
    }
    // An in-place restart during the batch: its records may mix two runs. Drop
    // them; the next poll follows the new run.
    if (ld(&h[kHMagic], kSC) != feed::kMagic || ld(&h[kHGeneration], kSC) != generation_) {
        out.resize(out0);
        next_ = next0;
        lost_ = lost0;
        return 0;
    }
    return n;
}

}  // namespace o2g::core
