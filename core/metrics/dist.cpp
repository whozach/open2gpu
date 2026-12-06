// Open2GPU core: a distribution of per-frame values (ms) with fixed memory.
// SPDX-License-Identifier: MIT
#include "metrics/dist.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <new>

namespace o2g::core {

// Log-linear histogram over non-negative integer nanoseconds.
struct Dist::Hist {
    static constexpr int kSubBits = 16;                       // exact below 2^16 ns
    static constexpr uint64_t kHalf = 1ull << (kSubBits - 1);
    static constexpr int kMaxMsb = 36;                        // values up to 2^37 - 1 ns (~137 s)
    static constexpr size_t kBins = size_t(kMaxMsb - kSubBits + 2) * kHalf + kHalf;

    uint32_t* c = nullptr;  // calloc: pages stay untouched (and not resident) until used
    size_t used = 0;        // bins [0, used) may be non-zero

    Hist() {
        c = static_cast<uint32_t*>(std::calloc(kBins, sizeof(uint32_t)));
        if (!c) throw std::bad_alloc();
    }
    ~Hist() { std::free(c); }
    Hist(const Hist&) = delete;
    Hist& operator=(const Hist&) = delete;

    static size_t index(uint64_t v) {
        if (v < (1ull << kSubBits)) return size_t(v);
        int msb = 63 - __builtin_clzll(v);
        if (msb > kMaxMsb) {
            msb = kMaxMsb;
            v = (1ull << (kMaxMsb + 1)) - 1;
        }
        const int e = msb - (kSubBits - 1);
        return size_t(e) * kHalf + size_t(v >> e);
    }
    // Middle of a bin, in ns.
    static double mid(size_t i) {
        if (i < (1ull << kSubBits)) return double(i);
        const uint64_t e = i / kHalf - 1;
        const uint64_t sub = i - e * kHalf;
        const uint64_t lo = sub << e, width = 1ull << e;
        return double(lo) + double(width - 1) / 2.0;
    }
    void add(uint64_t v) {
        const size_t i = index(v);
        ++c[i];
        used = std::max(used, i + 1);
    }
};

Dist::Dist(size_t exactCap) : cap_(exactCap) {}

void Dist::add(double ms) {
    if (!std::isfinite(ms)) {  // would break sorting and the histogram index
        ++rejected_;
        return;
    }
    if (n_ == 0) {
        min_ = max_ = ms;
    } else {
        min_ = std::min(min_, ms);
        max_ = std::max(max_, ms);
    }
    ++n_;
    const double d = ms - mean_;
    mean_ += d / double(n_);
    m2_ += d * (ms - mean_);
    if (!hist_) {
        vals_.push_back(ms);
        sortedOk_ = false;
        if (vals_.size() > cap_) toHist();
        return;
    }
    histAdd(ms);
}

void Dist::histAdd(double ms) {
    // Values past the last bin (~137 s) share it; clamp before rounding so huge values stay defined.
    const double absNs = std::min(std::fabs(ms) * 1e6, 4.0e12);
    const uint64_t ns = uint64_t(std::llround(absNs));
    if (ms < 0.0) {
        if (!neg_) neg_ = std::make_shared<Hist>();
        neg_->add(ns);
    } else {
        hist_->add(ns);
    }
}

void Dist::toHist() {
    hist_ = std::make_shared<Hist>();
    for (double v : vals_) histAdd(v);
    std::vector<double>().swap(vals_);
    std::vector<double>().swap(sorted_);
    sortedOk_ = false;
}

const std::vector<double>& Dist::sorted() const {
    if (!sortedOk_) {
        sorted_ = vals_;
        std::sort(sorted_.begin(), sorted_.end());
        sortedOk_ = true;
    }
    return sorted_;
}

namespace {
// Calls fn(valueMs, count) for every non-empty bin in ascending value order;
// stops when fn returns false.
template <class Fn>
void walkUp(const uint32_t* pos, size_t posUsed, const uint32_t* neg, size_t negUsed, double (*mid)(size_t),
            Fn fn) {
    for (size_t i = negUsed; i-- > 0;)
        if (neg[i] && !fn(-mid(i) / 1e6, neg[i])) return;
    for (size_t i = 0; i < posUsed; ++i)
        if (pos[i] && !fn(mid(i) / 1e6, pos[i])) return;
}
template <class Fn>
void walkDown(const uint32_t* pos, size_t posUsed, const uint32_t* neg, size_t negUsed, double (*mid)(size_t),
              Fn fn) {
    for (size_t i = posUsed; i-- > 0;)
        if (pos[i] && !fn(mid(i) / 1e6, pos[i])) return;
    for (size_t i = 0; i < negUsed; ++i)
        if (neg[i] && !fn(-mid(i) / 1e6, neg[i])) return;
}
}  // namespace

double Dist::stddevPop() const { return n_ ? std::sqrt(std::max(0.0, m2_ / double(n_))) : 0.0; }

double Dist::rank(size_t r) const {
    if (n_ == 0) return 0.0;
    if (r >= n_) r = n_ - 1;
    if (!hist_) return sorted()[r];
    if (r == 0) return min_;
    if (r == n_ - 1) return max_;
    double out = max_;
    size_t seen = 0;
    walkUp(hist_->c, hist_->used, neg_ ? neg_->c : nullptr, neg_ ? neg_->used : 0, &Hist::mid,
           [&](double v, uint32_t cnt) {
               seen += cnt;
               if (seen > r) {
                   out = v;
                   return false;
               }
               return true;
           });
    return std::clamp(out, min_, max_);
}

double Dist::pct(double p) const {
    if (n_ == 0) return 0.0;
    const double k = double(n_ - 1) * p / 100.0;
    const size_t lo = size_t(std::floor(k)), hi = size_t(std::ceil(k));
    const double a = rank(lo), b = hi == lo ? a : rank(hi);
    return a + (b - a) * (k - double(lo));
}

double Dist::lowFps(double frac) const {
    if (n_ == 0) return 0.0;
    const size_t k = std::max<size_t>(1, size_t(std::ceil(double(n_) * frac)));
    double sum = 0.0;
    if (!hist_) {
        const auto& s = sorted();
        for (size_t i = n_ - k; i < n_; ++i) sum += s[i];
    } else {
        size_t left = k;
        walkDown(hist_->c, hist_->used, neg_ ? neg_->c : nullptr, neg_ ? neg_->used : 0, &Hist::mid,
                 [&](double v, uint32_t cnt) {
                     const size_t take = std::min<size_t>(left, cnt);
                     sum += std::clamp(v, min_, max_) * double(take);
                     left -= take;
                     return left > 0;
                 });
    }
    return 1000.0 / (sum / double(k));
}

size_t Dist::countBelow(double x) const {
    size_t c = 0;
    if (!hist_) {
        for (double v : vals_) c += v < x;
        return c;
    }
    walkUp(hist_->c, hist_->used, neg_ ? neg_->c : nullptr, neg_ ? neg_->used : 0, &Hist::mid,
           [&](double v, uint32_t cnt) {
               if (!(v < x)) return false;
               c += cnt;
               return true;
           });
    return c;
}

size_t Dist::countAbove(double x) const {
    size_t c = 0;
    if (!hist_) {
        for (double v : vals_) c += v > x;
        return c;
    }
    walkDown(hist_->c, hist_->used, neg_ ? neg_->c : nullptr, neg_ ? neg_->used : 0, &Hist::mid,
             [&](double v, uint32_t cnt) {
                 if (!(v > x)) return false;
                 c += cnt;
                 return true;
             });
    return c;
}

}  // namespace o2g::core
