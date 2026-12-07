// Open2GPU - core/link: background per-GPU sampler (NVML loaded at run time +
// PCIe link state from sysfs). Row format follows docs/metrics.md:
// t_ns,gpu,util_pct,mem_used_mib,pcie_tx_kbs,pcie_rx_kbs,pcie_gen,pcie_width,power_w
// SPDX-License-Identifier: MIT
//
// NVML: libnvidia-ml.so.1 on Linux, nvml.dll on Windows (the system folder,
// then the NVSMI folder of older drivers). Every NVML call that reaches a GPU
// is counted (Nvml::calls()): NVML queries go to the GPU's firmware, and a
// stalled firmware call is one suspect of a GPU hang, so callers keep the rate
// low (docs/link-aer-risks.md). PCI addresses are "0000:07:00.0" (domain first).
//
// Defaults (docs/link-aer-risks.md items 1 and 3): the sampler makes no NVML
// call at all unless a GPU is given an NVML interval, and NVML intervals
// shorter than the cleared minimum (5 s) are refused; the link state comes
// from the PCIe port above the GPU (sysfs), at most once a second.
#pragma once

#include "platform/dynlib.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace o2g {

struct LinkState {
    int curGen = 0, curWidth = 0, maxGen = 0, maxWidth = 0;
};
// The link state of a GPU from sysfs, read on the port above it: the current
// speed and width come from the port's current_link_{speed,width} (the same
// link seen from the upstream side, so the kernel's config read goes to the
// port and never crosses the link); the maximum is the smaller of the
// device's and the port's max_link_{speed,width}. false where there is no
// sysfs (Windows), no such device, or no port with a link above it (a device
// on the root bus): the device's own current_link_* are never read.
// One-off use (a program's start or end); repeated reads go through LinkReader.
bool readLink(const std::string& pciSysfs, LinkState& out);
// The same under another root (a test's fake tree): <root>/<pci>/...
bool readLinkAt(const std::string& root, const std::string& pci, LinkState& out);

// Repeated link reads: the maximum read once per GPU and kept; the current
// state read from the port above at most once per `minIntervalMs` per GPU
// (in between: the last reading). minIntervalMs 0 = every call (a study that
// asked for per-frame reads); a negative interval counts as 0. files() counts
// the sysfs files opened; minIntervalNs() is the interval in use. On Windows
// (no sysfs) read() is always false.
class LinkReader {
public:
    explicit LinkReader(int minIntervalMs = 1000, std::string root = "/sys/bus/pci/devices",
                        std::function<int64_t()> nowNs = {});
    bool read(const std::string& pci, LinkState& out);
    uint64_t files() const { return files_; }
    int64_t minIntervalNs() const { return minIntervalNs_; }
private:
    struct Entry {
        bool haveMax = false, ok = false;
        int maxGen = 0, maxWidth = 0;
        std::string port;          // the port's sysfs folder ("" = none)
        int64_t readAtNs = 0;
        LinkState last;
    };
    int64_t minIntervalNs_;
    std::string root_;
    std::function<int64_t()> now_;
    std::map<std::string, Entry> gpus_;
    uint64_t files_ = 0;
};
// "8.0 GT/s PCIe" -> 3 (PCIe generation of a link speed; 0 = unknown).
int speedToGen(const std::string& sysfsSpeed);

struct GpuSample {
    int64_t t_ns = 0;
    int gpu = -1;
    int util = -1;
    int64_t memUsedMiB = -1;
    int64_t txKBs = -1, rxKBs = -1;
    int gen = 0, width = 0;
    double powerW = -1;
};

// Where NVML is looked for on this system, in order.
std::vector<std::string> defaultNvmlLibraries();

class Nvml {
public:
    // Load the first library that loads and initialise NVML; false if absent.
    bool load(const std::vector<std::string>& candidates = defaultNvmlLibraries());
    bool ok() const { return ok_; }
    const std::string& error() const { return err_; }
    void* handle(const std::string& pciSysfs);  // nvmlDevice_t or nullptr
    bool memInfo(void* dev, uint64_t& total, uint64_t& freeB, uint64_t& used);
    bool util(void* dev, int& gpu);
    bool pcieTxRx(void* dev, int64_t& tx, int64_t& rx);  // KB/s, ~20 ms window each
    bool power(void* dev, double& w);
    bool link(void* dev, LinkState& out);              // current and maximum generation and width
    bool replayCounter(void* dev, int64_t& replays);   // PCIe replays (link-level retries) since boot
    uint64_t calls() const { return calls_.load(); }   // NVML functions called for a GPU (handle lookups included)
    ~Nvml();
private:
    bool ok_ = false;
    std::string err_;
    core::platform::DynamicLibrary lib_;
    std::atomic<uint64_t> calls_{0};
    void* fInit = nullptr; void* fShutdown = nullptr; void* fByPci = nullptr;
    void* fMem = nullptr; void* fUtil = nullptr; void* fPcie = nullptr; void* fPower = nullptr;
    void* fCurGen = nullptr; void* fCurWidth = nullptr; void* fMaxGen = nullptr; void* fMaxWidth = nullptr;
    void* fReplay = nullptr;
};

struct MonitorOptions {
    int periodMs = 1000;                // one sample row per GPU per period
    // NVML per GPU (index = position in the PCI list): 0 or missing = no NVML
    // call to that GPU. If every GPU has 0, NVML is not even loaded
    // (nvmlInit may touch every GPU; not verified).
    std::vector<int> nvmlIntervalMs;
    int minNvmlIntervalMs = 5000;       // shorter NVML intervals are refused
    bool pcieCounters = false;          // NVML PCIe TX/RX counters (2 calls, ~20 ms window each)
    int linkEveryMs = 1000;             // link state from the port above, at most this often (>= 1000 unless 0 = never)
    std::string sysfsRoot = "/sys/bus/pci/devices";
    std::vector<std::string> nvmlLibraries = defaultNvmlLibraries();
};

class GpuMonitor {
public:
    // pcis[i] = sysfs PCI address of logical GPU i. A GPU with an NVML
    // interval gets 3 NVML calls per interval (memory, utilisation, power),
    // 5 with the PCIe counters, plus its handle lookup once; the link from
    // NVML only where sysfs has none (Windows). false (nothing started,
    // `error` says why): an NVML interval below the minimum, a link interval
    // below 1 s, a period below 1 ms, or NVML asked for and not loadable.
    bool start(const std::vector<std::string>& pcis, const MonitorOptions& options, std::string* error = nullptr);
    void stop();
    std::vector<GpuSample> samples();
    bool nvmlOk() const { return nvml_.ok(); }
    uint64_t nvmlCalls() const { return nvml_.calls(); }
    uint64_t linkFiles() const { return linkFiles_.load(); }
    void writeCsv(const std::string& path);
    ~GpuMonitor() { stop(); }
private:
    void run();
    Nvml nvml_;
    MonitorOptions opt_;
    std::vector<std::string> pcis_;
    std::vector<void*> devs_;
    std::atomic<uint64_t> linkFiles_{0};
    std::atomic<bool> stop_{false};
    std::thread th_;
    std::mutex mu_;
    std::vector<GpuSample> samples_;
};

}  // namespace o2g
