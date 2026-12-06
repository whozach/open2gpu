// Open2GPU core: choice of frame pacer. SPDX-License-Identifier: MIT
#include "afr/show_pacer.h"

#include <cctype>
#include <cstdlib>
#include <stdexcept>

#include "afr/tick_pacer.h"

namespace o2g::core {

const char* pacerName(PacerMode m) {
    switch (m) {
        case PacerMode::Tick: return "tick";
        case PacerMode::Ema: return "ema";
        case PacerMode::Off: return "off";
    }
    return "?";
}

bool parsePacer(const std::string& s, PacerMode& out) {
    if (s == "tick") out = PacerMode::Tick;
    else if (s == "ema") out = PacerMode::Ema;
    else if (s == "off") out = PacerMode::Off;
    else return false;
    return true;
}

bool pacerFromEnv(PacerMode& out) {
    const char* v = std::getenv("O2G_PACER");
    if (!v || !*v) {
        out = kDefaultPacer;
        return true;
    }
    return parsePacer(v, out);
}

bool parsePacerHz(const std::string& s, double& hz) {
    // Plain decimal only ("60", "143.856", "1e2"): no sign, spaces, hex or inf/nan.
    if (s.empty() || !(std::isdigit(static_cast<unsigned char>(s[0])) || s[0] == '.')) return false;
    if (s.find_first_not_of("0123456789.eE") != std::string::npos) return false;
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (!end || *end != '\0' || !(v >= 1.0 && v <= 1000.0)) return false;
    hz = v;
    return true;
}

bool pacerHzFromEnv(double& hz) {
    const char* v = std::getenv("O2G_PACER_HZ");
    if (!v || !*v) return true;
    return parsePacerHz(v, hz);
}

bool parsePacerDiv(const std::string& s, uint32_t& div) {
    if (s.size() != 1 || s[0] < '1' || s[0] > '8') return false;
    div = uint32_t(s[0] - '0');
    return true;
}

bool pacerDivFromEnv(uint32_t& div) {
    const char* v = std::getenv("O2G_PACER_DIV");
    if (!v || !*v) return true;
    return parsePacerDiv(v, div);
}

int64_t tickPeriodNs(double refreshHz, uint32_t divisor) {
    // Same ranges as the settings: refresh 1..1000 Hz (also rejects NaN and inf), divisor 1..8.
    if (!(refreshHz >= 1.0 && refreshHz <= 1000.0) || divisor < 1 || divisor > 8)
        throw std::invalid_argument("tickPeriodNs: refresh rate must be 1..1000 Hz and divisor 1..8");
    return int64_t(1e9 * double(divisor) / refreshHz);
}

namespace {

class TickShowPacer final : public ShowPacer {
public:
    explicit TickShowPacer(int64_t periodNs) : tick_(periodNs) {}
    TickShowPacer(int64_t periodNs, int64_t phaseNs) : tick_(periodNs, phaseNs) {}
    int64_t schedule(uint32_t, int64_t readyNs) override { return tick_.schedule(readyNs); }
    PacerMode mode() const override { return PacerMode::Tick; }

private:
    TickPacer tick_;
};

class EmaShowPacer final : public ShowPacer {
public:
    explicit EmaShowPacer(const FramePacer::Options& o) : pacer_(o) {}
    int64_t schedule(uint32_t gpu, int64_t readyNs) override { return pacer_.schedule(gpu, readyNs); }
    PacerMode mode() const override { return PacerMode::Ema; }

private:
    FramePacer pacer_;
};

class OffShowPacer final : public ShowPacer {
public:
    int64_t schedule(uint32_t, int64_t readyNs) override { return readyNs; }
    PacerMode mode() const override { return PacerMode::Off; }
};

}  // namespace

std::unique_ptr<ShowPacer> makeShowPacer(PacerMode mode, const ShowPacerOptions& opts) {
    switch (mode) {
        case PacerMode::Tick:
            if (opts.tickPeriodNs <= 0) throw std::invalid_argument("pacer tick needs the display refresh period");
            if (opts.tickPhaseFixed) return std::make_unique<TickShowPacer>(opts.tickPeriodNs, opts.tickPhaseNs);
            return std::make_unique<TickShowPacer>(opts.tickPeriodNs);
        case PacerMode::Ema: {
            FramePacer::Options o = opts.ema;
            o.gpuCount = opts.gpuCount;
            o.enabled = true;
            return std::make_unique<EmaShowPacer>(o);
        }
        case PacerMode::Off:
            return std::make_unique<OffShowPacer>();
    }
    throw std::invalid_argument("unknown pacer mode");
}

}  // namespace o2g::core
