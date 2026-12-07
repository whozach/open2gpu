// Open2GPU - core/link GPU sampler. SPDX-License-Identifier: MIT
#include "link/gpu_monitor.h"

#include "vk/clock.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <utility>

namespace o2g {

#ifndef _WIN32
static bool readFile(const std::string& p, std::string& out) {
    std::ifstream f(p);
    if (!f) return false;
    std::getline(f, out);
    return true;
}
#endif

int speedToGen(const std::string& s) {
    double gt = atof(s.c_str());
    if (gt >= 63) return 6;
    if (gt >= 31) return 5;
    if (gt >= 15) return 4;
    if (gt >= 7.9) return 3;
    if (gt >= 4.9) return 2;
    if (gt >= 2.4) return 1;
    return 0;
}

bool readLink(const std::string& pci, LinkState& o) { return readLinkAt("/sys/bus/pci/devices", pci, o); }

#ifndef _WIN32
namespace {
// The port above a device: the parent of its real sysfs folder, if that
// folder has a link (a device on the root bus has the host bridge above it,
// which has none). "" = none.
std::string portAbove(const std::string& root, const std::string& pci, uint64_t& files) {
    char real[4096];
    if (!realpath((root + "/" + pci).c_str(), real)) return {};
    std::string up(real);
    up = up.substr(0, up.find_last_of('/'));
    std::string s;
    ++files;
    return readFile(up + "/current_link_speed", s) ? up + "/" : std::string();
}
// The link's maximum: the smaller of the device's and the port's.
bool readMax(const std::string& dev, const std::string& port, int& gen, int& width, uint64_t& files) {
    std::string s;
    files += 2;
    if (!readFile(dev + "max_link_speed", s)) return false;
    gen = speedToGen(s);
    if (!readFile(dev + "max_link_width", s)) return false;
    width = atoi(s.c_str());
    files += 2;
    if (readFile(port + "max_link_speed", s)) { int g = speedToGen(s); if (g && g < gen) gen = g; }
    if (readFile(port + "max_link_width", s)) { int w = atoi(s.c_str()); if (w && w < width) width = w; }
    return true;
}
bool readCurrent(const std::string& port, LinkState& o, uint64_t& files) {
    std::string s;
    files += 2;
    if (!readFile(port + "current_link_speed", s)) return false;
    o.curGen = speedToGen(s);
    if (!readFile(port + "current_link_width", s)) return false;
    o.curWidth = atoi(s.c_str());
    return true;
}
}  // namespace
#endif

bool readLinkAt(const std::string& root, const std::string& pci, LinkState& o) {
#ifdef _WIN32
    (void)root; (void)pci; (void)o;
    return false;  // no sysfs: the link state comes from NVML (Nvml::link)
#else
    uint64_t files = 0;
    const std::string port = portAbove(root, pci, files);
    if (port.empty()) return false;
    LinkState l;
    if (!readMax(root + "/" + pci + "/", port, l.maxGen, l.maxWidth, files) || !readCurrent(port, l, files)) return false;
    o = l;
    return true;
#endif
}

LinkReader::LinkReader(int minIntervalMs, std::string root, std::function<int64_t()> nowNs)
    : minIntervalNs_(int64_t(minIntervalMs < 0 ? 0 : minIntervalMs) * 1'000'000), root_(std::move(root)),
      now_(std::move(nowNs)) {}

bool LinkReader::read(const std::string& pci, LinkState& o) {
#ifdef _WIN32
    (void)pci; (void)o;
    return false;
#else
    const int64_t t = now_ ? now_() : o2g::core::monotonicNs();
    auto found = gpus_.find(pci);
    if (found != gpus_.end() && t - found->second.readAtNs < minIntervalNs_) {
        o = found->second.last;  // too soon: the last reading
        return found->second.ok;
    }
    Entry& e = gpus_[pci];
    if (!e.haveMax) {  // once per GPU: where the port is and the link's maximum
        e.port = portAbove(root_, pci, files_);
        if (e.port.empty() || !readMax(root_ + "/" + pci + "/", e.port, e.last.maxGen, e.last.maxWidth, files_)) {
            e.port.clear();
            e.readAtNs = t;
            e.ok = false;
            return false;  // tried again next time
        }
        e.haveMax = true;
    }
    LinkState l = e.last;
    e.ok = readCurrent(e.port, l, files_);
    e.readAtNs = t;
    if (e.ok) e.last = l;
    o = e.last;
    return e.ok;
#endif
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

typedef int (*PUint)(void*, unsigned int*);

std::vector<std::string> defaultNvmlLibraries() {
#ifdef _WIN32
    std::vector<std::string> v{"nvml.dll"};  // the system folder (current drivers)
    if (const char* pf = std::getenv("ProgramW6432")) v.push_back(std::string(pf) + "\\NVIDIA Corporation\\NVSMI\\nvml.dll");
    return v;
#else
    return {"libnvidia-ml.so.1"};
#endif
}

bool Nvml::load(const std::vector<std::string>& candidates) {
    if (ok_) return true;
    if (!lib_.open(candidates, &err_)) return false;
    fInit = lib_.symbol("nvmlInit_v2");
    fShutdown = lib_.symbol("nvmlShutdown");
    fByPci = lib_.symbol("nvmlDeviceGetHandleByPciBusId_v2");
    fMem = lib_.symbol("nvmlDeviceGetMemoryInfo");
    fUtil = lib_.symbol("nvmlDeviceGetUtilizationRates");
    fPcie = lib_.symbol("nvmlDeviceGetPcieThroughput");
    fPower = lib_.symbol("nvmlDeviceGetPowerUsage");
    fCurGen = lib_.symbol("nvmlDeviceGetCurrPcieLinkGeneration");
    fCurWidth = lib_.symbol("nvmlDeviceGetCurrPcieLinkWidth");
    fMaxGen = lib_.symbol("nvmlDeviceGetMaxPcieLinkGeneration");
    fMaxWidth = lib_.symbol("nvmlDeviceGetMaxPcieLinkWidth");
    fReplay = lib_.symbol("nvmlDeviceGetPcieReplayCounter");
    if (!fInit || !fByPci) {
        err_ = lib_.path() + ": nvmlInit_v2 or nvmlDeviceGetHandleByPciBusId_v2 missing";
        lib_.close();
        return false;
    }
    ok_ = ((PInit)fInit)() == 0;
    if (!ok_) {
        err_ = lib_.path() + ": nvmlInit_v2 failed";
        lib_.close();
    }
    return ok_;
}

Nvml::~Nvml() {
    if (ok_ && fShutdown) ((PShutdown)fShutdown)();
}

void* Nvml::handle(const std::string& pci) {
    if (!ok_) return nullptr;
    // NVML wants "00000000:07:00.0" (8-digit domain)
    std::string id = "0000" + pci;
    void* d = nullptr;
    ++calls_;
    if (((PByPci)fByPci)(id.c_str(), &d) != 0) return nullptr;
    return d;
}

bool Nvml::memInfo(void* d, uint64_t& total, uint64_t& freeB, uint64_t& used) {
    if (!ok_ || !d || !fMem) return false;
    NvmlMemory m{};
    ++calls_;
    if (((PMem)fMem)(d, &m) != 0) return false;
    total = m.total; freeB = m.free; used = m.used;
    return true;
}
bool Nvml::util(void* d, int& gpu) {
    if (!ok_ || !d || !fUtil) return false;
    NvmlUtil u{};
    ++calls_;
    if (((PUtil)fUtil)(d, &u) != 0) return false;
    gpu = int(u.gpu);
    return true;
}
bool Nvml::pcieTxRx(void* d, int64_t& tx, int64_t& rx) {
    if (!ok_ || !d || !fPcie) return false;
    unsigned int a = 0, b = 0;
    ++calls_;
    if (((PPcie)fPcie)(d, 0, &a) != 0) return false;  // NVML_PCIE_UTIL_TX_BYTES
    ++calls_;
    if (((PPcie)fPcie)(d, 1, &b) != 0) return false;  // NVML_PCIE_UTIL_RX_BYTES
    tx = a; rx = b;
    return true;
}
bool Nvml::power(void* d, double& w) {
    if (!ok_ || !d || !fPower) return false;
    unsigned int mw = 0;
    ++calls_;
    if (((PPower)fPower)(d, &mw) != 0) return false;
    w = mw / 1000.0;
    return true;
}

bool Nvml::link(void* d, LinkState& o) {
    if (!ok_ || !d || !fCurGen || !fCurWidth) return false;
    unsigned int g = 0, w = 0, mg = 0, mw = 0;
    ++calls_;
    if (((PUint)fCurGen)(d, &g) != 0) return false;
    ++calls_;
    if (((PUint)fCurWidth)(d, &w) != 0) return false;
    o.curGen = int(g);
    o.curWidth = int(w);
    if (fMaxGen && fMaxWidth) {
        ++calls_;
        if (((PUint)fMaxGen)(d, &mg) == 0) {
            ++calls_;
            if (((PUint)fMaxWidth)(d, &mw) == 0) {
                o.maxGen = int(mg);
                o.maxWidth = int(mw);
            }
        }
    }
    return true;
}
bool Nvml::replayCounter(void* d, int64_t& r) {
    if (!ok_ || !d || !fReplay) return false;
    unsigned int v = 0;
    ++calls_;
    if (((PUint)fReplay)(d, &v) != 0) return false;
    r = int64_t(v);
    return true;
}

bool GpuMonitor::start(const std::vector<std::string>& pcis, const MonitorOptions& options, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    stop();
    if (options.periodMs < 1) return fail("sampling period below 1 ms");
    if (options.linkEveryMs != 0 && options.linkEveryMs < 1000)
        return fail("link state more often than once a second (" + std::to_string(options.linkEveryMs) + " ms)");
    bool anyNvml = false;
    for (size_t i = 0; i < options.nvmlIntervalMs.size(); ++i) {
        const int ms = options.nvmlIntervalMs[i];
        if (ms < 0 || (ms > 0 && ms < options.minNvmlIntervalMs))
            return fail("NVML interval " + std::to_string(ms) + " ms for GPU" + std::to_string(i) + " is below the minimum of " +
                        std::to_string(options.minNvmlIntervalMs) + " ms");
        anyNvml = anyNvml || (ms > 0 && i < pcis.size());
    }
    opt_ = options;
    pcis_ = pcis;
    devs_.assign(pcis_.size(), nullptr);
    if (anyNvml) {  // only then: NVML is not loaded or initialised otherwise
        if (!nvml_.load(opt_.nvmlLibraries)) return fail("NVML asked for and not loaded: " + nvml_.error());
        for (size_t i = 0; i < pcis_.size(); ++i)
            if (i < opt_.nvmlIntervalMs.size() && opt_.nvmlIntervalMs[i] > 0) devs_[i] = nvml_.handle(pcis_[i]);
    }
    stop_ = false;
    th_ = std::thread([this] { run(); });
    return true;
}

void GpuMonitor::stop() {
    stop_ = true;
    if (th_.joinable()) th_.join();
}

void GpuMonitor::run() {
    LinkReader links(opt_.linkEveryMs, opt_.sysfsRoot);
    std::vector<int64_t> nextNvml(pcis_.size(), 0);  // per GPU: the next time NVML may be asked
    std::vector<GpuSample> lastNvml(pcis_.size());
    while (!stop_) {
        auto next = std::chrono::steady_clock::now() + std::chrono::milliseconds(opt_.periodMs);
        for (size_t i = 0; i < pcis_.size() && !stop_; i++) {
            GpuSample s;
            s.t_ns = o2g::core::monotonicNs();
            s.gpu = int(i);
            LinkState l;
            bool linkKnown = opt_.linkEveryMs > 0 && links.read(pcis_[i], l);
            void* d = devs_[i];
            if (d && s.t_ns >= nextNvml[i]) {  // this GPU's NVML turn
                nextNvml[i] = s.t_ns + int64_t(opt_.nvmlIntervalMs[i]) * 1'000'000;
                GpuSample& n = lastNvml[i];
                uint64_t t, f, u;
                if (nvml_.memInfo(d, t, f, u)) n.memUsedMiB = int64_t(u >> 20);
                nvml_.util(d, n.util);
                if (opt_.pcieCounters) nvml_.pcieTxRx(d, n.txKBs, n.rxKBs);
                nvml_.power(d, n.powerW);
                LinkState nl;
                if (!linkKnown && opt_.linkEveryMs > 0 && nvml_.link(d, nl)) { n.gen = nl.curGen; n.width = nl.curWidth; }
            }
            const GpuSample& n = lastNvml[i];  // the last NVML values (-1 = none yet)
            s.memUsedMiB = n.memUsedMiB;
            s.util = n.util;
            s.txKBs = n.txKBs;
            s.rxKBs = n.rxKBs;
            s.powerW = n.powerW;
            if (linkKnown) { s.gen = l.curGen; s.width = l.curWidth; }
            else { s.gen = n.gen; s.width = n.width; }
            std::lock_guard<std::mutex> lk(mu_);
            samples_.push_back(s);
        }
        linkFiles_ = links.files();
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
