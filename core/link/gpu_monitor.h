// Open2GPU - core/link: background per-GPU sampler (NVML via dlopen +
// PCIe link state from sysfs). Row format follows specs/METRICS.md:
// t_ns,gpu,util_pct,mem_used_mib,pcie_tx_kbs,pcie_rx_kbs,pcie_gen,pcie_width,power_w
// SPDX-License-Identifier: MIT
#pragma once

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
// Reads /sys/bus/pci/devices/<pci>/{current,max}_link_{speed,width}.
bool readLink(const std::string& pciSysfs, LinkState& out);

struct GpuSample {
    int64_t t_ns = 0;
    int gpu = -1;
    int util = -1;
    int64_t memUsedMiB = -1;
    int64_t txKBs = -1, rxKBs = -1;
    int gen = 0, width = 0;
    double powerW = -1;
};

class Nvml {
public:
    bool load();  // dlopen libnvidia-ml.so.1; false if absent
    bool ok() const { return ok_; }
    void* handle(const std::string& pciSysfs);  // nvmlDevice_t or nullptr
    bool memInfo(void* dev, uint64_t& total, uint64_t& freeB, uint64_t& used);
    bool util(void* dev, int& gpu);
    bool pcieTxRx(void* dev, int64_t& tx, int64_t& rx);  // KB/s, ~20 ms window each
    bool power(void* dev, double& w);
    ~Nvml();
private:
    bool ok_ = false;
    void* lib_ = nullptr;
    void* fInit = nullptr; void* fShutdown = nullptr; void* fByPci = nullptr;
    void* fMem = nullptr; void* fUtil = nullptr; void* fPcie = nullptr; void* fPower = nullptr;
};

class GpuMonitor {
public:
    // pcis[i] = sysfs PCI address of logical GPU i.
    void start(const std::vector<std::string>& pcis, int periodMs, bool withPcieCounters = true);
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
