// Open2GPU layer: the "O2G:" log lines (OPEN2GPU_LOG). Pure logic: parsing the
// switch, building one line in a fixed buffer, the present-gap histogram and
// the record of results that were not VK_SUCCESS. No Vulkan calls, no I/O, no
// allocation (the layer writes the finished line itself).
// SPDX-License-Identifier: MIT
#pragma once

#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace o2g::layer {

// OPEN2GPU_LOG: unset, empty or anything else = off (nothing is written);
// "1" = the start, device and end lines; "2" = also the present timing, which
// on a device without the AFR hooks puts one hook on vkQueuePresentKHR (the
// only change to the pass-through, and only with this value).
enum class LogLevel : int { Off = 0, Lines = 1, Presents = 2 };

inline LogLevel parseLogLevel(const char* v) {
    if (!v) return LogLevel::Off;
    if (!std::strcmp(v, "1")) return LogLevel::Lines;
    if (!std::strcmp(v, "2")) return LogLevel::Presents;
    return LogLevel::Off;
}

// One line, at most kCap-1 bytes plus '\n'. Anything past the end is cut and
// the line ends with " truncated=1".
class LogLine {
public:
    static constexpr size_t kCap = 1536;
    static constexpr size_t kTail = 16;  // room kept for " truncated=1\n"

    LogLine() { buf_[0] = 0; }
    void raw(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
        va_list ap;
        va_start(ap, fmt);
        put(fmt, ap);
        va_end(ap);
    }
    void u(const char* key, uint64_t v) { raw(" %s=%llu", key, static_cast<unsigned long long>(v)); }
    void hex(const char* key, uint32_t v) { raw(" %s=0x%x", key, v); }
    void word(const char* key, const char* v) { raw(" %s=%s", key, v ? v : "none"); }
    // milliseconds with three decimals, or "na"
    void ms(const char* key, bool have, uint64_t ns) {
        if (!have) {
            raw(" %s=na", key);
            return;
        }
        raw(" %s=%llu.%03llu", key, static_cast<unsigned long long>(ns / 1000000),
            static_cast<unsigned long long>((ns / 1000) % 1000));
    }
    // A quoted text the game or driver supplied: at most kMaxText bytes, '"'
    // and '\\' escaped, control and non-ASCII bytes as \xHH; null = none
    // (unquoted), so a parser can tell "no name" from an empty one.
    static constexpr size_t kMaxText = 96;
    void text(const char* key, const char* v) {
        if (!v) {
            raw(" %s=none", key);
            return;
        }
        raw(" %s=\"", key);
        size_t i = 0;
        for (; v[i] && i < kMaxText; ++i) {
            const unsigned char c = static_cast<unsigned char>(v[i]);
            if (c == '"' || c == '\\')
                raw("\\%c", c);
            else if (c < 0x20 || c >= 0x7f)
                raw("\\x%02x", c);
            else
                raw("%c", c);
        }
        raw(v[i] ? "...\"" : "\"");
    }
    void version(const char* key, uint32_t v) {
        raw(" %s=%u.%u.%u", key, VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v));
    }
    // The finished line with its '\n'.
    const char* finish(size_t* len) {
        if (cut_) {
            n_ = std::min(n_, kCap - kTail);
            n_ += static_cast<size_t>(std::snprintf(buf_ + n_, kCap - n_, " truncated=1"));
        }
        buf_[n_++] = '\n';
        buf_[n_] = 0;
        *len = n_;
        return buf_;
    }
    bool cut() const { return cut_; }

private:
    void put(const char* fmt, va_list ap) {
        if (cut_) return;
        const size_t room = kCap - kTail - n_;
        const int w = std::vsnprintf(buf_ + n_, room, fmt, ap);
        if (w < 0) return;
        if (static_cast<size_t>(w) >= room) {
            cut_ = true;
            n_ = kCap - kTail - 1;
            return;
        }
        n_ += static_cast<size_t>(w);
    }
    char buf_[kCap + 2];
    size_t n_ = 0;
    bool cut_ = false;
};

// The common VkResult names; others print as their number.
inline const char* resultName(VkResult r, char (&tmp)[16]) {
    switch (r) {
#define O2G_R(x) \
    case x: return #x;
        O2G_R(VK_SUCCESS) O2G_R(VK_NOT_READY) O2G_R(VK_TIMEOUT) O2G_R(VK_EVENT_SET) O2G_R(VK_EVENT_RESET)
        O2G_R(VK_INCOMPLETE) O2G_R(VK_SUBOPTIMAL_KHR) O2G_R(VK_ERROR_OUT_OF_HOST_MEMORY)
        O2G_R(VK_ERROR_OUT_OF_DEVICE_MEMORY) O2G_R(VK_ERROR_INITIALIZATION_FAILED) O2G_R(VK_ERROR_DEVICE_LOST)
        O2G_R(VK_ERROR_MEMORY_MAP_FAILED) O2G_R(VK_ERROR_LAYER_NOT_PRESENT) O2G_R(VK_ERROR_EXTENSION_NOT_PRESENT)
        O2G_R(VK_ERROR_FEATURE_NOT_PRESENT) O2G_R(VK_ERROR_INCOMPATIBLE_DRIVER) O2G_R(VK_ERROR_TOO_MANY_OBJECTS)
        O2G_R(VK_ERROR_FORMAT_NOT_SUPPORTED) O2G_R(VK_ERROR_SURFACE_LOST_KHR) O2G_R(VK_ERROR_OUT_OF_DATE_KHR)
        O2G_R(VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) O2G_R(VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)
        O2G_R(VK_ERROR_UNKNOWN)
#undef O2G_R
        default: break;
    }
    std::snprintf(tmp, sizeof tmp, "%d", static_cast<int>(r));
    return tmp;
}

// Results other than VK_SUCCESS that the layer handed back unchanged: how many,
// and the first three (in the order they were seen). Lock-free; only the
// non-success path touches it.
struct ResultRecord {
    static constexpr uint32_t kKept = 3;
    std::atomic<uint64_t> count{0};
    std::atomic<uint32_t> slots{0};
    std::atomic<int32_t> first[kKept] = {};
    std::atomic<uint32_t> ready[kKept] = {};

    void note(VkResult r) {
        if (r == VK_SUCCESS) return;
        count.fetch_add(1, std::memory_order_relaxed);
        if (slots.load(std::memory_order_relaxed) >= kKept) return;
        const uint32_t k = slots.fetch_add(1, std::memory_order_relaxed);
        if (k >= kKept) return;
        first[k].store(static_cast<int32_t>(r), std::memory_order_relaxed);
        ready[k].store(1, std::memory_order_release);
    }
    // "VK_A,VK_B" or "none"
    void names(char* out, size_t size) const {
        if (!size) return;
        out[0] = 0;
        size_t n = 0;
        for (uint32_t k = 0; k < kKept; ++k) {
            if (!ready[k].load(std::memory_order_acquire)) continue;
            char tmp[16];
            const char* s = resultName(static_cast<VkResult>(first[k].load(std::memory_order_relaxed)), tmp);
            const size_t w = std::strlen(s) + (n ? 1 : 0);
            if (n + w >= size) break;  // whole names only
            std::snprintf(out + n, size - n, "%s%s", n ? "," : "", s);
            n += w;
        }
        if (!n) std::snprintf(out, size, "none");
    }
};

// Gaps between presents (CPU clock, nanoseconds), across every device of the
// process. Buckets of 0.1 ms up to 200 ms, then one overflow bucket; a
// quantile is the upper edge of the bucket it falls in, or the largest gap
// seen when that is smaller (so an upper bound, 0.1 ms resolution). Lock-free,
// fixed size, no allocation.
struct PresentGaps {
    static constexpr uint32_t kBucketNs = 100000;
    static constexpr uint32_t kBuckets = 2000;  // + 1 overflow
    std::atomic<uint64_t> presents{0};
    std::atomic<uint64_t> firstNs{0};
    std::atomic<uint64_t> lastNs{0};
    std::atomic<uint64_t> maxGapNs{0};
    std::atomic<uint32_t> bucket[kBuckets + 1] = {};

    void note(uint64_t nowNs) {
        if (!nowNs) nowNs = 1;  // 0 means "none yet"
        const uint64_t prev = lastNs.exchange(nowNs, std::memory_order_relaxed);
        presents.fetch_add(1, std::memory_order_relaxed);
        if (!prev) {
            uint64_t zero = 0;
            firstNs.compare_exchange_strong(zero, nowNs, std::memory_order_relaxed);
            return;
        }
        const uint64_t gap = nowNs > prev ? nowNs - prev : 0;  // two threads may cross: count it as 0
        uint64_t m = maxGapNs.load(std::memory_order_relaxed);
        while (gap > m && !maxGapNs.compare_exchange_weak(m, gap, std::memory_order_relaxed)) {
        }
        const uint64_t b = gap / kBucketNs;
        bucket[b < kBuckets ? b : kBuckets].fetch_add(1, std::memory_order_relaxed);
    }
    uint64_t gaps() const {
        uint64_t n = 0;
        for (uint32_t i = 0; i <= kBuckets; ++i) n += bucket[i].load(std::memory_order_relaxed);
        return n;
    }
    // The upper edge (ns) of the bucket holding the gap of rank ceil(q * gaps);
    // false without gaps; the overflow bucket reports the largest gap seen.
    bool quantile(double q, uint64_t* ns) const {
        const uint64_t n = gaps();
        if (!n) return false;
        uint64_t rank = static_cast<uint64_t>(q * static_cast<double>(n));
        if (static_cast<double>(rank) < q * static_cast<double>(n)) ++rank;
        if (rank < 1) rank = 1;
        if (rank > n) rank = n;
        uint64_t seen = 0;
        for (uint32_t i = 0; i <= kBuckets; ++i) {
            seen += bucket[i].load(std::memory_order_relaxed);
            if (seen >= rank) {
                const uint64_t mx = maxGapNs.load(std::memory_order_relaxed);
                const uint64_t edge = static_cast<uint64_t>(i + 1) * kBucketNs;
                *ns = i < kBuckets && edge < mx ? edge : mx;  // never above the largest gap seen
                return true;
            }
        }
        *ns = maxGapNs.load(std::memory_order_relaxed);
        return true;
    }
};

}  // namespace o2g::layer
