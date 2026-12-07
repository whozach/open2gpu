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

// Shares in proportion to 'w', each at least 'floor', summing to 1 (needs floor * size <= 1).
// Shares that would fall below the floor are held at it and the rest is shared out again
// in proportion. With two GPUs this equals clamping to [floor, 1 - floor].
void floorShares(std::vector<double>& w, double floor) {
    normalize(w);
    std::vector<bool> held(w.size(), false);
    for (size_t round = 0; round <= w.size(); ++round) {
        double freeSum = 0.0;
        size_t nHeld = 0;
        for (size_t d = 0; d < w.size(); ++d) held[d] ? ++nHeld : (freeSum += w[d], 0);
        const double rest = 1.0 - double(nHeld) * floor;
        bool more = false;
        for (size_t d = 0; d < w.size(); ++d)
            if (!held[d] && (freeSum <= 0.0 || w[d] / freeSum * rest < floor)) held[d] = more = true;
        if (more) continue;
        for (size_t d = 0; d < w.size(); ++d) w[d] = held[d] ? floor : w[d] / freeSum * rest;
        return;
    }
    w.assign(w.size(), 1.0 / double(w.size()));  // not reached when floor * size <= 1
}

}  // namespace

SplitController::SplitController(const Options& opts) : opts_(opts) {
    const uint32_t n = opts_.gpuCount;
    if (n == 0) throw std::invalid_argument("SplitController needs gpuCount >= 1");
    if (!(opts_.headroom > 0.0 && opts_.headroom <= 1.0))  // also rejects NaN
        throw std::invalid_argument("SplitController headroom must be in (0, 1]");
    if (opts_.updateEvery == 0) throw std::invalid_argument("SplitController: updateEvery must be >= 1");
    if (opts_.minSamples == 0) throw std::invalid_argument("SplitController: minSamples must be >= 1");
    if (!(opts_.minShare >= 0.0 && opts_.minShare < 0.5))
        throw std::invalid_argument("SplitController: minShare must be in [0, 0.5)");
    if (opts_.minShare * double(n) > 1.0)
        throw std::invalid_argument("SplitController: minShare x gpuCount must be <= 1");
    if (!(opts_.maxStep > 0.0 && opts_.maxStep <= 1.0)) throw std::invalid_argument("SplitController: maxStep must be in (0, 1]");
    if (!(opts_.deadband >= 0.0 && opts_.deadband < 1.0) || !(opts_.snapMargin >= 0.0 && opts_.snapMargin < 1.0))
        throw std::invalid_argument("SplitController: deadband and snapMargin must be in [0, 1)");
    if (opts_.initialShares.empty()) opts_.initialShares.assign(n, 1.0);
    if (opts_.initialShares.size() != n) throw std::invalid_argument("SplitController: one share per GPU");
    for (double s : opts_.initialShares)
        if (!(s > 0.0 && std::isfinite(s))) throw std::invalid_argument("SplitController: shares must be finite and > 0");
    shares_ = opts_.initialShares;
    normalize(shares_);
    if (opts_.snapPeriod > 0 && n == 2) {
        for (uint32_t den = 1; den <= opts_.snapPeriod; ++den)
            for (uint32_t num = 1; num < den; ++num) {
                const double v = double(num) / double(den);
                if (v >= opts_.minShare - 1e-12 && v <= 1.0 - opts_.minShare + 1e-12) snaps_.push_back(v);
            }
        std::sort(snaps_.begin(), snaps_.end());
        snaps_.erase(std::unique(snaps_.begin(), snaps_.end(),
                                 [](double x, double y) { return std::fabs(x - y) < 1e-12; }),
                     snaps_.end());
        if (!snaps_.empty()) {  // start on the allowed share nearest the initial one
            double best = snaps_.front();
            for (double v : snaps_)
                if (std::fabs(v - shares_[0]) < std::fabs(best - shares_[0])) best = v;
            shares_ = {best, 1.0 - best};
        }
    }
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
    floorShares(want, opts_.minShare);  // every GPU keeps at least minShare (stays measured)
    target_ = want;
    if (!snaps_.empty()) {
        updateSnapped(want[0]);
        return;
    }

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

void SplitController::updateSnapped(double t) {
    // Current position = the allowed share nearest shares_[0].
    size_t ci = 0;
    for (size_t i = 1; i < snaps_.size(); ++i)
        if (std::fabs(snaps_[i] - shares_[0]) < std::fabs(snaps_[ci] - shares_[0])) ci = i;
    size_t next = ci;
    if (ci + 1 < snaps_.size() && t >= snaps_[ci + 1])
        next = ci + 1;  // room for the next larger share
    else if (ci > 0 && t < snaps_[ci] - opts_.snapMargin)
        next = ci - 1;  // display GPU over its target load: step down
    if (next == ci) return;
    shares_ = {snaps_[next], 1.0 - snaps_[next]};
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
