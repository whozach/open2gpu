// Open2GPU core/link: health of a GPU's PCIe link, read before and after a run
// and compared against the stop rule. SPDX-License-Identifier: MIT
//
// Two sources behind one interface:
//   * SysfsHealth (Linux): link speed and width, and the AER error counters
//     of the GPU and of the port above it, from /sys/bus/pci/devices. Plain
//     file reads; no call reaches the GPU's firmware.
//   * NvmlHealth (Windows, where no user-mode AER source exists; also usable
//     on Linux): link generation and width and the PCIe replay counter
//     (link-level retries, the symptom behind correctable receiver errors)
//     through NVML. NVML calls reach the GPU's firmware, so it reads a GPU at
//     most once per minimum interval and returns the last reading in between.
// stopReasons() applies the stop rule to two readings of one GPU.
// What replaces AER on Windows and what is not covered: docs/windows-link.md.
#pragma once

#include "link/gpu_monitor.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace o2g {

// Totals of the AER counter files (TOTAL_ERR_COR, TOTAL_ERR_NONFATAL,
// TOTAL_ERR_FATAL); -1 = not read.
struct AerCounts {
    int64_t correctable = -1, nonfatal = -1, fatal = -1;
    bool known() const { return correctable >= 0 || nonfatal >= 0 || fatal >= 0; }
};
// Reads <deviceDir>/aer_dev_{correctable,nonfatal,fatal}. false if none exists.
bool readAerAt(const std::string& deviceDir, AerCounts& out);

struct LinkHealth {
    bool present = false;    // the GPU was found (sysfs folder / NVML handle)
    bool linkKnown = false;
    LinkState link;
    AerCounts device;        // the GPU's own AER counters (sysfs only)
    AerCounts upstream;      // the port above it (sysfs only)
    int64_t replays = -1;    // PCIe replay counter (NVML only); -1 = not read
    int64_t readAtNs = 0;    // when the GPU was read (a cached NVML reading keeps its time)
    std::string source;      // "sysfs" or "nvml"
};

class HealthSource {
public:
    virtual ~HealthSource() = default;
    // false = nothing could be read (out.present tells whether the GPU is there)
    virtual bool read(const std::string& pci, LinkHealth& out) = 0;
    virtual std::string describe() const = 0;
};

class SysfsHealth final : public HealthSource {
public:
    explicit SysfsHealth(std::string root = "/sys/bus/pci/devices",
                         std::function<int64_t()> now = nullptr);
    bool read(const std::string& pci, LinkHealth& out) override;
    std::string describe() const override;

private:
    std::string root_;
    std::function<int64_t()> now_;
};

class NvmlHealth final : public HealthSource {
public:
    // minIntervalNs: the shortest time between two NVML reads of one GPU (the
    // rate the GPU bring-up allows; 5 s until slower sampling has passed).
    NvmlHealth(Nvml& nvml, int64_t minIntervalNs, std::function<int64_t()> now = nullptr);
    bool read(const std::string& pci, LinkHealth& out) override;
    std::string describe() const override;

private:
    Nvml& nvml_;
    int64_t minIntervalNs_;
    std::function<int64_t()> now_;
    std::map<std::string, LinkHealth> last_;
};

// The platform's source: sysfs on Linux; on Windows NVML (nullptr when NVML
// did not load). nvmlMinIntervalNs applies to the NVML source only.
std::unique_ptr<HealthSource> makeHealthSource(Nvml* nvml, int64_t nvmlMinIntervalNs);

struct HealthVerdict {
    std::vector<std::string> stop;   // the stop rule says stop (empty = go on)
    std::vector<std::string> notes;  // worth logging, not a stop
};
// Compares two readings of one GPU: stop if the GPU is gone, any non-fatal or
// fatal AER counter rose, or the correctable AER counters or the replay
// counter rose by more than 'correctableLimit' (the rule's "more than 10 in an
// hour", for readings up to an hour apart). A smaller rise, a narrower link
// than before and a counter that could not be read are notes.
HealthVerdict stopReasons(const LinkHealth& before, const LinkHealth& after, int64_t correctableLimit = 10);

}  // namespace o2g
