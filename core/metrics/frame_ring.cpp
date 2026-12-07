// Open2GPU core: live frame feed ring (see frame_ring.h). SPDX-License-Identifier: MIT
#include "metrics/frame_ring.h"

#ifdef _WIN32
// Not built for Windows yet (docs/portability.md): the writer refuses with a clear
// error and readers see no ring, so the rest of the core links and the frame CSV
// stays the feed. A Windows ring needs CreateFileMapping / MapViewOfFile and a
// replace that works while a reader has the file mapped.
#include <stdexcept>

namespace o2g::core {

FrameRingWriter::~FrameRingWriter() { close(); }
void FrameRingWriter::open(const std::string&, uint64_t) {
    throw std::runtime_error("frame ring: not available on Windows yet (docs/portability.md)");
}
void FrameRingWriter::publish(const FeedRecord&) {}
void FrameRingWriter::close() {
    base_ = nullptr;
    size_ = 0;
}

FrameRingReader::~FrameRingReader() { unmap(); }
void FrameRingReader::unmap() {
    base_ = nullptr;
    size_ = 0;
    slots_ = generation_ = ino_ = dev_ = 0;
}
bool FrameRingReader::mapFile() { return false; }
FrameRingReader::State FrameRingReader::open(const std::string& path) {
    path_ = path;
    state_ = State::Missing;
    return state_;
}
size_t FrameRingReader::poll(std::vector<FeedRecord>&, size_t) { return 0; }

}  // namespace o2g::core

#else  // POSIX

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <stdexcept>

namespace o2g::core {

namespace {

// Header words (u64 index): 0 magic, 1 version | record size << 32, 2 slots, 3 generation, 4 write count.
enum : size_t { kHMagic = 0, kHVersion = 1, kHSlots = 2, kHGeneration = 3, kHCount = 4 };
// Slot words: 0 seq, 1 frame, 2 present, 3 gpu, 4 present call, 5 gpu done, 6 copy, 7 fields.

// Shared with other processes: every access is an atomic of a naturally aligned
// 64-bit word (lock-free and address-free on the 64-bit targets we build for).
// Slot accesses are all sequentially consistent: in that single total order a
// reader whose second seq load still sees 2i+2 did all its payload loads before
// the writer's next "being written" store, so no fences are needed (and the
// ThreadSanitizer build checks exactly what runs). One record per frame: the cost
// is a few nanoseconds.
constexpr int kSC = __ATOMIC_SEQ_CST;
inline uint64_t ld(const uint64_t* p, int order) { return __atomic_load_n(p, order); }
inline void st(uint64_t* p, uint64_t v, int order) { __atomic_store_n(p, v, order); }

uint64_t* words(uint8_t* base) { return reinterpret_cast<uint64_t*>(base); }
uint64_t* slotAt(uint8_t* base, uint64_t slots, uint64_t index) {
    return reinterpret_cast<uint64_t*>(base + feed::kHeaderSize + (index % slots) * feed::kRecordSize);
}

uint64_t generationNow() {
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec) + uint64_t(getpid());
}

}  // namespace

// ------------------------------------------------------------------ writer

FrameRingWriter::~FrameRingWriter() { close(); }

void FrameRingWriter::open(const std::string& path, uint64_t slots) {
    close();
    if (slots == 0 || slots > feed::kMaxSlots) throw std::invalid_argument("frame ring: slots must be 1.." + std::to_string(feed::kMaxSlots));
    const size_t size = size_t(feed::kHeaderSize + slots * feed::kRecordSize);
    const std::string tmp = path + ".new." + std::to_string(getpid());
    const int fd = ::open(tmp.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) throw std::runtime_error("frame ring: cannot create " + tmp + ": " + std::strerror(errno));
    if (ftruncate(fd, off_t(size)) != 0) {
        const int e = errno;
        ::close(fd);
        ::unlink(tmp.c_str());
        throw std::runtime_error(std::string("frame ring: cannot size the file: ") + std::strerror(e));
    }
    void* m = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    if (m == MAP_FAILED) {
        ::unlink(tmp.c_str());
        throw std::runtime_error(std::string("frame ring: mmap failed: ") + std::strerror(errno));
    }
    base_ = static_cast<uint8_t*>(m);
    size_ = size;
    slots_ = slots;
    count_ = 0;
    uint64_t* h = words(base_);  // the new file is all zeros; magic goes in last
    st(&h[kHVersion], uint64_t(feed::kVersion) | (uint64_t(feed::kRecordSize) << 32), __ATOMIC_RELAXED);
    st(&h[kHSlots], slots, __ATOMIC_RELAXED);
    st(&h[kHGeneration], generationNow(), __ATOMIC_RELAXED);
    st(&h[kHCount], 0, __ATOMIC_RELAXED);
    st(&h[kHMagic], feed::kMagic, __ATOMIC_RELEASE);
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        const int e = errno;
        close();
        ::unlink(tmp.c_str());
        throw std::runtime_error("frame ring: cannot rename to " + path + ": " + std::strerror(e));
    }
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
    if (base_) munmap(base_, size_);
    base_ = nullptr;
    size_ = 0;
}

// ------------------------------------------------------------------ reader

FrameRingReader::~FrameRingReader() { unmap(); }

void FrameRingReader::unmap() {
    if (base_) munmap(base_, size_);
    base_ = nullptr;
    size_ = 0;
}

bool FrameRingReader::mapFile() {
    unmap();
    const int fd = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        state_ = State::Missing;
        return false;
    }
    struct stat sb {};
    if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode) || uint64_t(sb.st_size) < feed::kHeaderSize) {
        ::close(fd);
        state_ = State::Invalid;
        return false;
    }
    uint64_t h[5] = {};
    if (pread(fd, h, sizeof h, 0) != ssize_t(sizeof h) || h[kHMagic] != feed::kMagic ||
        uint32_t(h[kHVersion]) != feed::kVersion || uint32_t(h[kHVersion] >> 32) != feed::kRecordSize ||
        h[kHSlots] == 0 || h[kHSlots] > feed::kMaxSlots ||
        uint64_t(sb.st_size) < feed::kHeaderSize + h[kHSlots] * feed::kRecordSize) {
        ::close(fd);
        state_ = State::Invalid;
        return false;
    }
    const size_t size = size_t(feed::kHeaderSize + h[kHSlots] * feed::kRecordSize);
    void* m = mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
    ::close(fd);
    if (m == MAP_FAILED) {
        state_ = State::Invalid;
        return false;
    }
    base_ = static_cast<uint8_t*>(m);
    size_ = size;
    slots_ = h[kHSlots];
    generation_ = ld(&words(base_)[kHGeneration], __ATOMIC_ACQUIRE);
    ino_ = uint64_t(sb.st_ino);
    dev_ = uint64_t(sb.st_dev);
    const uint64_t wc = ld(&words(base_)[kHCount], __ATOMIC_ACQUIRE);
    next_ = wc > slots_ ? wc - slots_ : 0;  // the oldest record still in the ring
    state_ = State::Ok;
    return true;
}

FrameRingReader::State FrameRingReader::open(const std::string& path) {
    path_ = path;
    lost_ = restarts_ = 0;
    mapFile();
    return state_;
}

size_t FrameRingReader::poll(std::vector<FeedRecord>& out, size_t max) {
    // A writer restart renames a new file over the path: follow it.
    struct stat sb {};
    if (::stat(path_.c_str(), &sb) == 0 && (!base_ || uint64_t(sb.st_ino) != ino_ || uint64_t(sb.st_dev) != dev_)) {
        const bool had = base_ != nullptr;
        if (mapFile() && had) {
            ++restarts_;
            next_ = 0;  // the new writer starts at record 0
        }
    }
    if (!base_) return 0;
    uint64_t* h = words(base_);
    if (ld(&h[kHGeneration], __ATOMIC_ACQUIRE) != generation_) {  // re-initialized in place (not by our writer)
        generation_ = ld(&h[kHGeneration], __ATOMIC_ACQUIRE);
        next_ = 0;
        ++restarts_;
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
    return n;
}

}  // namespace o2g::core

#endif  // POSIX
