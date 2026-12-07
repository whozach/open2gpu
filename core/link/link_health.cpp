// Open2GPU core/link: PCIe link health (see link_health.h). SPDX-License-Identifier: MIT
#include "link/link_health.h"

#include "vk/clock.h"

#include <climits>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

namespace o2g {

namespace {

// The TOTAL_ERR_* line of one AER counter file; -1 if the file or line is missing.
int64_t aerTotal(const std::string& path, const char* key) {
    std::ifstream f(path);
    if (!f) return -1;
    std::string name;
    long long v = 0;
    while (f >> name >> v)
        if (name == key) return v;
    return -1;
}

int64_t clockNow(const std::function<int64_t()>& now) { return now ? now() : core::monotonicNs(); }

std::string str(int64_t v) { return std::to_string(v); }

}  // namespace

bool readAerAt(const std::string& dir, AerCounts& o) {
    o.correctable = aerTotal(dir + "/aer_dev_correctable", "TOTAL_ERR_COR");
    o.nonfatal = aerTotal(dir + "/aer_dev_nonfatal", "TOTAL_ERR_NONFATAL");
    o.fatal = aerTotal(dir + "/aer_dev_fatal", "TOTAL_ERR_FATAL");
    return o.known();
}

SysfsHealth::SysfsHealth(std::string root, std::function<int64_t()> now) : root_(std::move(root)), now_(std::move(now)) {}

bool SysfsHealth::read(const std::string& pci, LinkHealth& o) {
    namespace fs = std::filesystem;
    o = LinkHealth{};
    o.source = "sysfs";
    o.readAtNs = clockNow(now_);
    std::error_code ec;
    const fs::path dev = fs::canonical(fs::path(root_) / pci, ec);  // through the bus link to the device folder
    if (ec || !fs::is_directory(dev, ec)) return false;
    o.present = true;
    o.linkKnown = readLinkAt(root_, pci, o.link);
    readAerAt(dev.string(), o.device);
    readAerAt(dev.parent_path().string(), o.upstream);  // the port above the GPU
    return true;
}

std::string SysfsHealth::describe() const { return "sysfs (" + root_ + "): link state and AER counters"; }

NvmlHealth::NvmlHealth(Nvml& nvml, int64_t minIntervalNs, std::function<int64_t()> now)
    : nvml_(nvml), minIntervalNs_(minIntervalNs), now_(std::move(now)) {}

bool NvmlHealth::read(const std::string& pci, LinkHealth& o) {
    const int64_t t = clockNow(now_);
    auto it = last_.find(pci);
    if (it != last_.end() && t - it->second.readAtNs < minIntervalNs_) {
        o = it->second;  // too soon for another NVML call to this GPU
        return o.present;
    }
    LinkHealth h;
    h.source = "nvml";
    h.readAtNs = t;
    if (nvml_.ok()) {
        void* d = nvml_.handle(pci);
        h.present = d != nullptr;
        if (d) {
            h.linkKnown = nvml_.link(d, h.link);
            nvml_.replayCounter(d, h.replays);
        }
    }
    last_[pci] = h;
    o = h;
    return h.present;
}

std::string NvmlHealth::describe() const {
    return "NVML: link state and PCIe replay counter, at most one read per GPU every " +
           std::to_string(minIntervalNs_ / 1000000) + " ms";
}

std::unique_ptr<HealthSource> makeHealthSource(Nvml* nvml, int64_t nvmlMinIntervalNs) {
#ifdef _WIN32
    if (!nvml || !nvml->ok()) return nullptr;
    return std::make_unique<NvmlHealth>(*nvml, nvmlMinIntervalNs);
#else
    (void)nvml;
    (void)nvmlMinIntervalNs;
    return std::make_unique<SysfsHealth>();
#endif
}

HealthVerdict stopReasons(const LinkHealth& a, const LinkHealth& b, int64_t limit) {
    HealthVerdict v;
    if (a.present && !b.present) {
        v.stop.push_back("GPU gone (" + b.source + ")");
        return v;
    }
    constexpr int64_t kUnread = INT64_MIN;
    auto rise = [](int64_t x, int64_t y) { return x >= 0 && y >= 0 ? y - x : kUnread; };
    struct Where {
        const char* name;
        const AerCounts &x, &y;
    };
    for (const Where& w : {Where{"GPU", a.device, b.device}, Where{"upstream port", a.upstream, b.upstream}}) {
        if (!w.x.known() && !w.y.known()) continue;
        const int64_t nf = rise(w.x.nonfatal, w.y.nonfatal), f = rise(w.x.fatal, w.y.fatal);
        if (nf > 0) v.stop.push_back(std::string(w.name) + ": non-fatal AER +" + str(nf));
        if (f > 0) v.stop.push_back(std::string(w.name) + ": fatal AER +" + str(f));
        const int64_t c = rise(w.x.correctable, w.y.correctable);
        if (c > limit)
            v.stop.push_back(std::string(w.name) + ": correctable AER +" + str(c) + " (more than " + str(limit) + ")");
        else if (c > 0)
            v.notes.push_back(std::string(w.name) + ": correctable AER +" + str(c));
        if (c == kUnread || nf == kUnread || f == kUnread)
            v.notes.push_back(std::string(w.name) + ": an AER counter was not read");
        if ((c < 0 && c != kUnread) || (nf < 0 && nf != kUnread) || (f < 0 && f != kUnread))
            v.notes.push_back(std::string(w.name) + ": an AER counter went down (reset or reboot in between?)");
    }
    const int64_t r = rise(a.replays, b.replays);
    if (r > limit)
        v.stop.push_back("PCIe replays +" + str(r) + " (more than " + str(limit) + ")");
    else if (r > 0)
        v.notes.push_back("PCIe replays +" + str(r));
    else if (r == kUnread && (a.replays >= 0 || b.replays >= 0))
        v.notes.push_back("PCIe replay counter not read");
    else if (r < 0 && r != kUnread)
        v.notes.push_back("PCIe replay counter went down (reset or reboot in between?)");
    if (a.linkKnown && b.linkKnown && b.link.curWidth > 0 && b.link.curWidth < a.link.curWidth)
        v.notes.push_back("link narrower: x" + std::to_string(a.link.curWidth) + " -> x" + std::to_string(b.link.curWidth));
    if (!a.linkKnown || !b.linkKnown) v.notes.push_back("link state not read");
    return v;
}

}  // namespace o2g
