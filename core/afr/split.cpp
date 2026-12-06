// Open2GPU core: automatic AFR split. SPDX-License-Identifier: MIT
#include "afr/split.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace o2g::core {

namespace {

void normalize(std::vector<double>& v) {
    double sum = 0.0;
    for (double x : v) sum += x;
    for (double& x : v) x /= sum;
}

}  // namespace

SplitController::SplitController(const Options& opts) : opts_(opts) {
    const uint32_t n = opts_.gpuCount;
    if (n == 0) throw std::invalid_argument("SplitController needs gpuCount >= 1");
    if (opts_.headroom <= 0.0 || opts_.headroom > 1.0)
        throw std::invalid_argument("SplitController headroom must be in (0, 1]");
    if (opts_.initialShares.empty()) opts_.initialShares.assign(n, 1.0);
    if (opts_.initialShares.size() != n) throw std::invalid_argument("SplitController: one share per GPU");
    for (double s : opts_.initialShares)
        if (!(s > 0.0)) throw std::invalid_argument("SplitController: shares must be > 0");
    shares_ = opts_.initialShares;
    normalize(shares_);
    target_ = shares_;
    credit_.assign(n, 0.0);
    costs_.resize(n);
    if (opts_.window < opts_.minSamples) opts_.window = opts_.minSamples;
}

uint32_t SplitController::peek() const {
    // Largest credit after this frame's share is added; ties go to the lower index.
    uint32_t best = 0;
    double bestVal = credit_[0] + shares_[0];
    for (uint32_t d = 1; d < credit_.size(); ++d) {
        const double v = credit_[d] + shares_[d];
        if (v > bestVal + 1e-12) {
            best = d;
            bestVal = v;
        }
    }
    return best;
}

void SplitController::commit() {
    const uint32_t best = peek();
    for (size_t d = 0; d < credit_.size(); ++d) credit_[d] += shares_[d];
    credit_[best] -= 1.0;
}

double SplitController::costNs(uint32_t gpu) const {
    if (gpu >= costs_.size() || costs_[gpu].size() < opts_.minSamples) return 0.0;
    std::vector<int64_t> v(costs_[gpu].begin(), costs_[gpu].end());
    const size_t mid = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + mid, v.end());
    return double(v[mid]);
}

void SplitController::observe(uint32_t gpu, int64_t costNs) {
    if (gpu >= costs_.size()) throw std::out_of_range("SplitController: bad gpu index");
    if (costNs > 0) {
        auto& c = costs_[gpu];
        c.push_back(costNs);
        while (c.size() > opts_.window) c.pop_front();
    }
    if (++observed_ % opts_.updateEvery == 0) update();
}

void SplitController::update() {
    if (!opts_.adaptive || shares_.size() < 2) return;
    // Rate of each GPU = frames per ns it can do. The display GPU (0) only
    // counts 'headroom' of its rate, so it keeps slack for the desktop.
    std::vector<double> want(shares_.size());
    for (uint32_t d = 0; d < want.size(); ++d) {
        const double c = costNs(d);
        if (c <= 0.0) return;  // not enough data yet
        want[d] = (d == 0 ? opts_.headroom : 1.0) / c;
    }
    normalize(want);
    for (double& w : want) w = std::clamp(w, opts_.minShare, 1.0 - opts_.minShare);
    normalize(want);
    target_ = want;

    double maxDiff = 0.0;
    for (size_t d = 0; d < want.size(); ++d) maxDiff = std::max(maxDiff, std::fabs(want[d] - shares_[d]));
    if (maxDiff < opts_.deadband) return;
    // Move every share toward the target by at most maxStep (same scale for
    // all, so the shares still add up to 1).
    const double k = std::min(1.0, opts_.maxStep / maxDiff);
    for (size_t d = 0; d < want.size(); ++d) shares_[d] += k * (want[d] - shares_[d]);
    normalize(shares_);
    ++updates_;
}

std::string SplitController::sharesString() const {
    std::string s;
    char buf[16];
    for (size_t i = 0; i < shares_.size(); ++i) {
        std::snprintf(buf, sizeof buf, "%s%.3f", i ? ":" : "", shares_[i]);
        s += buf;
    }
    return s;
}

}  // namespace o2g::core
