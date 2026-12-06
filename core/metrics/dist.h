// Open2GPU core: a distribution of per-frame values (ms) with fixed memory.
// SPDX-License-Identifier: MIT
//
// Keeps the exact values up to 'exactCap' (results identical to sorting a
// vector). Past that it frees them and answers from a log-linear histogram
// (1 ns resolution below 65.5 us, relative bin width 2^-15 above, i.e.
// 0.37 us at 12 ms; values above ~137 s share the last bin). Min, max, count
// and mean are always exact. Histogram pages are only touched where values
// fall, so a long run stays at a flat memory size.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace o2g::core {

class Dist {
public:
    static constexpr size_t kDefaultExactCap = 4096;
    explicit Dist(size_t exactCap = kDefaultExactCap);

    void add(double ms);  // NaN and +-inf are not added; they are counted in rejected()
    size_t rejected() const { return rejected_; }

    size_t count() const { return n_; }
    bool exact() const { return !hist_; }  // still answering from the stored values
    double min() const { return n_ ? min_ : 0.0; }
    double max() const { return n_ ? max_ : 0.0; }
    double mean() const { return n_ ? mean_ : 0.0; }
    double stddevPop() const;  // population standard deviation (running, exact up to rounding)

    // r-th smallest value (0-based, clamped).
    double rank(size_t r) const;
    // Linear-interpolated percentile, p in [0, 100] (same rule as before).
    double pct(double p) const;
    // 1000 / mean of the slowest ceil(n * frac) values (at least 1): "x% low" in fps.
    double lowFps(double frac) const;
    // Number of values < x, and > x.
    size_t countBelow(double x) const;
    size_t countAbove(double x) const;

    // Exact values while exact() (unsorted, insertion order); empty after.
    const std::vector<double>& values() const { return vals_; }

private:
    struct Hist;
    void toHist();

    size_t cap_;
    size_t n_ = 0, rejected_ = 0;
    double min_ = 0.0, max_ = 0.0, mean_ = 0.0, m2_ = 0.0;
    std::vector<double> vals_;
    mutable std::vector<double> sorted_;  // cache for exact mode
    mutable bool sortedOk_ = false;
    std::shared_ptr<Hist> hist_;          // positive values (and 0)
    std::shared_ptr<Hist> neg_;           // magnitudes of negative values, on first need
    void histAdd(double ms);
    const std::vector<double>& sorted() const;
};

}  // namespace o2g::core
