// Open2GPU core: choice of frame pacer. SPDX-License-Identifier: MIT
//
//   tick  (default) display-tick pacing (TickPacer): frames go out on the
//         display's refresh grid, one per tick.
//   ema   FramePacer (afr/pacer.h): holds early frames to an even spacing
//         derived from recent per-GPU frame times. Opt-in, only when named.
//   off   no pacing: every frame is shown when it is ready.
//
// Setting names used everywhere: `pacer` = tick | ema | off; environment
// variable O2G_PACER; afrtest --pacer.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "afr/pacer.h"

namespace o2g::core {

enum class PacerMode { Tick, Ema, Off };

constexpr PacerMode kDefaultPacer = PacerMode::Tick;

const char* pacerName(PacerMode m);
// "tick" | "ema" | "off" (exact, lower case); false for anything else.
bool parsePacer(const std::string& s, PacerMode& out);
// O2G_PACER: unset or empty -> kDefaultPacer; an invalid value -> false.
bool pacerFromEnv(PacerMode& out);
// Tick rate in Hz, 1..1000 (same range as the DXVK fork's O2G_PACER_HZ); false otherwise.
bool parsePacerHz(const std::string& s, double& hz);
// O2G_PACER_HZ: unset or empty -> true with hz untouched (no setting); invalid -> false.
bool pacerHzFromEnv(double& hz);
// Tick divisor N, 1..8: the tick rate is the refresh rate / N, i.e. the period is
// N x the refresh period (a lower rate). N is a user or profile setting; no
// tool sets it from GPU timings.
bool parsePacerDiv(const std::string& s, uint32_t& div);
// O2G_PACER_DIV: unset or empty -> true with div untouched; invalid -> false.
bool pacerDivFromEnv(uint32_t& div);
// Tick period for a refresh rate and a divisor.
int64_t tickPeriodNs(double refreshHz, uint32_t divisor);

struct ShowPacerOptions {
    uint32_t gpuCount = 2;
    int64_t tickPeriodNs = 0;     // tick: the display's refresh period (required, > 0)
    bool tickPhaseFixed = false;  // tick: grid at tickPhaseNs + k * period (a display clock), else from the first frame
    int64_t tickPhaseNs = 0;
    FramePacer::Options ema;      // ema only (gpuCount is taken from above)
};

// One frame pacer for a frame stream, whatever the mode.
class ShowPacer {
public:
    virtual ~ShowPacer() = default;
    // 'readyNs' = when the frame rendered on 'gpu' became ready to show;
    // frames in display order. Returns when to show it (>= readyNs).
    virtual int64_t schedule(uint32_t gpu, int64_t readyNs) = 0;
    virtual PacerMode mode() const = 0;
};

// The only place a FramePacer is created: for PacerMode::Ema and nothing else.
std::unique_ptr<ShowPacer> makeShowPacer(PacerMode mode, const ShowPacerOptions& opts);

}  // namespace o2g::core
