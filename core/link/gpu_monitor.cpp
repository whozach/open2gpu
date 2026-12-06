// Open2GPU - core/link GPU sampler. SPDX-License-Identifier: MIT
#include "link/gpu_monitor.h"

#include "vk/clock.h"

#include <dlfcn.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace o2g {

static bool readFile(const std::string& p, std::string& out) {
    std::ifstream f(p);
    if (!f) return false;
    std::getline(f, out);
    return true;
}

static int speedToGen(const std::string& s) {
    double gt = atof(s.c_str());
    if (gt >= 63) return 6;
    if (gt >= 31) return 5;
    if (gt >= 15) return 4;
    if (gt >= 7.9) return 3;
    if (gt >= 4.9) return 2;
    if (gt >= 2.4) return 1;
    return 0;
}

bool readLink(const std::string& pci, LinkState& o) {
    std::string base = "/sys/bus/pci/devices/" + pci + "/", s;
    bool ok = true;
    if (readFile(base + "current_link_speed", s)) o.curGen = speedToGen(s); else ok = false;
    if (readFile(base + "max_link_speed", s)) o.maxGen = speedToGen(s); else ok = false;
    if (readFile(base + "current_link_width", s)) o.curWidth = atoi(s.c_str()); else ok = false;
    if (readFile(base + "max_link_width", s)) o.maxWidth = atoi(s.c_str()); else ok = false;
    // The card's own max can exceed the slot: cap by the upstream port.
    char real[4096];
    if (realpath(base.c_str(), real)) {
        std::string up = std::string(real);
        up = up.substr(0, up.find_last_of('/')) + "/";
        if (readFile(up + "max_link_speed", s)) { int g = speedToGen(s); if (g && g < o.maxGen) o.maxGen = g; }
        if (readFile(up + "max_link_width", s)) { int w = atoi(s.c_str()); if (w && w < o.maxWidth) o.maxWidth = w; }
    }
    return ok;
}

// Minimal NVML ABI (stable C API): return 0 = NVML_SUCCESS.
struct NvmlMemory { unsigned long long total, free, used; };
struct NvmlUtil { unsigned int gpu, memory; };
typedef int (*PInit)();
typedef int (*PShutdown)();
typedef int (*PByPci)(const char*, void**);
typedef int (*PMem)(void*, NvmlMemory*);
typedef int (*PUtil)(void*, NvmlUtil*);
typedef int (*PPcie)(void*, int, unsigned int*);
typedef int (*PPower)(void*, unsigned int*);

bool Nvml::load() {
    lib_ = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib_) return false;
    fInit = dlsym(lib_, "nvmlInit_v2");
    fShutdown = dlsym(lib_, "nvmlShutdown");
    fByPci = dlsym(lib_, "nvmlDeviceGetHandleByPciBusId_v2");
    fMem = dlsym(lib_, "nvmlDeviceGetMemoryInfo");
    fUtil = dlsym(lib_, "nvmlDeviceGetUtilizationRates");
    fPcie = dlsym(lib_, "nvmlDeviceGetPcieThroughput");
    fPower = dlsym(lib_, "nvmlDeviceGetPowerUsage");
    if (!fInit || !fByPci) return false;
    ok_ = ((PInit)fInit)() == 0;
    return ok_;
}

Nvml::~Nvml() {
    if (ok_ && fShutdown) ((PShutdown)fShutdown)();
    if (lib_) dlclose(lib_);
}

void* Nvml::handle(const std::string& pci) {
    if (!ok_) return nullptr;
    // NVML wants "00000000:07:00.0" (8-digit domain)
    std::string id = "0000" + pci;
    void* d = nullptr;
    if (((PByPci)fByPci)(id.c_str(), &d) != 0) return nullptr;
    return d;
}

bool Nvml::memInfo(void* d, uint64_t& total, uint64_t& freeB, uint64_t& used) {
    if (!ok_ || !d || !fMem) return false;
    NvmlMemory m{};
    if (((PMem)fMem)(d, &m) != 0) return false;
    total = m.total; freeB = m.free; used = m.used;
    return true;
}
bool Nvml::util(void* d, int& gpu) {
    if (!ok_ || !d || !fUtil) return false;
    NvmlUtil u{};
    if (((PUtil)fUtil)(d, &u) != 0) return false;
    gpu = int(u.gpu);
    return true;
}
bool Nvml::pcieTxRx(void* d, int64_t& tx, int64_t& rx) {
    if (!ok_ || !d || !fPcie) return false;
    unsigned int a = 0, b = 0;
    if (((PPcie)fPcie)(d, 0, &a) != 0) return false;  // NVML_PCIE_UTIL_TX_BYTES
    if (((PPcie)fPcie)(d, 1, &b) != 0) return false;  // NVML_PCIE_UTIL_RX_BYTES
    tx = a; rx = b;
    return true;
}
bool Nvml::power(void* d, double& w) {
    if (!ok_ || !d || !fPower) return false;
    unsigned int mw = 0;
    if (((PPower)fPower)(d, &mw) != 0) return false;
    w = mw / 1000.0;
    return true;
}

void GpuMonitor::start(const std::vector<std::string>& pcis, int periodMs, bool withPcie) {
    pcis_ = pcis;
    period_ = periodMs;
    pcie_ = withPcie;
    nvml_.load();
    devs_.clear();
    for (auto& p : pcis_) devs_.push_back(nvml_.handle(p));
    stop_ = false;
    th_ = std::thread([this] { run(); });
}

void GpuMonitor::stop() {
    stop_ = true;
    if (th_.joinable()) th_.join();
}

void GpuMonitor::run() {
    while (!stop_) {
        auto next = std::chrono::steady_clock::now() + std::chrono::milliseconds(period_);
        for (size_t i = 0; i < pcis_.size(); i++) {
            GpuSample s;
            s.t_ns = o2g::core::monotonicNs();
            s.gpu = int(i);
            LinkState l;
            if (readLink(pcis_[i], l)) { s.gen = l.curGen; s.width = l.curWidth; }
            void* d = devs_[i];
            uint64_t t, f, u;
            if (nvml_.memInfo(d, t, f, u)) s.memUsedMiB = int64_t(u >> 20);
            nvml_.util(d, s.util);
            if (pcie_) nvml_.pcieTxRx(d, s.txKBs, s.rxKBs);
            nvml_.power(d, s.powerW);
            std::lock_guard<std::mutex> lk(mu_);
            samples_.push_back(s);
        }
        std::this_thread::sleep_until(next);
    }
}

std::vector<GpuSample> GpuMonitor::samples() {
    std::lock_guard<std::mutex> lk(mu_);
    return samples_;
}

void GpuMonitor::writeCsv(const std::string& path) {
    FILE* f = fopen(path.c_str(), "w");
    if (!f) return;
    fprintf(f, "t_ns,gpu,util_pct,mem_used_mib,pcie_tx_kbs,pcie_rx_kbs,pcie_gen,pcie_width,power_w\n");
    for (auto& s : samples())
        fprintf(f, "%lld,%d,%d,%lld,%lld,%lld,%d,%d,%.1f\n", (long long)s.t_ns, s.gpu, s.util,
                (long long)s.memUsedMiB, (long long)s.txKBs, (long long)s.rxKBs, s.gen, s.width, s.powerW);
    fclose(f);
}

}  // namespace o2g
