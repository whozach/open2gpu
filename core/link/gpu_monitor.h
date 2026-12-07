// Open2GPU - core/link: background per-GPU sampler (NVML loaded at run time +
// PCIe link state from sysfs). Row format follows specs/METRICS.md:
// t_ns,gpu,util_pct,mem_used_mib,pcie_tx_kbs,pcie_rx_kbs,pcie_gen,pcie_width,power_w
// SPDX-License-Identifier: MIT
//
// NVML: libnvidia-ml.so.1 on Linux, nvml.dll on Windows (the system folder,
// then the NVSMI folder of older drivers). Every NVML call that reaches a GPU
// is counted (Nvml::calls()): NVML queries go to the GPU's firmware, and a
// stalled firmware call is one suspect of a GPU hang, so callers keep the rate
// low (docs/link-aer-risks.md). PCI addresses are "0000:07:00.0" (domain first).
#pragma once

#include "platform/dynlib.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace o2g {

struct LinkState {
    int curGen = 0, curWidth = 0, maxGen = 0, maxWidth = 0;
};
// Reads /sys/bus/pci/devices/<pci>/{current,max}_link_{speed,width}, the
// maximum capped by the port above the device. false where there is no sysfs
// (Windows) or no such device.
bool readLink(const std::string& pciSysfs, LinkState& out);
// The same under another root (a test's fake tree): <root>/<pci>/...
bool readLinkAt(const std::string& root, const std::string& pci, LinkState& out);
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

class GpuMonitor {
public:
    // pcis[i] = sysfs PCI address of logical GPU i. Every period each GPU
    // gets up to 6 NVML calls (fewer without the PCIe counters).
    void start(const std::vector<std::string>& pcis, int periodMs, bool withPcieCounters = true,
               const std::vector<std::string>& nvmlLibraries = defaultNvmlLibraries());
    void stop();
    std::vector<GpuSample> samples();
    bool nvmlOk() const { return nvml_.ok(); }
    void writeCsv(const std::string& path);
    ~GpuMonitor() { stop(); }
private:
    void run();
    Nvml nvml_;
    std::vector<std::string> pcis_;
    std::vector<void*> devs_;
    int period_ = 100;
    bool pcie_ = true;
    std::atomic<bool> stop_{false};
    std::thread th_;
    std::mutex mu_;
    std::vector<GpuSample> samples_;
};

}  // namespace o2g
