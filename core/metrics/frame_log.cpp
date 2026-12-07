// Open2GPU core: frame log + summary in the shared format (specs/METRICS.md).
// SPDX-License-Identifier: MIT
#include "metrics/frame_log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace o2g::core {

namespace {

double percentile(const std::vector<double>& sorted, double p) {
    if (sorted.empty()) return 0.0;
    const double k = double(sorted.size() - 1) * p / 100.0;
    const size_t lo = size_t(std::floor(k)), hi = size_t(std::ceil(k));
    return sorted[lo] + (sorted[hi] - sorted[lo]) * (k - double(lo));
}

double lowFps(const std::vector<double>& sortedMs, double frac) {
    const size_t n = sortedMs.size();
    const size_t k = std::max<size_t>(1, size_t(std::ceil(double(n) * frac)));
    double sum = 0.0;
    for (size_t i = n - k; i < n; ++i) sum += sortedMs[i];
    return 1000.0 / (sum / double(k));
}

bool looksLikeJsonLiteral(const std::string& v) {
    if (v == "true" || v == "false" || v == "null") return true;
    if (v.empty()) return false;
    char* end = nullptr;
    std::strtod(v.c_str(), &end);
    return end && *end == '\0';
}

FILE* openOrThrow(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "w");
    if (!f) throw std::runtime_error("cannot write " + path);
    return f;
}

}  // namespace

std::string jsonEscape(const std::string& s) {
    std::string o;
    for (char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\t': o += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    o += buf;
                } else {
                    o += c;
                }
        }
    }
    return o;
}

namespace {

// Shared by computeStats and FrameLog: 'ms' = intervals in display order.
FrameStats statsFromIntervals(const std::vector<double>& ms, size_t frames, int64_t durationNs) {
    FrameStats s;
    s.frames = frames;
    if (frames < 3) return s;
    s.durationS = double(durationNs) / 1e9;
    s.avgFps = s.durationS > 0 ? double(ms.size()) / s.durationS : 0.0;

    std::vector<double> sorted = ms;
    std::sort(sorted.begin(), sorted.end());
    s.p50Ms = percentile(sorted, 50);
    s.p95Ms = percentile(sorted, 95);
    s.p99Ms = percentile(sorted, 99);
    s.minMs = sorted.front();
    s.maxMs = sorted.back();
    s.fps1pctLow = lowFps(sorted, 0.01);
    s.fps0p1pctLow = lowFps(sorted, 0.001);

    double mean = 0.0;
    for (double v : ms) mean += v;
    mean /= double(ms.size());
    double var = 0.0;
    size_t stutter = 0;
    for (double v : ms) {
        var += (v - mean) * (v - mean);
        if (v > 1.5 * s.p50Ms || v < 0.5 * s.p50Ms) ++stutter;
        if (v < 0.5 * s.p50Ms) ++s.runts;
    }
    s.intervalCv = mean > 0 ? std::sqrt(var / double(ms.size())) / mean : 0.0;
    s.stutterRatio = double(stutter) / double(ms.size());
    return s;
}

// Same definitions, answered from a histogram (long runs).
FrameStats statsFromDist(const Dist& d, size_t frames, int64_t durationNs) {
    FrameStats s;
    s.frames = frames;
    if (frames < 3) return s;
    s.durationS = double(durationNs) / 1e9;
    s.avgFps = s.durationS > 0 ? double(d.count()) / s.durationS : 0.0;
    s.p50Ms = d.pct(50);
    s.p95Ms = d.pct(95);
    s.p99Ms = d.pct(99);
    s.minMs = d.min();
    s.maxMs = d.max();
    s.fps1pctLow = d.lowFps(0.01);
    s.fps0p1pctLow = d.lowFps(0.001);
    const double mean = d.mean();
    s.intervalCv = mean > 0 ? d.stddevPop() / mean : 0.0;
    s.runts = d.countBelow(0.5 * s.p50Ms);
    s.stutterRatio = double(s.runts + d.countAbove(1.5 * s.p50Ms)) / double(d.count());
    return s;
}

}  // namespace

FrameStats computeStats(const std::vector<int64_t>& presentNs) {
    if (presentNs.size() < 3) return statsFromIntervals({}, presentNs.size(), 0);
    std::vector<double> ms;
    ms.reserve(presentNs.size() - 1);
    for (size_t i = 1; i < presentNs.size(); ++i)
        ms.push_back(double(presentNs[i] - presentNs[i - 1]) / 1e6);
    return statsFromIntervals(ms, presentNs.size(), presentNs.back() - presentNs.front());
}

FrameLog::~FrameLog() {
    for (FILE* f : {csv_, detail_})
        if (f) std::fclose(f);  // no throw from a destructor; close() reports errors
}

void FrameLog::open(const std::string& csvPath, const std::string& detailPath, uint64_t firstFrame) {
    close();
    first_ = firstFrame;
    csv_ = openOrThrow(csvPath);
    // Columns are only ever added at the end, so readers that go by position keep
    // working; copy_ns is empty when not measured.
    std::fprintf(csv_, "frame,present_ns,gpu,copy_ns\n");
    if (!detailPath.empty()) {
        detail_ = openOrThrow(detailPath);
        std::fprintf(detail_,
                     "frame,present_ns,gpu,gpu_begin_ns,gpu_end_ns,gpu_ms,submit_ns,done_ns,hash,"
                     "ready_ns,wait_render_ns,wait_copy_ns,sleep_late_ns,cost_ns,share0,submit_phase_ns,copy_ns\n");
    }
}

void FrameLog::add(const FrameRecord& r) {
    ++added_;
    if (feed_.isOpen()) {
        FeedRecord fr;
        fr.frame = r.frame;
        fr.presentNs = r.presentNs;
        fr.gpu = r.gpu;
        if (r.copyNs > 0) {
            fr.copyNs = r.copyNs;
            fr.fields |= FeedRecord::kCopy;
        }
        feed_.publish(fr);
    }
    char copy[24] = "";  // empty = not measured
    if (r.copyNs > 0) std::snprintf(copy, sizeof copy, "%lld", (long long)r.copyNs);
    if (detail_)
        std::fprintf(detail_, "%llu,%lld,%d,%lld,%lld,%.4f,%lld,%lld,%016llx,%lld,%lld,%lld,%lld,%lld,%.4f,%lld,%s\n",
                     (unsigned long long)r.frame, (long long)r.presentNs, r.gpu,
                     (long long)r.gpuBeginNs, (long long)r.gpuEndNs, r.gpuMs,
                     (long long)r.submitNs, (long long)r.doneNs, (unsigned long long)r.hash,
                     (long long)r.readyNs, (long long)r.waitRenderNs, (long long)r.waitCopyNs,
                     (long long)r.sleepLateNs, (long long)r.costNs, r.share0,
                     (long long)r.submitPhaseNs, copy);
    if (r.frame < first_ || r.frame >= end_) return;
    if (csv_)
        std::fprintf(csv_, "%llu,%lld,%d,%s\n", (unsigned long long)r.frame, (long long)r.presentNs, r.gpu, copy);
    if (counted_ == 0)
        firstPresent_ = r.presentNs;
    else
        intervals_.add(double(r.presentNs - lastPresent_) / 1e6);
    lastPresent_ = r.presentNs;
    ++counted_;
}

void FrameLog::setRange(uint64_t firstFrame, uint64_t endFrame) {
    if (counted_ != 0) throw std::logic_error("FrameLog::setRange after counted frames");
    first_ = firstFrame;
    end_ = endFrame;
}

void FrameLog::close() {
    feed_.close();
    for (FILE** f : {&csv_, &detail_})
        if (*f) {
            if (std::fclose(*f) != 0) throw std::runtime_error("frame log: write failed");
            *f = nullptr;
        }
}

FrameStats FrameLog::stats() const {
    const int64_t dur = lastPresent_ - firstPresent_;
    if (intervals_.exact()) return statsFromIntervals(intervals_.values(), counted_, dur);
    return statsFromDist(intervals_, counted_, dur);
}

void FrameLog::writeSummaryJson(const std::string& path, const FrameStats& s,
                                const std::map<std::string, std::string>& config,
                                const std::string& driver, const std::string& gpusJson,
                                const std::string& extraJson) const {
    FILE* f = openOrThrow(path);
    std::fprintf(f, "{\n");
    std::fprintf(f, "  \"frames\": %zu,\n  \"duration_s\": %.4f,\n", s.frames, s.durationS);
    std::fprintf(f, "  \"avg_fps\": %.3f,\n", s.avgFps);
    std::fprintf(f, "  \"p50_ms\": %.4f,\n  \"p95_ms\": %.4f,\n  \"p99_ms\": %.4f,\n", s.p50Ms,
                 s.p95Ms, s.p99Ms);
    std::fprintf(f, "  \"min_ms\": %.4f,\n  \"max_ms\": %.4f,\n", s.minMs, s.maxMs);
    std::fprintf(f, "  \"fps_1pct_low\": %.3f,\n  \"fps_0p1pct_low\": %.3f,\n", s.fps1pctLow,
                 s.fps0p1pctLow);
    std::fprintf(f, "  \"stutter_ratio\": %.5f,\n  \"interval_cv\": %.5f,\n  \"runts\": %zu,\n",
                 s.stutterRatio, s.intervalCv, s.runts);
    std::fprintf(f, "  \"gpus\": %s,\n", gpusJson.empty() ? "[]" : gpusJson.c_str());
    std::fprintf(f, "  \"config\": {");
    bool first = true;
    for (const auto& [k, v] : config) {
        std::fprintf(f, "%s\n    \"%s\": ", first ? "" : ",", jsonEscape(k).c_str());
        if (looksLikeJsonLiteral(v))
            std::fprintf(f, "%s", v.c_str());
        else
            std::fprintf(f, "\"%s\"", jsonEscape(v).c_str());
        first = false;
    }
    std::fprintf(f, "\n  },\n");
    if (!extraJson.empty()) std::fprintf(f, "  %s,\n", extraJson.c_str());
    std::fprintf(f, "  \"driver\": \"%s\"\n}\n", jsonEscape(driver).c_str());
    std::fclose(f);
}

}  // namespace o2g::core
