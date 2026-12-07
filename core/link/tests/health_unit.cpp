// Open2GPU core/link: GPU-free test of the link health sources, the NVML loader
// and the platform's dynamic library loading. SPDX-License-Identifier: MIT
//
// usage: o2g_link_health_unit <fake NVML library>
// The NVML side runs against tests/fake_nvml.cpp (no driver, no GPU); the
// sysfs side against a fake /sys tree in a temporary folder (Linux layout:
// the bus folder links to the device folder, which sits in its port's folder).
#include "link/gpu_monitor.h"
#include "link/link_health.h"
#include "platform/dynlib.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using namespace o2g;
namespace fs = std::filesystem;

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        ++g_checks;                                                    \
        if (!(c)) {                                                    \
            ++g_fail;                                                  \
            std::printf("FAIL %s:%d  %s\n", __func__, __LINE__, #c);  \
        }                                                              \
    } while (0)

namespace {

// Made-up addresses in a PCI domain no machine here has (so the real /sys has
// no such device either).
const char* kPci = "00ff:0a:00.0";
const char* kBus = "000000ff:0a:00.0";  // the same in NVML's form
const char* kOther = "00ff:0b:00.0";

void put(const fs::path& p, const std::string& text) {
    std::ofstream f(p);
    f << text;
}
std::string aer(const char* total, int64_t n, int64_t rx = 0) {
    return "RxErr " + std::to_string(rx) + "\nBadTLP 0\n" + total + " " + std::to_string(n) + "\n";
}
void writeAer(const fs::path& dir, int64_t cor, int64_t nonfatal, int64_t fatal) {
    put(dir / "aer_dev_correctable", aer("TOTAL_ERR_COR", cor, cor));
    put(dir / "aer_dev_nonfatal", "Undefined 0\nDLP 0\nTOTAL_ERR_NONFATAL " + std::to_string(nonfatal) + "\n");
    put(dir / "aer_dev_fatal", "Undefined 0\nDLP 0\nTOTAL_ERR_FATAL " + std::to_string(fatal) + "\n");
}

void testAerParse(const fs::path& tmp) {
    const fs::path d = tmp / "aer";
    fs::create_directories(d);
    AerCounts a;
    CHECK(!readAerAt(d.string(), a) && !a.known());
    writeAer(d, 3, 1, 0);
    CHECK(readAerAt(d.string(), a) && a.correctable == 3 && a.nonfatal == 1 && a.fatal == 0);
    put(d / "aer_dev_fatal", "garbage\n");
    CHECK(readAerAt(d.string(), a) && a.fatal == -1 && a.correctable == 3);
}

void testVerdict() {
    LinkHealth a, b;
    a.present = b.present = true;
    a.source = b.source = "sysfs";
    a.linkKnown = b.linkKnown = true;
    a.link.curWidth = b.link.curWidth = 4;
    a.device = b.device = AerCounts{0, 0, 0};
    a.upstream = b.upstream = AerCounts{2, 0, 0};
    HealthVerdict v = stopReasons(a, b);
    CHECK(v.stop.empty() && v.notes.empty());
    b.upstream.correctable = 5;  // +3: logged, no stop
    v = stopReasons(a, b);
    CHECK(v.stop.empty() && v.notes.size() == 1 && v.notes[0] == "upstream port: correctable AER +3");
    b.upstream.correctable = 12;  // +10: the limit itself is not a stop
    v = stopReasons(a, b);
    CHECK(v.stop.empty() && v.notes.size() == 1 && v.notes[0] == "upstream port: correctable AER +10");
    b.upstream.correctable = 13;  // +11: more than 10
    v = stopReasons(a, b);
    CHECK(v.stop.size() == 1 && v.stop[0] == "upstream port: correctable AER +11 (more than 10)");
    b.upstream.correctable = 2;
    b.device.nonfatal = 1;
    v = stopReasons(a, b);
    CHECK(v.stop.size() == 1 && v.stop[0] == "GPU: non-fatal AER +1");
    b.device.nonfatal = 0;
    b.device.fatal = 2;
    v = stopReasons(a, b);
    CHECK(v.stop.size() == 1 && v.stop[0] == "GPU: fatal AER +2");
    b.device.fatal = 0;
    b.present = false;
    v = stopReasons(a, b);
    CHECK(v.stop.size() == 1 && v.stop[0] == "GPU gone (sysfs)");
    b.present = true;
    b.link.curWidth = 1;
    v = stopReasons(a, b);
    CHECK(v.stop.empty() && v.notes.size() == 1 && v.notes[0] == "link narrower: x4 -> x1");
    b.link.curWidth = 4;
    b.upstream.correctable = 0;  // went down: a reboot or a reset in between
    v = stopReasons(a, b);
    CHECK(v.stop.empty() && v.notes.size() == 1 && v.notes[0].find("went down") != std::string::npos);
    // NVML readings: replays instead of AER
    LinkHealth n1, n2;
    n1.present = n2.present = true;
    n1.source = n2.source = "nvml";
    n1.linkKnown = n2.linkKnown = true;
    n1.replays = 7;
    n2.replays = 9;
    v = stopReasons(n1, n2);
    CHECK(v.stop.empty() && v.notes.size() == 1 && v.notes[0] == "PCIe replays +2");
    n2.replays = 17;  // +10: not a stop
    v = stopReasons(n1, n2, 10);
    CHECK(v.stop.empty() && v.notes.size() == 1 && v.notes[0] == "PCIe replays +10");
    n2.replays = 30;
    v = stopReasons(n1, n2, 10);
    CHECK(v.stop.size() == 1 && v.stop[0] == "PCIe replays +23 (more than 10)");
    n2.replays = -1;
    v = stopReasons(n1, n2);
    CHECK(v.stop.empty() && v.notes.size() == 1 && v.notes[0] == "PCIe replay counter not read");
    n2.replays = 9;
    n2.linkKnown = false;
    v = stopReasons(n1, n2);
    CHECK(v.notes.size() == 2 && v.notes[1] == "link state not read");
}

#ifndef _WIN32
// A /sys/bus/pci/devices layout: bus/<addr> -> devices/pci0000:00/<port>/<addr>.
void testSysfs(const fs::path& tmp) {
    const fs::path port = tmp / "sys/devices/pci0000:00/0000:00:1c.0";
    const fs::path gpu = port / kPci;
    const fs::path bus = tmp / "sys/bus/pci/devices";
    fs::create_directories(gpu);
    fs::create_directories(bus);
    fs::create_directory_symlink(fs::relative(gpu, bus), bus / kPci);
    put(gpu / "current_link_speed", "2.5 GT/s PCIe\n");
    put(gpu / "current_link_width", "4\n");
    put(gpu / "max_link_speed", "32.0 GT/s PCIe\n");  // the card can do Gen5 x16 ...
    put(gpu / "max_link_width", "16\n");
    put(port / "max_link_speed", "16.0 GT/s PCIe\n");  // ... the slot only Gen4 x4
    put(port / "max_link_width", "4\n");
    writeAer(gpu, 0, 0, 0);
    writeAer(port, 2, 0, 0);

    LinkState l;
    CHECK(readLinkAt(bus.string(), kPci, l) && l.curGen == 1 && l.curWidth == 4 && l.maxGen == 4 && l.maxWidth == 4);
    CHECK(!readLinkAt(bus.string(), kOther, l));
    CHECK(speedToGen("8.0 GT/s PCIe") == 3 && speedToGen("64.0 GT/s PCIe") == 6 && speedToGen("Unknown") == 0);

    int64_t t = 1000;
    SysfsHealth src(bus.string(), [&] { return t; });
    LinkHealth before, after;
    CHECK(src.read(kPci, before) && before.present && before.linkKnown && before.source == "sysfs");
    CHECK(before.readAtNs == 1000 && before.link.curGen == 1 && before.link.maxGen == 4);
    CHECK(before.device.correctable == 0 && before.upstream.correctable == 2 && before.upstream.fatal == 0);
    CHECK(before.replays == -1);
    // a run later: one correctable error on the port, the link at Gen4
    writeAer(port, 3, 0, 0);
    put(gpu / "current_link_speed", "16.0 GT/s PCIe\n");
    t = 2000;
    CHECK(src.read(kPci, after) && after.readAtNs == 2000 && after.link.curGen == 4);
    HealthVerdict v = stopReasons(before, after);
    CHECK(v.stop.empty() && v.notes.size() == 1 && v.notes[0] == "upstream port: correctable AER +1");
    writeAer(gpu, 0, 1, 0);
    CHECK(src.read(kPci, after));
    v = stopReasons(before, after);
    CHECK(v.stop.size() == 1 && v.stop[0] == "GPU: non-fatal AER +1");
    // the GPU falls off the bus
    fs::remove(bus / kPci);
    LinkHealth gone;
    CHECK(!src.read(kPci, gone) && !gone.present);
    v = stopReasons(before, gone);
    CHECK(v.stop.size() == 1 && v.stop[0] == "GPU gone (sysfs)");
    CHECK(src.describe().find("AER") != std::string::npos);
    // the platform's default source on Linux reads sysfs (no NVML)
    auto def = makeHealthSource(nullptr, 5'000'000'000);
    CHECK(def && def->describe().find("sysfs") == 0);
}
#endif

void testDynamicLibrary(const std::string& fake) {
    core::platform::DynamicLibrary lib;
    std::string err;
    CHECK(!lib.open({"o2g-no-such-library-1", "o2g-no-such-library-2"}, &err) && !lib.isOpen());
    CHECK(err.find("o2g-no-such-library-1") != std::string::npos && err.find("o2g-no-such-library-2") != std::string::npos);
    CHECK(!lib.open({}, &err) && err == "no library named");
    CHECK(lib.open({"o2g-no-such-library-1", fake}, &err) && lib.isOpen() && lib.path() == fake);
    CHECK(lib.symbol("nvmlInit_v2") != nullptr && lib.symbol("o2gNoSuchSymbol") == nullptr);
    lib.close();
    CHECK(!lib.isOpen() && lib.symbol("nvmlInit_v2") == nullptr && lib.path().empty());
}

struct FakeControl {
    core::platform::DynamicLibrary lib;  // the same library the Nvml under test loads
    void (*reset)() = nullptr;
    void (*failInit)(int) = nullptr;
    void (*set)(const char*, unsigned, unsigned, unsigned, unsigned, unsigned) = nullptr;
    void (*remove)(const char*) = nullptr;
    unsigned (*calls)(const char*) = nullptr;
    bool open(const std::string& path) {
        if (!lib.open({path})) return false;
        reset = reinterpret_cast<void (*)()>(lib.symbol("o2gFakeNvmlReset"));
        failInit = reinterpret_cast<void (*)(int)>(lib.symbol("o2gFakeNvmlFailInit"));
        set = reinterpret_cast<void (*)(const char*, unsigned, unsigned, unsigned, unsigned, unsigned)>(
            lib.symbol("o2gFakeNvmlSet"));
        remove = reinterpret_cast<void (*)(const char*)>(lib.symbol("o2gFakeNvmlRemove"));
        calls = reinterpret_cast<unsigned (*)(const char*)>(lib.symbol("o2gFakeNvmlCalls"));
        return reset && failInit && set && remove && calls;
    }
};

void testNvml(const std::string& fake) {
    FakeControl fc;
    CHECK(fc.open(fake));
    if (!fc.reset) return;
    fc.reset();

    {  // no library, a failing init
        Nvml none;
        CHECK(!none.load({"o2g-no-such-library"}) && !none.ok() && !none.error().empty());
        fc.failInit(1);
        Nvml bad;
        CHECK(!bad.load({fake}) && !bad.ok() && bad.error().find("nvmlInit_v2 failed") != std::string::npos);
        fc.failInit(0);
        CHECK(!defaultNvmlLibraries().empty());
    }

    fc.set(kBus, 1, 4, 4, 4, 7);
    Nvml nv;
    CHECK(nv.load({"o2g-no-such-library", fake}) && nv.ok());
    CHECK(nv.handle(kOther) == nullptr);  // not there
    void* d = nv.handle(kPci);
    CHECK(d != nullptr);
    LinkState l;
    int64_t replays = -1;
    CHECK(nv.link(d, l) && l.curGen == 1 && l.curWidth == 4 && l.maxGen == 4 && l.maxWidth == 4);
    CHECK(nv.replayCounter(d, replays) && replays == 7);
    uint64_t total = 0, freeB = 0, used = 0;
    int util = -1;
    double w = -1;
    int64_t tx = -1, rx = -1;
    CHECK(nv.memInfo(d, total, freeB, used) && used == (1ull << 30) && total == (16ull << 30));
    CHECK(nv.util(d, util) && util == 40);
    CHECK(nv.power(d, w) && w > 122.9 && w < 123.1);
    CHECK(nv.pcieTxRx(d, tx, rx) && tx == 1000 && rx == 2000);
    // every NVML function the wrapper called is counted, as the fake saw them
    // (the failed handle lookup of kOther reached no device)
    CHECK(nv.calls() == fc.calls(kBus) + 1);
    CHECK(fc.calls(kBus) == 11);

    // NvmlHealth: at most one read per GPU per interval, the old reading in between
    fc.reset();
    fc.set(kBus, 1, 4, 4, 4, 7);
    int64_t t = 0;
    const int64_t interval = 5'000'000'000;  // 5 s
    NvmlHealth h(nv, interval, [&] { return t; });
    LinkHealth a, b, c;
    CHECK(h.read(kPci, a) && a.present && a.source == "nvml" && a.linkKnown && a.replays == 7 && a.readAtNs == 0);
    CHECK(!a.device.known() && !a.upstream.known());
    const unsigned perRead = fc.calls(kBus);
    CHECK(perRead == 6);  // handle, 4 link values, replays
    fc.set(kBus, 4, 4, 4, 4, 9);
    t = 1'000'000'000;
    CHECK(h.read(kPci, b) && b.readAtNs == 0 && b.replays == 7);  // cached: no NVML call
    CHECK(fc.calls(kBus) == perRead);
    t = 4'999'999'999;
    CHECK(h.read(kPci, b) && fc.calls(kBus) == perRead);
    t = 5'000'000'000;
    CHECK(h.read(kPci, b) && b.readAtNs == t && b.replays == 9 && b.link.curGen == 4);
    CHECK(fc.calls(kBus) == 2 * perRead);
    HealthVerdict v = stopReasons(a, b);
    CHECK(v.stop.empty() && v.notes.size() == 1 && v.notes[0] == "PCIe replays +2");
    // 100 reads in one interval: one NVML read
    for (int i = 0; i < 100; ++i) {
        t += 10'000'000;
        h.read(kPci, c);
    }
    CHECK(fc.calls(kBus) == 2 * perRead);
    // the GPU disappears: seen at the next allowed read
    fc.remove(kBus);
    t += interval;
    CHECK(!h.read(kPci, c) && !c.present);
    v = stopReasons(b, c);
    CHECK(v.stop.size() == 1 && v.stop[0] == "GPU gone (nvml)");
    // another GPU has its own interval
    fc.set("000000ff:0b:00.0", 2, 8, 4, 8, 0);
    CHECK(h.read(kOther, c) && c.present && c.link.curWidth == 8);
    CHECK(h.describe().find("5000 ms") != std::string::npos);
#ifdef _WIN32
    auto def = makeHealthSource(&nv, interval);
    CHECK(def && def->describe().find("NVML") == 0);
    CHECK(!makeHealthSource(nullptr, interval));
#endif

    // GpuMonitor on the fake: no sysfs folder for this address, so the link
    // state comes from NVML; samples land in the CSV columns.
    fc.reset();
    fc.set(kBus, 3, 4, 4, 4, 0);
    {
        GpuMonitor mon;
        mon.start({kPci}, 10, true, {fake});  // never the system's NVML
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        mon.stop();
        auto s = mon.samples();
        CHECK(!s.empty());
        if (!s.empty())
            CHECK(s[0].gpu == 0 && s[0].util == 40 && s[0].memUsedMiB == 1024 && s[0].txKBs == 1000 && s[0].gen == 3 &&
                  s[0].width == 4 && s[0].powerW > 122.9);
        CHECK(mon.nvmlOk());
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <fake NVML library>\n", argv[0]);
        return 2;
    }
    const std::string fake = argv[1];
    std::error_code ec;
    const fs::path tmp = fs::temp_directory_path(ec) / ("o2g-health-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(tmp, ec);
    testAerParse(tmp);
    testVerdict();
#ifndef _WIN32
    testSysfs(tmp);
#endif
    testDynamicLibrary(fake);
    testNvml(fake);
    fs::remove_all(tmp, ec);
    std::printf("o2g_link_health_unit: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
