// Open2GPU P0 link test: the host -> GPU1 copy-in (src/copyin.h) on the test
// driver (layer/tests/fake_icd.cpp, EXEC mode: buffer copies move bytes,
// device-local memory has bytes but cannot be mapped). Runs in the GPU-free
// sandbox (layer/tests/run_loader_test.sh): the system Vulkan loader with only
// the test driver, no layer. SPDX-License-Identifier: MIT
//
// Checks: the options' and the size list's limits; copies through the second
// device's own memory come back intact (every checked copy) and every submit
// went to that device's queue, none to the first device; every object is
// freed; a driver that corrupts copies fails the check (and the run); a stop
// request ends the run; pacing; no check at --verify-every=0; refused options
// and host regions make no Vulkan object; GPU timestamps (the test driver's
// steady clock) per copy; the link reader asked at each submit and finish;
// copyin.json and copyin.csv; the stop-file list and the one-GPU refusal.
//
// usage: copyin_test [--write=<folder>]
//   --write: instead of the checks, run three sizes (40 copies each, GPU
//   timestamps, a stand-in link reader that says Gen2 for every 10th copy)
//   and write <folder>/copyin.json and copyin.csv, marked simulated: input
//   for an analysis tool's own test (copyin_analysis_check.sh).
#include "src/copyin.h"

#include <dlfcn.h>
#include <sys/mman.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int gChecks = 0, gFailed = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        gChecks++;                                                       \
        if (!(c)) {                                                      \
            gFailed++;                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        }                                                                \
    } while (0)

using namespace o2g::linktest;

struct Loader {
    void* lib = nullptr;
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    template <class T>
    T inst(VkInstance i, const char* n) const { return reinterpret_cast<T>(gipa(i, n)); }
};

struct HostBlock {
    void* p = nullptr;
    size_t n = 0;
    explicit HostBlock(size_t bytes) : n(bytes) {
        p = mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) p = nullptr;
    }
    ~HostBlock() {
        if (p) munmap(p, n);
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::string writeDir;
    if (argc == 2 && std::string(argv[1]).rfind("--write=", 0) == 0) writeDir = std::string(argv[1]).substr(8);
    if (argc > 2 || (argc == 2 && writeDir.empty())) {
        std::fprintf(stderr, "usage: copyin_test [--write=<folder>]\n");
        return 2;
    }
    // only the test driver, two "GPUs", copies that move bytes; no layer
    setenv("VK_DRIVER_FILES", O2G_FAKE_ICD_JSON, 1);
    for (const char* v : {"VK_ICD_FILENAMES", "VK_ADD_DRIVER_FILES", "VK_INSTANCE_LAYERS", "VK_LAYER_PATH",
                          "VK_ADD_LAYER_PATH", "VK_ADD_IMPLICIT_LAYER_PATH", "VK_IMPLICIT_LAYER_PATH",
                          "O2G_FAKE_ICD_CORRUPT", "O2G_FAKE_ICD_TIMESTAMPS", "O2G_FAKE_ICD_PCI", "O2G_FAKE_ICD_VENDOR"})
        unsetenv(v);
    setenv("VK_LOADER_LAYERS_DISABLE", "~all~", 1);
    setenv("XDG_DATA_DIRS", "/nonexistent", 1);
    setenv("XDG_CONFIG_DIRS", "/nonexistent", 1);
    setenv("O2G_FAKE_ICD_GPUS", "2", 1);
    setenv("O2G_FAKE_ICD_EXEC", "1", 1);
    setenv("O2G_FAKE_ICD_ROUTE", "1", 1);  // its memory types: device-local, and host (for imports)

    // options (no Vulkan)
    {
        CopyInOptions o;
        CHECK(checkCopyInOptions(o).empty());
        CHECK(o.bytes == 2560ull * 1440 * 4 && o.slots == 2 && o.verifyEvery == 32);
        auto bad = [](void (*f)(CopyInOptions&)) {
            CopyInOptions o;
            f(o);
            return !checkCopyInOptions(o).empty();
        };
        CHECK(bad([](CopyInOptions& o) { o.bytes = 4092; }));
        CHECK(bad([](CopyInOptions& o) { o.bytes = 4098; }));
        CHECK(bad([](CopyInOptions& o) { o.bytes = (64ull << 20) + 4; }));
        CHECK(!bad([](CopyInOptions& o) { o.bytes = 64ull << 20; }));
        CHECK(!bad([](CopyInOptions& o) { o.bytes = 4096; }));
        CHECK(bad([](CopyInOptions& o) { o.slots = 0; }));
        CHECK(bad([](CopyInOptions& o) { o.slots = 4; }));
        CHECK(!bad([](CopyInOptions& o) { o.slots = 3; }));
        CHECK(bad([](CopyInOptions& o) { o.seconds = 0; }));
        CHECK(bad([](CopyInOptions& o) { o.seconds = 20.5; }));
        CHECK(bad([](CopyInOptions& o) { o.seconds = -1; }));
        CHECK(!bad([](CopyInOptions& o) { o.seconds = 20; }));
        CHECK(bad([](CopyInOptions& o) { o.rateHz = -1; }));
        CHECK(bad([](CopyInOptions& o) { o.rateHz = 1001; }));
        CHECK(bad([](CopyInOptions& o) { o.verifyEvery = 1000001; }));
        CHECK(copyInStride(o, 4096) == 14745600);
        CHECK(copyInStride(o, 65536) == 14745600);         // 225 x 64 KiB
        CHECK(copyInStride(o, 1u << 20) == 15u << 20);     // rounded up to the alignment
        CHECK(copyInStride(o, 0) == 14745600);  // at least 4096
        CHECK(copyInHostBytes(o, 4096) == 4 * 14745600ull);
        // the pattern: a filled block checks clean; one changed word is 4 bad bytes at its offset
        std::string blk(8192, '\0');
        copyInFill(&blk[0], blk.size(), 7);
        int64_t first = 0;
        CHECK(copyInCheck(blk.data(), blk.size(), 7, &first) == 0 && first == -1);
        CHECK(copyInCheck(blk.data(), blk.size(), 8, &first) > 0 && first == 0);
        blk[4100] ^= 1;
        CHECK(copyInCheck(blk.data(), blk.size(), 7, &first) == 4 && first == 4100);
        // the device buffers' memory: VRAM the host cannot map before the BAR window; nothing else
        VkPhysicalDeviceMemoryProperties mp{};
        mp.memoryTypeCount = 4;
        mp.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        mp.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        mp.memoryTypes[2].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        mp.memoryTypes[3].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        CHECK(copyInDeviceMemType(mp, 0xF) == 2);
        CHECK(copyInDeviceMemType(mp, 0x8) == 3);
        CHECK(copyInDeviceMemType(mp, 0x3) == 1);   // only the BAR window allowed: that
        CHECK(copyInDeviceMemType(mp, 0x1) == ~0u); // no device-local type allowed
        // the size list
        std::vector<uint64_t> sz;
        CHECK(parseCopyInSizes("65536,1048576,14745600", 4, sz).empty() && sz.size() == 3 && sz[2] == 14745600);
        CHECK(parseCopyInSizes("4096", 20, sz).empty() && sz.size() == 1);
        CHECK(!parseCopyInSizes("4096,8192", 10.5, sz).empty());  // 21 s in all
        CHECK(parseCopyInSizes("4096,8192", 10, sz).empty());
        for (const char* t : {"", ",", "4096,", ",4096", "4096,,8192", "4096 ", "-4096", "4e3", "4095", "4098",
                              "67108868", "1234567890", "4096,8192,12288,16384,20480,24576,28672,32768,36864"})
            CHECK(!parseCopyInSizes(t, 1, sz).empty());
    }

// GCC 16 at -O2 warns -Wfree-nonheap-object ("operator delete called on pointer with nonzero offset")
// inside libstdc++'s vector destructor for the brace-list temporaries below. The code is correct: an
// ASan+UBSan build at the same -O2 runs these checks with no report. A compiler false positive, silenced
// for this block only (clang does not have this warning, hence the GCC guard).
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wfree-nonheap-object"
#endif
    // stop files (--stop-file=a,b) and the one-GPU refusal (no Vulkan)
    {
        using V = std::vector<std::string>;
        auto has = [](const std::string& t, const char* s) { return t.find(s) != std::string::npos; };
        CHECK(splitCopyInStopFiles("") == V{});
        CHECK(splitCopyInStopFiles("/t/GPU_STOP") == V{"/t/GPU_STOP"});
        CHECK((splitCopyInStopFiles("/t/GPU_STOP,/t/GPU1_IN_VM") == V{"/t/GPU_STOP", "/t/GPU1_IN_VM"}));
        CHECK((splitCopyInStopFiles(",/a,,/b,") == V{"/a", "/b"}));
        V asked;
        const V present = {"/t/GPU1_IN_VM"};
        auto exists = [&](const std::string& f) {
            asked.push_back(f);
            return std::find(present.begin(), present.end(), f) != present.end();
        };
        CHECK(firstCopyInStopFile({"/t/GPU_STOP", "/t/GPU1_IN_VM"}, exists) == "/t/GPU1_IN_VM");
        CHECK((asked == V{"/t/GPU_STOP", "/t/GPU1_IN_VM"}));  // a later file counts too, not only the first
        CHECK(firstCopyInStopFile({"/t/GPU1_IN_VM", "/t/GPU_STOP"}, exists) == "/t/GPU1_IN_VM");
        CHECK(firstCopyInStopFile({"/t/GPU_STOP"}, exists).empty());
        CHECK(firstCopyInStopFile({}, exists).empty());
        const std::string r = copyInGpuCountRefusal("need 2 GPUs, found 1");
        CHECK(r.rfind("refused: ", 0) == 0 && has(r, "fewer than two are visible") && has(r, "found 1"));
        CHECK(!copyInGpuCountRefusal("need 2 GPUs, found 0").empty());
        CHECK(copyInGpuCountRefusal("no GPU at PCI 0000:07:00.0").empty());  // another failure stays an error
        CHECK(copyInGpuCountRefusal("vkCreateInstance: VK_ERROR_INCOMPATIBLE_DRIVER").empty());
        CHECK(copyInGpuCountRefusal("").empty());
        // in the result: not ok, safety names the refusal
        CopyInRun one;
        one.sizes = {65536};
        one.refusal = r;
        CHECK(!copyInRunOk(one));
        CHECK(has(copyInJson(one), "\"safety\": {\"ok\": false, \"refusal\": \"refused: copyin copies into the second GPU"));
    }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

    Loader L;
    L.lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!L.lib) {
        std::printf("no Vulkan loader: skipped\n");
        return 77;
    }
    L.gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(L.lib, "vkGetInstanceProcAddr"));
    CHECK(L.gipa != nullptr);
    if (!L.gipa) return 1;
    auto createInstance = L.inst<PFN_vkCreateInstance>(VK_NULL_HANDLE, "vkCreateInstance");
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "copyin_test", 1, nullptr, 0, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app, 0, nullptr, 0, nullptr};
    VkInstance inst = VK_NULL_HANDLE;
    VkResult res = createInstance(&ici, nullptr, &inst);
    CHECK(res == VK_SUCCESS);
    if (res != VK_SUCCESS) return 1;
    auto enumPhys = L.inst<PFN_vkEnumeratePhysicalDevices>(inst, "vkEnumeratePhysicalDevices");
    auto memProps = L.inst<PFN_vkGetPhysicalDeviceMemoryProperties>(inst, "vkGetPhysicalDeviceMemoryProperties");
    auto qfProps = L.inst<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    auto createDevice = L.inst<PFN_vkCreateDevice>(inst, "vkCreateDevice");
    auto gdpa = L.inst<PFN_vkGetDeviceProcAddr>(inst, "vkGetDeviceProcAddr");
    auto destroyInstance = L.inst<PFN_vkDestroyInstance>(inst, "vkDestroyInstance");
    uint32_t np = 0;
    enumPhys(inst, &np, nullptr);
    CHECK(np == 2);
    if (np != 2) return 1;
    VkPhysicalDevice phys[2];
    enumPhys(inst, &np, phys);

    // a device on each "GPU" (creation order = the driver's device index); the copy runs on the second
    VkDevice dev[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    const char* exts[] = {"VK_EXT_external_memory_host"};
    float prio = 1.0f;
    for (int i = 0; i < 2; i++) {
        VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &prio};
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &q, 0, nullptr, 1, exts, nullptr};
        CHECK(createDevice(phys[i], &dci, nullptr, &dev[i]) == VK_SUCCESS);
    }
    if (!dev[0] || !dev[1]) return 1;
    void* icd = dlopen(O2G_FAKE_ICD_LIB, RTLD_NOW | RTLD_NOLOAD);
    CHECK(icd != nullptr);
    if (!icd) return 1;
    auto icdInt = [&](const char* sym) { return reinterpret_cast<int (*)()>(dlsym(icd, sym))(); };
    auto icdSubmits = reinterpret_cast<int (*)(int, int)>(dlsym(icd, "o2gFakeIcdQueueSubmits"));
    CHECK(icdSubmits != nullptr);

    CopyInVk v;
    CHECK(loadCopyInVk(v, gdpa, dev[1]).empty());
    CHECK(v.timing());
    CopyInDevice d;
    d.dev = dev[1];
    reinterpret_cast<PFN_vkGetDeviceQueue>(gdpa(dev[1], "vkGetDeviceQueue"))(dev[1], 0, 0, &d.queue);
    d.family = 0;
    memProps(phys[1], &d.mem);
    uint32_t nf = 1;
    VkQueueFamilyProperties qf{};
    qfProps(phys[1], &nf, &qf);
    d.timestampValidBits = qf.timestampValidBits;

    // GPU timestamps on the test driver (its steady clock, 1 ns): a second view of the same queue
    CopyInDevice dt = d;
    setenv("O2G_FAKE_ICD_TIMESTAMPS", "1", 1);
    qfProps(phys[1], &nf, &qf);
    dt.timestampValidBits = qf.timestampValidBits;
    dt.timestampPeriodNs = 1.0;
    unsetenv("O2G_FAKE_ICD_TIMESTAMPS");
    CHECK(dt.timestampValidBits == 64 && d.timestampValidBits == 0);

    if (!writeDir.empty()) {  // the analysis fixture (simulated)
        setenv("O2G_FAKE_ICD_TIMESTAMPS", "1", 1);
        CopyInRun run;
        run.sizes = {65536, 1u << 20, 4u << 20};
        run.options.slots = 1;  // one copy at a time: the reader's two asks (submit, finish) are one copy's
        run.options.seconds = 5;
        run.options.maxCopies = 40;
        run.options.verifyEvery = 8;
        run.simulated = true;
        run.linkRead = true;
        run.linkSource = "test stand-in: Gen4, Gen2 for every 10th copy (not a link)";
        run.linkWidth = 4;
        uint64_t asks = 0;
        for (uint64_t size : run.sizes) {
            CopyInOptions o = run.options;
            o.bytes = size;
            o.linkGen = [&asks] { return (asks++ / 2) % 10 == 9 ? 2 : 4; };  // two asks per copy
            HostBlock h(size_t(copyInHostBytes(o, 4096)));
            run.results.push_back(runCopyIn(v, dt, o, h.p, 4096));
        }
        unsetenv("O2G_FAKE_ICD_TIMESTAMPS");
        run.linkReads = asks;
        bool ok = copyInRunOk(run);
        for (const CopyInResult& r : run.results) ok = ok && r.copies == 40 && r.gpuMs.size() == 40;
        FILE* fj = std::fopen((writeDir + "/copyin.json").c_str(), "w");
        FILE* fc = std::fopen((writeDir + "/copyin.csv").c_str(), "w");
        if (fj) std::fputs(copyInJson(run).c_str(), fj), std::fclose(fj);
        if (fc) std::fputs(copyInCsv(run).c_str(), fc), std::fclose(fc);
        std::printf("wrote %s/copyin.json and copyin.csv (%s)\n", writeDir.c_str(), ok && fj && fc ? "ok" : "FAILED");
        auto destroyDevice = reinterpret_cast<PFN_vkDestroyDevice>(gdpa(dev[0], "vkDestroyDevice"));
        destroyDevice(dev[1], nullptr);
        destroyDevice(dev[0], nullptr);
        destroyInstance(inst, nullptr);
        return ok && fj && fc ? 0 : 1;
    }

    const int buffers0 = icdInt("o2gFakeIcdLiveBuffers"), memory0 = icdInt("o2gFakeIcdLiveMemory");
    const int fences0 = icdInt("o2gFakeIcdLiveFences"), pools0 = icdInt("o2gFakeIcdLivePools");
    const int cbs0 = icdInt("o2gFakeIcdLiveCommandBuffers");
    auto freedAll = [&] {
        return icdInt("o2gFakeIcdLiveBuffers") == buffers0 && icdInt("o2gFakeIcdLiveMemory") == memory0 &&
               icdInt("o2gFakeIcdLiveFences") == fences0 && icdInt("o2gFakeIcdLivePools") == pools0 &&
               icdInt("o2gFakeIcdLiveCommandBuffers") <= cbs0;
    };
    auto submits = [&](int devIndex) { return icdSubmits(devIndex, 0) + icdSubmits(devIndex, 1); };

    auto runWith = [&](CopyInOptions o, const CopyInDevice& on) {
        HostBlock h(size_t(copyInHostBytes(o, 4096)));
        CHECK(h.p != nullptr);
        CopyInResult r = runCopyIn(v, on, o, h.p, 4096);
        if (!r.error.empty()) std::printf("(run: %s)\n", r.error.c_str());
        return r;
    };

    // 1. 1 MiB copies, two in flight, every 4th checked
    {
        CopyInOptions o;
        o.bytes = 1u << 20;
        o.slots = 2;
        o.seconds = 20;
        o.maxCopies = 40;
        o.verifyEvery = 4;
        const int s1 = submits(1), s0 = submits(0), misuse = icdInt("o2gFakeIcdMisuse");
        CopyInResult r = runWith(o, d);
        CHECK(r.ok);
        CHECK(r.error.empty());
        CHECK(r.copies == 40);
        CHECK(r.verified == 10);
        CHECK(r.badCopies == 0 && r.badBytes == 0 && r.firstBadCopy == -1);
        CHECK(r.hostMemType == 1 && (r.hostMemFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT));
        CHECK(r.deviceMemType == 0 && r.deviceMemFlags == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        CHECK(!r.gpuTimed && r.gpuMs.empty() && r.gpuMissing == 0);
        CHECK(r.cpuMs.size() == 40);
        CHECK(r.wallSeconds > 0 && r.wallGBps > 0);
        CHECK(!r.stopped);
        CHECK(submits(1) - s1 == 40);  // every copy on the second device's queue
        CHECK(submits(0) == s0);       // none on the first
        CHECK(icdInt("o2gFakeIcdMisuse") == misuse);
        CHECK(freedAll());
    }
    // 2. a full frame's bytes, three in flight, every copy checked
    {
        CopyInOptions o;
        o.slots = 3;
        o.seconds = 20;
        o.maxCopies = 7;
        o.verifyEvery = 1;
        CopyInResult r = runWith(o, d);
        CHECK(r.ok && r.copies == 7 && r.verified == 7 && r.badCopies == 0);
        CHECK(freedAll());
    }
    // 3. a driver that corrupts copies: every checked copy fails, at its first byte
    {
        setenv("O2G_FAKE_ICD_CORRUPT", "1", 1);
        CopyInOptions o;
        o.bytes = 65536;
        o.seconds = 20;
        o.maxCopies = 12;
        o.verifyEvery = 3;
        CopyInResult r = runWith(o, d);
        unsetenv("O2G_FAKE_ICD_CORRUPT");
        CHECK(!r.ok);
        CHECK(r.copies == 12 && r.verified == 4);
        CHECK(r.badCopies == 4);
        CHECK(r.badBytes == 4 * 4);  // one word per copy (the upload's first byte flipped)
        CHECK(r.firstBadCopy == 0 && r.firstBadOffset == 0);
        CHECK(r.error.find("copy check failed: 4 of 4") == 0);
        CHECK(freedAll());
    }
    // 4. no checks
    {
        CopyInOptions o;
        o.bytes = 65536;
        o.seconds = 20;
        o.maxCopies = 10;
        o.verifyEvery = 0;
        CopyInResult r = runWith(o, d);
        CHECK(r.ok && r.copies == 10 && r.verified == 0);
    }
    // 5. a stop request: asked before copies 0, 16, 32, ...; true at the third ask
    {
        CopyInOptions o;
        o.bytes = 65536;
        o.seconds = 20;
        o.maxCopies = 1000;
        int asks = 0;
        o.stop = [&asks] { return ++asks == 3; };
        CopyInResult r = runWith(o, d);
        CHECK(!r.ok && r.stopped);
        CHECK(asks == 3);
        CHECK(r.copies == 32);
        CHECK(r.error.find("stopped") == 0);
        CHECK(freedAll());
    }
    // 6. paced: 10 copies at 200 per second take at least 9 intervals
    {
        CopyInOptions o;
        o.bytes = 65536;
        o.seconds = 20;
        o.maxCopies = 10;
        o.rateHz = 200;
        CopyInResult r = runWith(o, d);
        CHECK(r.ok && r.copies == 10);
        CHECK(r.wallSeconds >= 0.044);
    }
    // 7. the run length ends a run without a copy limit
    {
        CopyInOptions o;
        o.bytes = 65536;
        o.seconds = 0.2;
        CopyInResult r = runWith(o, d);
        CHECK(r.ok && r.copies > 0);
        CHECK(r.wallSeconds >= 0.19 && r.wallSeconds < 5);
    }
    // 8. refused: bad options, a host region that is missing or not aligned (no Vulkan object made)
    {
        const int b = icdInt("o2gFakeIcdLiveBuffers");
        CopyInOptions o;
        o.slots = 0;
        HostBlock h(1 << 20);
        CopyInResult r = runCopyIn(v, d, o, h.p, 4096);
        CHECK(!r.ok && r.error.find("slots") == 0 && r.copies == 0);
        CopyInOptions o2;
        o2.bytes = 65536;
        r = runCopyIn(v, d, o2, nullptr, 4096);
        CHECK(!r.ok && r.error.find("host region") == 0);
        r = runCopyIn(v, d, o2, static_cast<char*>(h.p) + 64, 4096);
        CHECK(!r.ok && r.error.find("host region") == 0);
        CHECK(icdInt("o2gFakeIcdLiveBuffers") == b);
    }
    // 9. the test driver's device-local memory has bytes but cannot be mapped (what the copy relies on)
    {
        auto alloc = reinterpret_cast<PFN_vkAllocateMemory>(gdpa(dev[1], "vkAllocateMemory"));
        auto mapMem = reinterpret_cast<PFN_vkMapMemory>(gdpa(dev[1], "vkMapMemory"));
        auto freeMem = reinterpret_cast<PFN_vkFreeMemory>(gdpa(dev[1], "vkFreeMemory"));
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, 65536, 0};
        VkDeviceMemory m = VK_NULL_HANDLE;
        CHECK(alloc(dev[1], &ai, nullptr, &m) == VK_SUCCESS);
        void* p = nullptr;
        CHECK(mapMem(dev[1], m, 0, VK_WHOLE_SIZE, 0, &p) == VK_ERROR_MEMORY_MAP_FAILED);
        freeMem(dev[1], m, nullptr);
    }

    // 10. GPU timestamps (the test driver's steady clock at the submit): one time per copy, the copy alone
    {
        setenv("O2G_FAKE_ICD_TIMESTAMPS", "1", 1);
        CopyInOptions o;
        o.bytes = 4u << 20;
        o.seconds = 20;
        o.maxCopies = 12;
        o.verifyEvery = 2;
        CopyInResult r = runWith(o, dt);
        unsetenv("O2G_FAKE_ICD_TIMESTAMPS");
        CHECK(r.ok && r.gpuTimed && r.gpuMissing == 0);
        CHECK(r.gpuMs.size() == 12 && r.recs.size() == 12);
        bool positive = true, belowCpu = true;
        for (const CopyInRec& c : r.recs) {
            positive = positive && c.gpuMs > 0;
            belowCpu = belowCpu && c.gpuMs <= c.cpuMs;
        }
        CHECK(positive);
        CHECK(belowCpu);  // the copy alone, inside submit -> fence seen
        CHECK(icdInt("o2gFakeIcdLiveQueryPools") == 0);
    }
    // 11. without the driver's timestamps on a timed queue: every copy counted as missing, none timed
    {
        CopyInOptions o;
        o.bytes = 65536;
        o.seconds = 20;
        o.maxCopies = 5;
        CopyInResult r = runWith(o, dt);  // the queue says 64 bits, the driver writes none
        CHECK(r.ok && r.gpuTimed && r.gpuMs.empty() && r.gpuMissing == 5);
    }
    // 12. the link reader: asked at each submit and each finish, kept per copy, in copy order
    {
        CopyInOptions o;
        o.bytes = 65536;
        o.seconds = 20;
        o.maxCopies = 6;
        o.slots = 1;
        int asks = 0;
        o.linkGen = [&asks] { return ++asks; };  // 1, 2, 3, ...: submit, then finish, per copy (one slot)
        CopyInResult r = runWith(o, d);
        CHECK(r.ok && asks == 12 && r.recs.size() == 6);
        bool order = true;
        for (size_t i = 0; i < r.recs.size(); i++)
            order = order && r.recs[i].rep == i && r.recs[i].genAtSubmit == int(2 * i + 1) && r.recs[i].genAfter == int(2 * i + 2);
        CHECK(order);
    }
    // 13. copyin.json and copyin.csv
    {
        CopyInRun run;
        run.sizes = {65536, 131072};
        run.options.seconds = 20;
        run.options.maxCopies = 4;
        run.options.verifyEvery = 2;
        for (uint64_t size : run.sizes) {
            CopyInOptions o = run.options;
            o.bytes = size;
            o.linkGen = [] { return 4; };
            run.results.push_back(runWith(o, d));
        }
        run.linkRead = true;
        run.linkSource = "stand-in";
        run.simulated = true;
        const std::string j = copyInJson(run), c = copyInCsv(run);
        auto has = [](const std::string& t, const char* s) { return t.find(s) != std::string::npos; };
        CHECK(has(j, "\"format\": \"o2g-copyin\",\n  \"version\": 1,\n  \"direction\": \"host_to_gpu1\""));
        CHECK(has(j, "\"simulated\": true"));
        CHECK(has(j, "\"ok\": true"));
        CHECK(has(j, "\"error\": null"));
        CHECK(has(j, "\"safety\": {\"ok\": true, \"refusal\": \"\"}"));
        CHECK(has(j, "\"nvml\": {\"gpu1_interval_ms\": 0, \"calls\": 0}"));
        CHECK(has(j, "\"sizes\": [65536, 131072]"));
        CHECK(has(j, "\"timing\": \"cpu\""));
        CHECK(has(j, "\"copies\": 8,"));
        CHECK(has(j, "\"verified\": 4,"));
        CHECK(has(j, "{\"bytes\": 131072, \"ok\": true, \"copies\": 4,"));
        CHECK(has(j, "\"device_mem_flags\": \"DEVICE_LOCAL\""));
        CHECK(has(j, "\"gpu_ms_p50\": null"));
        CHECK(c.rfind("rep,size_bytes,copy_ms,cpu_ms,gen_at_submit,gen_after_copy,checked,bad_bytes\n", 0) == 0);
        size_t lines = 0;
        for (char ch : c) lines += ch == '\n';
        CHECK(lines == 9);
        CHECK(has(c, "\n0,65536,,"));          // no GPU time: empty copy_ms
        CHECK(has(c, ",4,4,1,0\n"));             // generations, a checked copy, no bad bytes
        CHECK(has(c, "\n3,131072,,"));
        // a refused run: not ok, the refusal is the safety decision
        CopyInRun refused;
        refused.sizes = {65536};
        refused.refusal = "refused: the stop file exists";
        const std::string rj = copyInJson(refused);
        CHECK(has(rj, "\"ok\": false"));
        CHECK(has(rj, "\"safety\": {\"ok\": false, \"refusal\": \"refused: the stop file exists\"}"));
        CHECK(has(rj, "\"per_size\": []"));
        CHECK(copyInCsv(refused) == "rep,size_bytes,copy_ms,cpu_ms,gen_at_submit,gen_after_copy,checked,bad_bytes\n");
        // a stopped size: safety not ok
        CopyInRun stopped = run;
        stopped.results[1].stopped = true;
        stopped.results[1].ok = false;
        CHECK(has(copyInJson(stopped), "\"safety\": {\"ok\": false, \"refusal\": \"stopped during the run"));
        CHECK(!copyInRunOk(stopped));
        CopyInRun shortRun = run;
        shortRun.results.pop_back();  // a size that did not run
        CHECK(!copyInRunOk(shortRun));
    }

    auto destroyDevice = reinterpret_cast<PFN_vkDestroyDevice>(gdpa(dev[0], "vkDestroyDevice"));
    destroyDevice(dev[1], nullptr);
    destroyDevice(dev[0], nullptr);
    destroyInstance(inst, nullptr);
    std::printf("%d checks, %d failed\n", gChecks, gFailed);
    return gFailed ? 1 : 0;
}
