// Open2GPU layer: tests for the pure logic (gate, routing, swapchain book,
// twin plan). No Vulkan library, no GPU. SPDX-License-Identifier: MIT
#include "chain_copy.h"
#include "gate.h"
#include "json_dump.h"
#include "log_line.h"
#include "real_twin_gate.h"
#include "route_history.h"
#include "routing.h"
#include "swapchain_book.h"
#include "twin_content.h"
#include "frame_track.h"
#include "twin_plan.h"
#include "afr/logical_owners.h"  // core: the owner rule the other front ends use

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <thread>
#include <string>
#include <utility>
#include <vector>

using namespace o2g::layer;

namespace {
int gChecks = 0, gFailed = 0;
std::string gTest;
#define CHECK(cond)                                                                                      \
    do {                                                                                                 \
        ++gChecks;                                                                                       \
        if (!(cond)) {                                                                                   \
            ++gFailed;                                                                                   \
            std::fprintf(stderr, "FAIL [%s] %s:%d: %s\n", gTest.c_str(), __FILE__, __LINE__, #cond);     \
        }                                                                                                \
    } while (0)

Gate g(const char* afr, const char* disable, const char* hooks, const char* engine) {
    GateInput in;
    in.afr = afr;
    in.disable = disable;
    in.testHooks = hooks;
    in.engine = engine;
    return evaluateGate(in);
}

void testGateEnv() {
    gTest = "gate env";
    CHECK(g("1", nullptr, "1", "Unity") == Gate::On);
    CHECK(g(nullptr, nullptr, "1", "Unity") == Gate::OffNoEnv);
    for (const char* v : {"", "0", "true", "yes", "01", "1 ", " 1", "2"})
        CHECK(g(v, nullptr, "1", "Unity") == Gate::OffNoEnv);  // only exactly "1"
    CHECK(g("1", "1", "1", "Unity") == Gate::OffDisabled);
    CHECK(g("1", "0", "1", "Unity") == Gate::OffDisabled);  // any non-empty value disables, as in the loader
    CHECK(g("1", "", "1", "Unity") == Gate::On);            // empty does not
    CHECK(g("1", nullptr, nullptr, "Unity") == Gate::OffNoTestSwitch);
    for (const char* v : {"", "0", "true", "11"}) CHECK(g("1", nullptr, v, "Unity") == Gate::OffNoTestSwitch);
    // disable wins over everything, engine over the test switch
    CHECK(g("1", "1", "1", "DXVK") == Gate::OffDisabled);
    CHECK(g("1", nullptr, nullptr, "DXVK") == Gate::OffDxvk);
    CHECK(g("0", "1", "1", "DXVK") == Gate::OffNoEnv);
}

void testGateEngines() {
    gTest = "gate engine names";
    CHECK(g("1", nullptr, "1", "DXVK") == Gate::OffDxvk);
    CHECK(g("1", nullptr, "1", "vkd3d") == Gate::OffVkd3d);
    // Ordinary games, including names that only look like the two layers.
    const char* onNames[] = {
        nullptr, "", "Unity", "UnityEngine", "Unreal Engine", "UnrealEngine", "UE4", "UE5", "Source 2",
        "id Tech", "idTech", "Godot Engine", "CryEngine", "Frostbite", "REDengine", "Decima", "Bevy",
        "wgpu", "Vulkan Tutorial", "No Engine", "vkcube", "gamescope", "Zink", "ANGLE", "Wine",
        "dxvk", "Dxvk", "DXVK ", " DXVK", "DXVK-native", "DXVKX", "DXV", "DX",
        "VKD3D", "Vkd3d", "vkd3d-proton", "vkd3d ", "vkd3d_proton", "vkd3", "d3d12"};
    for (const char* n : onNames) {
        Gate r = g("1", nullptr, "1", n);
        if (r != Gate::On) std::fprintf(stderr, "  engine '%s' -> %s\n", n ? n : "(null)", gateName(r));
        CHECK(r == Gate::On);
    }
    // Same names without the test switch: loaded, pure pass-through.
    for (const char* n : onNames) CHECK(g("1", nullptr, nullptr, n) == Gate::OffNoTestSwitch);
    // A long name and one with a NUL in the middle compare by C string.
    std::string longName(4096, 'x');
    CHECK(g("1", nullptr, "1", longName.c_str()) == Gate::On);
    const char nulName[] = {'D', 'X', 'V', 'K', '\0', 'x', '\0'};
    CHECK(g("1", nullptr, "1", nulName) == Gate::OffDxvk);
    for (Gate x : {Gate::On, Gate::OffNoEnv, Gate::OffDisabled, Gate::OffNoTestSwitch, Gate::OffDxvk,
                   Gate::OffVkd3d})
        CHECK(std::string(gateName(x)) != "?");
}

void testRouting() {
    gTest = "routing";
    RoutingTable none(false);
    for (int f = 0; f < 6; ++f) {
        CHECK(none.recordSubmit(1) == Gpu::Gpu0);
        CHECK(none.target() == Gpu::Gpu0);
        none.recordPresent();
    }
    CHECK(none.counts().wouldGpu1 == 0 && none.counts().wouldGpu0 == 6 && none.counts().frame == 6);

    RoutingTable afr(true);
    // loading screen: many submits, no present -> all frame 0 -> GPU0
    for (int i = 0; i < 50; ++i) afr.recordSubmit(2);
    CHECK(afr.counts().wouldGpu0 == 50 && afr.counts().batches == 100);
    afr.recordPresent();
    CHECK(afr.target() == Gpu::Gpu1);
    afr.recordSubmit(1);
    afr.recordSubmit(0);  // fence-only submit follows the frame
    CHECK(afr.counts().wouldGpu1 == 2 && afr.counts().emptySubmits == 1);
    afr.recordPresent();
    CHECK(afr.target() == Gpu::Gpu0);
    // 1000 frames of 3 submits: half each way
    RoutingTable many(true);
    for (int f = 0; f < 1000; ++f) {
        for (int s = 0; s < 3; ++s) many.recordSubmit(1);
        many.recordPresent();
    }
    CHECK(many.counts().wouldGpu0 == 1500 && many.counts().wouldGpu1 == 1500);
    CHECK(many.counts().forwardedGpu0 == 3000);  // stub: everything still goes to GPU0
    CHECK(many.counts().submits == many.counts().wouldGpu0 + many.counts().wouldGpu1);
}

// The layer's frame rule is the core's owner rule at 1:1 with one warm-up frame
// (core/afr/logical_owners.h, docs/logical-owner-mode.md): frame 0 on GPU0, then N % 2. Without
// a twin every frame is GPU0's, as the core's broadcast owner.
void testOwnerRuleMatchesCore() {
    gTest = "routing: the layer's frame rule = the core's owners at 1:1";
    RoutingTable afr(true), none(false);
    o2g::core::FrameOwners owners(o2g::core::OwnerMode::Afr, {1, 1}, 1),
        logical(o2g::core::OwnerMode::Logical, {1, 1}, 1), bc(o2g::core::OwnerMode::Broadcast, {1, 1}, 1);
    o2g::core::FrameRouter router(2);
    int bad = 0;
    for (uint64_t f = 0; f < 1000; ++f) {
        owners.startFrame(f), logical.startFrame(f), bc.startFrame(f);
        const uint32_t layerGpu = afr.target() == Gpu::Gpu1 ? 1u : 0u;
        bad += layerGpu != owners.owner() || layerGpu != logical.owner() || layerGpu != router.deviceFor(f);
        bad += (none.target() == Gpu::Gpu1 ? 1u : 0u) != bc.owner();
        // the frame's actions go to its owner: the route the core gives for an action
        bad += owners.route(true) != (f == 0 ? o2g::core::kOnBoth : (layerGpu ? o2g::core::kOnGpu1 : o2g::core::kOnGpu0));
        afr.recordPresent();
        none.recordPresent();
    }
    CHECK(bad == 0);
    CHECK(afr.counts().frame == 1000);
}

void testSwapchainBook() {
    gTest = "swapchain book";
    SwapchainBook b;
    const uint64_t sc = 0x100, sc2 = 0x200;
    const uint64_t imgs[3] = {11, 12, 13};
    b.created(sc, 1920, 1080, 44, 3);
    b.images(sc, 3, imgs);
    CHECK(b.get(sc) && b.get(sc)->images.size() == 3 && b.get(sc)->width == 1920);
    // normal frames: acquire 0,1,2,0... present each
    for (uint32_t f = 0; f < 9; ++f) {
        b.acquired(sc, f % 3);
        CHECK(b.heldCount(sc) == 1);
        b.presented(sc, f % 3);
        CHECK(b.heldCount(sc) == 0);
    }
    CHECK(b.counts().anomalies == 0 && b.counts().acquires == 9 && b.counts().presents == 9);
    // two images held at once (allowed: the game may acquire ahead)
    b.acquired(sc, 0);
    b.acquired(sc, 1);
    CHECK(b.heldCount(sc) == 2 && b.counts().anomalies == 0);
    b.presented(sc, 0);
    b.presented(sc, 1);
    // odd sequences are counted, not fixed
    b.acquired(sc, 2);
    b.acquired(sc, 2);  // double acquire
    CHECK(b.counts().anomalies == 1);
    b.presented(sc, 2);
    b.presented(sc, 2);  // present of an image not held
    CHECK(b.counts().anomalies == 2);
    b.acquired(sc, 7);  // out of range
    b.presented(sc2, 0);  // unknown swapchain
    b.images(sc2, 3, imgs);
    CHECK(b.counts().anomalies == 5);
    // recreation with an old swapchain: both live until the old one is destroyed
    b.created(sc2, 2560, 1440, 44, 2);
    b.images(sc2, 2, imgs);
    CHECK(b.live() == 2 && b.totalImages() == 5);
    b.destroyed(sc);
    b.destroyed(sc);  // second destroy is ignored
    CHECK(b.live() == 1 && b.counts().destroyed == 1);
    // images before vkGetSwapchainImagesKHR: no list yet -> out of range
    b.created(0x300, 1, 1, 0, 2);
    uint64_t before = b.counts().anomalies;
    b.acquired(0x300, 0);
    CHECK(b.counts().anomalies == before + 1);
}

GpuDesc gpu(uint32_t vendor, uint32_t device, std::vector<std::string> ext) {
    GpuDesc d;
    d.vendorID = vendor;
    d.deviceID = device;
    d.extensions = std::move(ext);
    return d;
}

void testTwinPlan() {
    gTest = "twin plan";
    std::vector<std::string> full = {"VK_KHR_swapchain", "VK_EXT_external_memory_host",
                                     "VK_KHR_external_semaphore_fd"};
    // two identical GPUs, game on index 0
    TwinPlan p = planTwin({gpu(0x10de, 0x2c05, full), gpu(0x10de, 0x2c05, full)}, 0, {"VK_KHR_swapchain"});
    CHECK(p.planned && !p.created && p.twinIndex == 1);
    CHECK(p.requested.size() == 3 && p.requested[0] == "VK_KHR_swapchain");
    // game on index 1 -> twin 0
    p = planTwin({gpu(0x10de, 0x2c05, full), gpu(0x10de, 0x2c05, full)}, 1, {});
    CHECK(p.planned && p.twinIndex == 0);
    // only one GPU
    p = planTwin({gpu(0x10de, 0x2c05, full)}, 0, {});
    CHECK(!p.planned && p.note == "only one GPU");
    // a different model (e.g. integrated + discrete) is not a twin
    p = planTwin({gpu(0x10de, 0x2c05, full), gpu(0x1002, 0x164e, full)}, 0, {});
    CHECK(!p.planned && p.twinIndex == UINT32_MAX && p.note == "no second GPU of the same model");
    // same model, other one picked even with a third different GPU in between
    p = planTwin({gpu(0x10de, 0x2c05, full), gpu(0x1002, 0x164e, full), gpu(0x10de, 0x2c05, full)}, 0, {});
    CHECK(p.planned && p.twinIndex == 2);
    // twin lacks a game extension
    p = planTwin({gpu(0x10de, 0x2c05, full), gpu(0x10de, 0x2c05, {"VK_EXT_external_memory_host"})}, 0,
                 {"VK_KHR_swapchain"});
    CHECK(!p.planned && p.twinMissing.size() == 1 && p.twinMissing[0] == "VK_KHR_swapchain");
    // optional semaphore fd only when both have it; never "missing"
    p = planTwin({gpu(0x10de, 0x2c05, {"VK_EXT_external_memory_host"}),
                  gpu(0x10de, 0x2c05, full)}, 0, {});
    CHECK(p.planned && p.requested.size() == 1);
    // game GPU lacks the link extension
    p = planTwin({gpu(0x10de, 0x2c05, {"VK_KHR_swapchain"}), gpu(0x10de, 0x2c05, full)}, 0, {});
    CHECK(!p.planned && p.gameMissing.size() == 1);
    // duplicates in the game's list are requested once
    p = planTwin({gpu(1, 2, full), gpu(1, 2, full)}, 0,
                 {"VK_KHR_swapchain", "VK_KHR_swapchain", "VK_EXT_external_memory_host"});
    CHECK(p.requested.size() == 3);
    // game index out of range
    p = planTwin({gpu(1, 2, full)}, 5, {});
    CHECK(!p.planned && p.note == "game GPU not in the instance's list");
    p = planTwin({}, 0, {});
    CHECK(!p.planned);
}
void testVisibleGpus() {
    gTest = "visible GPUs";
    auto vis = [](std::vector<GpuDesc> g) { return visibleGpus(g); };
    using V = std::vector<uint32_t>;
    CHECK(vis({}) == V{});
    CHECK(vis({gpu(0x10de, 0x2c05, {})}) == V{0});
    CHECK(vis({gpu(0x10de, 0x2c05, {}), gpu(0x10de, 0x2c05, {})}) == (V{0}));        // the target PC: GPU1 hidden
    CHECK(vis({gpu(0x10de, 0x2c05, {}), gpu(0x1002, 0x164e, {})}) == (V{0, 1}));     // different models: both
    CHECK(vis({gpu(0x1002, 0x164e, {}), gpu(0x10de, 0x2c05, {}), gpu(0x10de, 0x2c05, {})}) == (V{0, 1}));
    CHECK(vis({gpu(0x10de, 0x2c05, {}), gpu(0x10de, 0x2c04, {}), gpu(0x10de, 0x2c05, {}),
               gpu(0x10de, 0x2c04, {})}) == (V{0, 1}));                               // two pairs: one of each
    CHECK(vis({gpu(0x10de, 1, {}), gpu(0x1002, 1, {})}) == (V{0, 1}));               // same device ID, other vendor
    CHECK(vis({gpu(1, 1, {}), gpu(1, 1, {}), gpu(1, 1, {})}) == V{0});
}

void testGameExtensions() {
    gTest = "game device extensions";
    using V = std::vector<std::string>;
    const std::string mh = "VK_EXT_external_memory_host", sf = "VK_KHR_external_semaphore_fd", sc = "VK_KHR_swapchain";
    GpuDesc full = gpu(0x10de, 0x2c05, {sc, mh, sf});
    auto run = [&](const GpuDesc& game, const GpuDesc& twin, const V& gameExt) {
        TwinPlan p = planTwin({game, twin}, 0, gameExt);
        return std::make_pair(p, gameDeviceExtensions(p, game, gameExt));
    };
    auto [p1, g1] = run(full, full, {sc});
    CHECK(p1.planned && (g1.names == V{sc, mh, sf}) && (g1.added == V{mh, sf}) && g1.missing.empty());
    CHECK(g1.names == p1.requested);  // the twin's list is the same
    for (auto& e : g1.names) CHECK(hasExt(full, e));
    // optional extension only when both GPUs report it
    auto [p2, g2] = run(gpu(0x10de, 0x2c05, {sc, mh}), full, {sc});
    CHECK((g2.names == V{sc, mh}) && (g2.added == V{mh}) && g2.names == p2.requested);
    auto [p3, g3] = run(full, gpu(0x10de, 0x2c05, {sc, mh}), {sc});
    CHECK((g3.names == V{sc, mh}) && g3.names == p3.requested);
    // the game already enables some: no duplicates, its order first
    auto [p4, g4] = run(full, full, {mh, sc});
    CHECK((g4.names == V{mh, sc, sf}) && (g4.added == V{sf}));
    auto [p5, g5] = run(full, full, {sf, sc, mh});
    CHECK((g5.names == V{sf, sc, mh}) && g5.added.empty());
    // no twin planned: the game's list as it is
    auto [p6, g6] = run(gpu(0x10de, 0x2c05, {sc}), full, {sc});
    CHECK(!p6.planned && (g6.names == V{sc}) && g6.added.empty());
    auto [p7, g7] = run(full, gpu(0x10de, 0x2c04, {sc, mh, sf}), {sc});
    CHECK(!p7.planned && (g7.names == V{sc}) && g7.added.empty());
    TwinPlan single = planTwin({full}, 0, {sc});
    CHECK((gameDeviceExtensions(single, full, {sc}).names == V{sc}));
    // a plan asking for something the game's GPU does not report: nothing added
    TwinPlan odd = p1;
    odd.requested.push_back("VK_KHR_not_reported");
    GameExtensions go = gameDeviceExtensions(odd, full, {sc});
    CHECK(go.missing == "VK_KHR_not_reported" && (go.names == V{sc}) && go.added.empty());
    // an empty game list
    auto [p8, g8] = run(full, full, {});
    CHECK((g8.names == V{mh, sf}) && (g8.added == V{mh, sf}));
}

void testChainCopy() {
    gTest = "chain copy";
    ChainCopy c;
    CHECK(c.copy(nullptr) && c.head() == nullptr && c.size() == 0);
    // game chain: features2 -> (loader struct) -> vulkan13 -> timeline
    VkPhysicalDeviceTimelineSemaphoreFeatures tl{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    tl.timelineSemaphore = VK_TRUE;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.pNext = &tl;
    f13.synchronization2 = VK_TRUE;
    VkBaseInStructure loaderStruct{VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO,
                                   reinterpret_cast<const VkBaseInStructure*>(&f13)};
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &loaderStruct};
    f2.features.samplerAnisotropy = VK_TRUE;
    CHECK(c.copy(&f2) && c.size() == 3);
    auto* a = static_cast<const VkPhysicalDeviceFeatures2*>(c.head());
    CHECK(a != &f2 && a->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 && a->features.samplerAnisotropy);
    auto* b = static_cast<const VkPhysicalDeviceVulkan13Features*>(a->pNext);  // loader struct skipped
    CHECK(b && b != &f13 && b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES && b->synchronization2);
    auto* t = static_cast<const VkPhysicalDeviceTimelineSemaphoreFeatures*>(b->pNext);
    CHECK(t && t != &tl && t->timelineSemaphore && t->pNext == nullptr);
    // the game's structs are untouched
    CHECK(f2.pNext == &loaderStruct && f13.pNext == &tl);
    // an unknown struct stops the copy and says which
    VkPhysicalDeviceRobustness2FeaturesEXT r2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    tl.pNext = &r2;
    std::string why;
    CHECK(!c.copy(&f2, &why) && c.head() == nullptr && c.size() == 0);
    CHECK(why == "struct sType " + std::to_string(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT) +
                     " in the game's device chain");
    // a device-group create info is not copied either
    VkDeviceGroupDeviceCreateInfo group{VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO};
    CHECK(!c.copy(&group, &why));
    tl.pNext = nullptr;
}

// ---- JSON dump (src/json_dump.h) ----------------------------------------------
// A small strict JSON reader for the test: objects, arrays, strings, unsigned
// integers, null. Flattens into "section.key" -> value (strings decoded, null
// as "null"; array elements as "key.0", "key.1", ..., the array itself as "[n]").
struct JsonReader {
    std::string s;  // a copy: readers are made from temporaries
    size_t i = 0;
    std::map<std::string, std::string> flat;
    bool ok = true;
    explicit JsonReader(const std::string& t) : s(t) {}
    bool eat(char c) {
        if (i < s.size() && s[i] == c) return ++i, true;
        return ok = false;
    }
    std::string str() {
        std::string out;
        if (!eat('"')) return out;
        while (i < s.size() && s[i] != '"') {
            unsigned char c = static_cast<unsigned char>(s[i++]);
            if (c < 0x20) return ok = false, out;  // raw control character
            if (c != '\\') { out += static_cast<char>(c); continue; }
            if (i >= s.size()) return ok = false, out;
            char e = s[i++];
            if (e == '"' || e == '\\' || e == '/') out += e;
            else if (e == 'n') out += '\n';
            else if (e == 'r') out += '\r';
            else if (e == 't') out += '\t';
            else if (e == 'u' && i + 4 <= s.size()) out += static_cast<char>(std::stoi(s.substr(i, 4), nullptr, 16)), i += 4;
            else return ok = false, out;
        }
        eat('"');
        return out;
    }
    void value(const std::string& path) {
        if (i >= s.size()) { ok = false; return; }
        if (s[i] == '{') {
            ++i;
            if (i < s.size() && s[i] == '}') { ++i; flat[path] = "{}"; return; }
            for (;;) {
                std::string k = str();
                if (!ok || !eat(':')) return;
                if (flat.count(path.empty() ? k : path + "." + k)) { ok = false; return; }  // duplicate key
                value(path.empty() ? k : path + "." + k);
                if (!ok) return;
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                eat('}');
                flat[path] = "{}";
                return;
            }
        }
        if (s[i] == '[') {
            ++i;
            size_t n = 0;
            if (i < s.size() && s[i] == ']') { ++i; flat[path] = "[0]"; return; }
            for (;;) {
                value(path + "." + std::to_string(n++));
                if (!ok) return;
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                eat(']');
                flat[path] = "[" + std::to_string(n) + "]";
                return;
            }
        }
        if (s[i] == '"') { flat[path] = str(); return; }
        if (!s.compare(i, 4, "null")) { i += 4; flat[path] = "null"; return; }
        size_t j = i;
        while (j < s.size() && s[j] >= '0' && s[j] <= '9') ++j;
        if (j == i || (s[i] == '0' && j > i + 1)) { ok = false; return; }
        flat[path] = s.substr(i, j - i);
        i = j;
    }
    bool parse() {
        value("");
        return ok && i == s.size();
    }
};

// Bytes of a struct not covered by the listed fields must be padding only:
// each gap smaller than 8 bytes.
template <class T>
bool gapsArePadding(const std::vector<std::pair<size_t, size_t>>& fields) {
    std::vector<bool> covered(sizeof(T), false);
    for (auto [off, n] : fields)
        for (size_t k = 0; k < n; ++k) covered[off + k] = true;
    size_t gap = 0;
    for (bool c : covered) {
        gap = c ? 0 : gap + 1;
        if (gap >= 8) return false;
    }
    return true;
}

void testJsonDump() {
    gTest = "json dump";
    // A new field changes these sizes: add it to src/json_dump.h's lists, then here.
    static_assert(sizeof(O2gAfrLayerCounters) == 7 * 8 + 192, "O2gAfrLayerCounters changed: update json_dump.h");
    static_assert(sizeof(O2gAfrInstanceInfo) == 7 * 4, "O2gAfrInstanceInfo changed: update json_dump.h");
    static_assert(sizeof(O2gAfrDeviceInfo) == 13 * 4 + 4 + 11 * 8 + 2 * 4 + 14 * 8 + 128 + 256,
                  "O2gAfrDeviceInfo changed: update json_dump.h");
    std::vector<std::pair<size_t, size_t>> fc, fi, fd;
#define O2G_X(f) fc.emplace_back(offsetof(O2gAfrLayerCounters, f), sizeof(O2gAfrLayerCounters::f));
    O2G_DUMP_COUNTERS(O2G_X)
#undef O2G_X
    fc.emplace_back(offsetof(O2gAfrLayerCounters, lastTeardown), sizeof(O2gAfrLayerCounters::lastTeardown));
#define O2G_X(f) fi.emplace_back(offsetof(O2gAfrInstanceInfo, f), sizeof(O2gAfrInstanceInfo::f));
    O2G_DUMP_INSTANCE(O2G_X)
#undef O2G_X
#define O2G_X(f) fd.emplace_back(offsetof(O2gAfrDeviceInfo, f), sizeof(O2gAfrDeviceInfo::f));
    O2G_DUMP_DEVICE(O2G_X)
#undef O2G_X
    fd.emplace_back(offsetof(O2gAfrDeviceInfo, routeNote), sizeof(O2gAfrDeviceInfo::routeNote));
    fd.emplace_back(offsetof(O2gAfrDeviceInfo, twinNote), sizeof(O2gAfrDeviceInfo::twinNote));
    CHECK(gapsArePadding<O2gAfrLayerCounters>(fc));
    CHECK(gapsArePadding<O2gAfrInstanceInfo>(fi));
    CHECK(gapsArePadding<O2gAfrDeviceInfo>(fd));

    // every listed field gets its own value, and comes back under its name
    O2gAfrLayerCounters c{};
    O2gAfrInstanceInfo ii{};
    O2gAfrDeviceInfo di{};
    uint64_t v = 1000;
    std::map<std::string, std::string> want;
#define O2G_X(f) c.f = v; want["counters." #f] = std::to_string(v++);
    O2G_DUMP_COUNTERS(O2G_X)
#undef O2G_X
#define O2G_X(f) ii.f = static_cast<uint32_t>(v); want["instance." #f] = std::to_string(v++);
    O2G_DUMP_INSTANCE(O2G_X)
#undef O2G_X
#define O2G_X(f) di.f = v; want["device." #f] = std::to_string(v++);
    O2G_DUMP_DEVICE(O2G_X)
#undef O2G_X
    // the largest values, and names for known gates / route states
    di.linkCopies = UINT64_MAX;
    want["device.linkCopies"] = "18446744073709551615";
    ii.gate = 3;
    want["instance.gate"] = "3";
    di.gate = 0;
    want["device.gate"] = "0";
    di.routeState = 1;
    want["device.routeState"] = "1";
    // strings: quotes, backslash, control characters, UTF-8, and a field with no NUL
    std::strcpy(c.lastTeardown, "drain link, presenter");
    std::strcpy(di.routeNote, "say \"hi\" \\ tab\there\nnew \x01 end \xc3\xa9");
    std::memset(di.twinNote, 'x', sizeof di.twinNote);  // full, no NUL: stops at the field's end

    std::string j = o2g::layer::dumpJson(c, &ii, &di);
    JsonReader r(j);
    CHECK(r.parse());
    CHECK(j.find('\n') == std::string::npos);  // one line
    for (auto& [k, val] : want) {
        auto it = r.flat.find(k);
        bool same = it != r.flat.end() && it->second == val;
        if (!same) std::fprintf(stderr, "  %s: want %s got %s\n", k.c_str(), val.c_str(),
                                it == r.flat.end() ? "(missing)" : it->second.c_str());
        CHECK(same);
    }
    CHECK(r.flat["format"] == "o2g-afr-layer-dump" && r.flat["version"] == "1");
    CHECK(r.flat["counters.lastTeardown"] == "drain link, presenter");
    CHECK(r.flat["instance.gateName"] == "off: no OPEN2GPU_AFR_TEST_HOOKS=1");
    CHECK(r.flat["device.gateName"] == "on" && r.flat["device.routeStateName"] == "on");
    CHECK(r.flat["device.routeNote"] == std::string("say \"hi\" \\ tab\there\nnew \x01 end \xc3\xa9"));
    CHECK(r.flat["device.twinNote"] == std::string(sizeof di.twinNote, 'x'));
    // every key in the output is one we know (no stray or duplicate field)
    size_t keys = 0;
    for (auto& [k, val] : r.flat) keys += val != "{}" && !k.empty();
    const size_t listed = 7 + 7 + 40;
    CHECK(keys == 2 + listed + 1 + 1 + 4);  // format+version, fields, lastTeardown, instance gateName, device's 4 strings

    // unknown names, and the sections left out
    di.routeState = 9;
    ii.gate = 77;
    JsonReader r2(o2g::layer::dumpJson(c, &ii, &di));
    CHECK(r2.parse() && r2.flat["device.routeStateName"] == "?" && r2.flat["instance.gateName"] == "?");
    JsonReader r3(o2g::layer::dumpJson(c, nullptr, nullptr));
    CHECK(r3.parse() && r3.flat["instance"] == "null" && r3.flat["device"] == "null" &&
          r3.flat["counters.presents"] == want["counters.presents"]);

    // snprintf-style copy: length first, truncation keeps a NUL
    std::string full = o2g::layer::dumpJson(c, nullptr, nullptr);
    CHECK(o2g::layer::copyOut(full, nullptr, 0) == full.size());
    char small[16];
    std::memset(small, '#', sizeof small);
    CHECK(o2g::layer::copyOut(full, small, sizeof small) == full.size());
    CHECK(small[15] == 0 && std::string(small) == full.substr(0, 15));
    std::vector<char> big(full.size() + 1, '#');
    CHECK(o2g::layer::copyOut(full, big.data(), big.size()) == full.size() && std::string(big.data()) == full);
    char one = '#';
    CHECK(o2g::layer::copyOut(full, &one, 1) == full.size() && one == 0);

    // the route history: absent without one (a layer from before it), at the device section's end with one
    gTest = "json dump: route history";
    static_assert(sizeof(O2gAfrRouteChange) == 16 && sizeof(O2gAfrRouteHistory) == 4 * 4 + 8 + 2 * 4 + 16 * 16,
                  "O2gAfrRouteHistory changed: update json_dump.h");
    di.routeState = 2;
    CHECK(o2g::layer::dumpJson(c, &ii, &di).find("routeState" "Initial") == std::string::npos);
    O2gAfrRouteHistory h{};
    h.initial = 1;
    h.min = 1;
    h.max = 3;
    h.current = 3;
    h.changes = 18;  // more than are kept
    h.kept = 16;
    for (uint32_t k = 0; k < 16; ++k) h.first[k] = O2gAfrRouteChange{100 + k, k % 2 ? 2u : 1u, k == 15 ? 3u : (k % 2 ? 1u : 2u)};
    h.first[0].frame = UINT64_MAX;
    std::string jh = o2g::layer::dumpJson(c, &ii, &di, &h);
    JsonReader rh(jh);
    CHECK(rh.parse());
    CHECK(rh.flat["device.routeStateInitial"] == "1" && rh.flat["device.routeStateMin"] == "1" &&
          rh.flat["device.routeStateMax"] == "3" && rh.flat["device.routeStateChanges"] == "18" &&
          rh.flat["device.routeChangesDropped"] == "2" && rh.flat["device.routeChanges"] == "[16]");
    CHECK(rh.flat["device.routeChanges.0.frame"] == "18446744073709551615");
    CHECK(rh.flat["device.routeChanges.1.frame"] == "101" && rh.flat["device.routeChanges.1.from"] == "2" &&
          rh.flat["device.routeChanges.1.fromName"] == "gpu0 only" && rh.flat["device.routeChanges.1.to"] == "1" &&
          rh.flat["device.routeChanges.1.toName"] == "on");
    CHECK(rh.flat["device.routeChanges.15.to"] == "3" && rh.flat["device.routeChanges.15.toName"] == "lost");
    CHECK(rh.flat.count("device.routeChanges.16.frame") == 0);
    CHECK(jh.size() > 3 && jh.compare(jh.size() - 3, 3, "]}}") == 0);  // the device section's last key
    CHECK(jh.find("\"twinNote\"") < jh.find("\"routeStateInitial\""));
    // the history only adds its own keys (6, and per change the object and its 5 fields): every other one is as without it
    JsonReader base(o2g::layer::dumpJson(c, &ii, &di));
    CHECK(base.parse());
    size_t added = 0;
    for (auto& [k, val] : rh.flat) {
        auto it = base.flat.find(k);
        if (it == base.flat.end()) {
            ++added;
            CHECK(k.rfind("device.route", 0) == 0);
        } else {
            CHECK(it->second == val);
        }
    }
    CHECK(added == 6 + 16 * 6 && rh.flat.size() == base.flat.size() + added);
    // none kept, and a count that says more were kept than exist (clamped, never read past the array)
    h = O2gAfrRouteHistory{};
    JsonReader r0(o2g::layer::dumpJson(c, &ii, &di, &h));
    CHECK(r0.parse() && r0.flat["device.routeChanges"] == "[0]" && r0.flat["device.routeStateChanges"] == "0" &&
          r0.flat["device.routeChangesDropped"] == "0");
    h.kept = 99;
    h.changes = 5;
    JsonReader r9(o2g::layer::dumpJson(c, &ii, &di, &h));
    CHECK(r9.parse() && r9.flat["device.routeChanges"] == "[16]" && r9.flat["device.routeChangesDropped"] == "0");
    // no device: no history either
    JsonReader rn(o2g::layer::dumpJson(c, &ii, nullptr, &h));
    CHECK(rn.parse() && rn.flat["device"] == "null");

    // the source commit closes the dump when given, absent otherwise
    gTest = "json dump: build commit";
    CHECK(o2g::layer::dumpJson(c, &ii, &di).find("\"build\"") == std::string::npos);
    const std::string jc = o2g::layer::dumpJson(c, &ii, &di, &h, "0123abc-dirty");
    JsonReader rc(jc);
    CHECK(rc.parse() && rc.flat["build.commit"] == "0123abc-dirty" && rc.flat["device.routeStateMin"] == "0");
    const std::string tail = ",\"build\":{\"commit\":\"0123abc-dirty\"}}";
    CHECK(jc.size() > tail.size() && jc.compare(jc.size() - tail.size(), tail.size(), tail) == 0);
    JsonReader rq(o2g::layer::dumpJson(c, nullptr, nullptr, nullptr, "a\"b"));
    CHECK(rq.parse() && rq.flat["build.commit"] == "a\"b" && rq.flat["device"] == "null");

    // the content slice: last in the device section when given, absent otherwise
    gTest = "json dump: content";
    CHECK(o2g::layer::dumpJson(c, &ii, &di, &h).find("\"content\"") == std::string::npos);
    O2gAfrContentInfo ci{};
    ci.enabled = 1;
    ci.cmdsReplayed = 132;
    ci.cmdsBlocked = 11;
    ci.imagesMirrored = 3;
    ci.imagesNotMirrored = 4;
    ci.memoryMirrored = 5;
    ci.memoryNotMirrored = 6;
    ci.liveTwinImages = 7;
    ci.liveTwinMemory = 8;
    ci.buffersMirrored = 9;
    ci.buffersNotMirrored = 10;
    ci.memoryShared = 12;
    ci.liveTwinBuffers = 13;
    static_assert(sizeof(O2gAfrContentInfo) == 2 * 4 + 8 * 8 + 160 + 4 * 8, "O2gAfrContentInfo changed: update json_dump.h");
    std::snprintf(ci.note, sizeof ci.note, "on; \"q\"\n");
    const std::string jt = o2g::layer::dumpJson(c, &ii, &di, &h, "abc", &ci);
    JsonReader rt(jt);
    CHECK(rt.parse() && rt.flat["device.content.enabled"] == "1" && rt.flat["device.content.cmdsReplayed"] == "132" &&
          rt.flat["device.content.cmdsBlocked"] == "11" && rt.flat["device.content.imagesMirrored"] == "3" &&
          rt.flat["device.content.imagesNotMirrored"] == "4" && rt.flat["device.content.memoryMirrored"] == "5" &&
          rt.flat["device.content.memoryNotMirrored"] == "6" && rt.flat["device.content.liveTwinImages"] == "7" &&
          rt.flat["device.content.liveTwinMemory"] == "8" && rt.flat["device.content.buffersMirrored"] == "9" &&
          rt.flat["device.content.buffersNotMirrored"] == "10" && rt.flat["device.content.memoryShared"] == "12" &&
          rt.flat["device.content.liveTwinBuffers"] == "13" && rt.flat["device.content.note"] == "on; \"q\"\n" &&
          rt.flat["build.commit"] == "abc");
    CHECK(jt.find("],\"content\":{\"enabled\":1,\"cmdsReplayed\":132,") != std::string::npos &&
          jt.find("\"content\"") > jt.find("\"routeChanges\""));  // after the route history
    std::memset(ci.note, 'x', sizeof ci.note);  // no terminator: the dump stops at the field's end
    JsonReader rx(o2g::layer::dumpJson(c, &ii, &di, &h, nullptr, &ci));
    CHECK(rx.parse() && rx.flat["device.content.note"] == std::string(sizeof ci.note, 'x'));
    // no device: no content section either
    JsonReader rnc(o2g::layer::dumpJson(c, &ii, nullptr, &h, nullptr, &ci));
    CHECK(rnc.parse() && rnc.flat["device"] == "null" && rnc.flat.count("device.content.enabled") == 0);

    // per-frame routing: after the content section, every field, absent when not given
    gTest = "json dump: frames";
    static_assert(sizeof(O2gAfrFrameInfo) == 13 * 8, "O2gAfrFrameInfo changed: update json_dump.h");
    CHECK(o2g::layer::dumpJson(c, &ii, &di, &h, nullptr, &ci).find("\"frames\"") == std::string::npos);
    O2gAfrFrameInfo fr{};
    uint64_t fv = 100;
    std::vector<std::pair<std::string, uint64_t>> fwant;
#define O2G_X(k) fr.k = ++fv, fwant.emplace_back(#k, fv);
    O2G_DUMP_FRAMES(O2G_X)
#undef O2G_X
    CHECK(fwant.size() == sizeof fr / 8);  // every field is listed
    const std::string jf = o2g::layer::dumpJson(c, &ii, &di, &h, "abc", &ci, &fr);
    JsonReader rf(jf);
    CHECK(rf.parse());
    for (auto& [k, x] : fwant) CHECK(rf.flat["device.frames." + k] == std::to_string(x));
    CHECK(jf.find("\"frames\":{\"framesGpu1\":101,") != std::string::npos && jf.find("\"frames\"") > jf.find("\"content\""));
    JsonReader rfo(o2g::layer::dumpJson(c, &ii, &di, nullptr, nullptr, nullptr, &fr));  // frames without content
    CHECK(rfo.parse() && rfo.flat["device.frames.imagesKept"] == "111" && rfo.flat.count("device.content.enabled") == 0);
    JsonReader rfn(o2g::layer::dumpJson(c, &ii, nullptr, &h, nullptr, &ci, &fr));
    CHECK(rfn.parse() && rfn.flat["device"] == "null" && rfn.flat.count("device.frames.framesGpu1") == 0);
}

// src/frame_track.h: which GPU holds an image's contents, what lives across
// frames, and where each submit of a frame runs.
void testFrameTrack() {
    using namespace o2g::layer;
    gTest = "frame track: contents";
    auto cu = [](std::vector<ImageUse> u, bool unknown = false) {
        CmdUses c;
        c.uses = std::move(u);
        c.unknownWrites = unknown;
        return c;
    };
    const uint64_t A = 0xA, B = 0xB, C = 0xC;
    ContentTracker t;
    CmdUses readA = cu({{A, Use::Read}}), writeA = cu({{A, Use::Write}}), modA = cu({{A, Use::Modify}});
    CHECK(t.stale(0, {&readA}) == 0 && t.stale(1, {&readA}) == 0);  // never written: undefined on both
    t.ran(1, {&writeA});                                               // GPU0 only
    CHECK(t.stale(1, {&readA}) == A && t.stale(0, {&readA}) == 0);
    CHECK(t.stale(1, {&modA}) == A);                                   // a partial write keeps old texels
    CmdUses discardThenRead = cu({{A, Use::Discard}, {A, Use::Read}});
    CHECK(t.stale(1, {&discardThenRead}) == 0);                        // discarded first: nothing old is read
    CHECK(t.stale(1, {&writeA, &readA}) == 0);                         // written earlier in the same walk
    CHECK(t.stale(1, {&modA, &readA}) == A);
    CHECK(t.stale(1, {nullptr, &readA}) == A);
    t.ran(3, {&writeA});                                               // both
    CHECK(t.stale(1, {&readA}) == 0 && t.stale(0, {&readA}) == 0);
    t.ran(2, {&modA});                                                 // GPU1 only
    CHECK(t.stale(0, {&readA}) == A && t.stale(1, {&readA}) == 0);
    t.ran(1, {&readA});                                                // a read changes nothing
    CHECK(t.stale(0, {&readA}) == A);
    // a command the layer cannot see, on GPU0 only: every image's GPU1 copy is out of date
    CmdUses writeB = cu({{B, Use::Write}}), readB = cu({{B, Use::Read}}), unknown = cu({}, true);
    t.ran(3, {&writeA, &writeB});
    t.ran(1, {&unknown});
    CHECK(t.stale(1, {&readA}) == A && t.stale(1, {&readB}) == B && t.stale(0, {&readA, &readB}) == 0);
    t.ran(3, {&unknown});  // on both: nothing out of date
    t.ran(3, {&writeA, &writeB});
    CHECK(t.stale(1, {&readA, &readB}) == 0);
    t.ran(2, {&unknown});  // GPU1 only: GPU0's copies
    CHECK(t.stale(0, {&readB}) == B && t.stale(1, {&readB}) == 0);

    gTest = "frame track: what lives across frames";
    ContentTracker k;
    CmdUses frameLocal = cu({{A, Use::Discard}, {A, Use::Write}, {A, Use::Read}});
    CmdUses asset = cu({{B, Use::Read}}), upload = cu({{B, Use::Discard}, {B, Use::Write}});
    CHECK(k.wantsBoth(0, {&frameLocal}, true) && k.wantsBoth(1, {&readA}, true));  // warm-up: everything
    CHECK(!k.wantsBoth(0, {&frameLocal}, false));  // GPU0 frame, unknown image: GPU1's misses are caught later
    CHECK(k.wantsBoth(1, {&frameLocal}, false));   // GPU1 frame, unknown image: GPU0 must not miss it
    CHECK(!k.wantsBoth(1, {&asset}, false));       // reads only
    k.ran(3, {&frameLocal, &upload});
    k.endFrame();
    CHECK(k.find(A) && k.find(A)->localFrames == 1 && !k.find(A)->kept);
    CHECK(k.find(B) && k.find(B)->localFrames == 1 && !k.find(B)->kept);
    CHECK(!k.wantsBoth(1, {&frameLocal}, false));  // A is seen to be per-frame now
    k.ran(1, {&asset});
    k.endFrame();
    CHECK(k.find(B)->kept && k.keptCount() == 1 && k.tracked() == 2);  // B was read before written in a frame
    CHECK(k.wantsBoth(0, {&upload}, false) && k.wantsBoth(1, {&upload}, false));  // its writes reach both
    CHECK(!k.wantsBoth(0, {&asset}, false));
    k.endFrame();  // nothing used: nothing learned
    CHECK(k.find(A)->localFrames == 1);
    CmdUses modC = cu({{C, Use::Modify}});
    k.ran(1, {&modC});
    k.endFrame();
    CHECK(k.find(C)->kept);  // a partial write first: the old texels live on
    k.markKept(A);
    CHECK(k.find(A)->kept && k.wantsBoth(0, {&frameLocal}, false));
    k.forget(A);
    CHECK(!k.find(A) && k.validOn(1, A) && k.tracked() == 2);

    gTest = "frame track: where a submit runs";
    auto choose = [](uint32_t target, int8_t frameGpu, bool ok, bool stale, bool both, bool catchUp = true) {
        SubmitFacts f;
        f.target = target, f.frameGpu = frameGpu, f.twinsOk = ok, f.staleGpu1 = stale, f.both = both,
        f.catchUpOk = catchUp;
        return chooseSubmit(f);
    };
    SubmitChoice c = choose(1, -1, true, false, false);
    CHECK(c.mask == 2 && c.frameGpu == 1 && !c.fallback && !c.moved && !c.held);
    c = choose(1, -1, false, false, false);  // GPU1's first submit cannot run there: the frame is GPU0's
    CHECK(c.mask == 1 && c.frameGpu == 0 && c.fallback && !c.moved && !c.split);
    c = choose(1, -1, true, true, false);  // reads what GPU1 does not have
    CHECK(c.mask == 1 && c.frameGpu == 0 && c.fallback);
    c = choose(1, 1, true, false, false);  // later submit of a GPU1 frame
    CHECK(c.mask == 2 && c.frameGpu == 1);
    c = choose(1, 1, false, false, false);  // a later one GPU1 cannot run: the frame moves
    CHECK(c.mask == 1 && c.frameGpu == 0 && c.moved && !c.split && c.fallback);
    c = choose(1, 1, true, true, true);
    CHECK(c.mask == 1 && c.moved);
    c = choose(1, 1, false, false, false, false);  // ... but its command buffers changed: split
    CHECK(c.mask == 1 && c.frameGpu == 0 && c.split && !c.moved);
    c = choose(1, 0, true, false, false);  // a GPU0 frame keeps the rest on GPU0
    CHECK(c.mask == 1 && c.frameGpu == 0 && c.held && c.fallback);
    c = choose(1, 0, true, false, true);  // ... a broadcast still reaches GPU1
    CHECK(c.mask == 3 && c.frameGpu == 0 && c.held);
    c = choose(0, -1, true, false, false);
    CHECK(c.mask == 1 && c.frameGpu == 0 && !c.fallback && !c.held);
    c = choose(0, -1, true, false, true);
    CHECK(c.mask == 3 && c.frameGpu == 0);
    c = choose(0, -1, false, false, true);  // no twins: no broadcast
    CHECK(c.mask == 1);
    c = choose(0, -1, true, true, true);  // GPU1 cannot run it: no broadcast
    CHECK(c.mask == 1);
    c = choose(1, -1, true, false, true);
    CHECK(c.mask == 3 && c.frameGpu == 1);
    c = choose(0, 1, true, false, false);  // the frame's GPU wins over the rule (not reached: a present resets it)
    CHECK(c.mask == 2 && c.frameGpu == 1);
}

// twinMemoryType and ContentBook (src/twin_content.h): the twin's memory
// type for a game allocation, and why a game image has no twin.
void testTwinContent() {
    gTest = "twin content: memory types";
    VkPhysicalDeviceMemoryProperties a{}, b{};
    a.memoryTypeCount = 3;
    a.memoryTypes[0] = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0};
    a.memoryTypes[1] = {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1};
    a.memoryTypes[2] = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0};
    a.memoryHeapCount = 2;
    a.memoryHeaps[0] = {1ull << 30, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
    a.memoryHeaps[1] = {1ull << 30, 0};
    b = a;  // the same GPU model: the same index
    for (uint32_t t = 0; t < 3; ++t) CHECK(twinMemoryType(a, t, b) == int32_t(t));
    CHECK(twinMemoryType(a, 3, b) == -1 && twinMemoryType(a, 999, b) == -1);  // past the count
    // the twin lists them in another order: found by flags, the heap's flags too
    b.memoryTypes[0] = a.memoryTypes[1];
    b.memoryTypes[1] = a.memoryTypes[2];
    b.memoryTypes[2] = a.memoryTypes[0];
    CHECK(twinMemoryType(a, 0, b) == 2 && twinMemoryType(a, 1, b) == 0 && twinMemoryType(a, 2, b) == 1);
    // same flags on a heap of another kind: no match
    b = a;
    b.memoryTypes[0].heapIndex = 1;
    CHECK(twinMemoryType(a, 0, b) == -1);
    b = a;
    b.memoryTypes[2].propertyFlags |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;  // more flags is not the same type
    CHECK(twinMemoryType(a, 2, b) == -1);
    b.memoryTypeCount = 0;
    CHECK(twinMemoryType(a, 0, b) == -1);
    VkPhysicalDeviceMemoryProperties bad = a;  // a game type on a heap that does not exist
    bad.memoryTypes[0].heapIndex = 7;
    CHECK(twinMemoryType(bad, 0, a) == -1);
    bad = a;
    bad.memoryTypeCount = 99;  // a broken count is cut at the array's end
    CHECK(twinMemoryType(bad, 40, a) == -1 && twinMemoryType(a, 0, bad) == 0);

    gTest = "twin content: book";
    ContentBook book;
    std::string why;
    CHECK(book.image(0, why) == 0 && why == "a null image");
    CHECK(book.image(5, why) == 0 && why == "an image without a twin");
    book.images[5] = ContentBook::Image{50, 0, false};
    CHECK(book.image(5, why) == 0 && why == "an image whose twin is not bound to memory");
    book.images[5] = ContentBook::Image{50, 7, true};
    CHECK(book.image(5, why) == 0 && why == "an image in memory without a twin");
    book.memory[7] = ContentBook::Memory{70, 4096, 0, false};
    why.clear();
    CHECK(book.image(5, why) == 50 && why.empty());
    book.memory[7].mapped = true;
    CHECK(book.image(5, why) == 0 && why == "an image in memory the CPU writes (mapped)");
    // a swapchain image: its stand-in, whatever else is known about it
    book.swap[5] = 99;
    CHECK(book.image(5, why) == 99);
    book.swap[6] = 98;
    CHECK(book.image(6, why) == 98);
    // an image in shared host memory: GPU writes there would be read-backs, so no twin use
    book.swap.erase(5);
    book.memory[7].mapped = false;
    book.memory[7].shared = true;
    CHECK(book.image(5, why) == 0 && why == "an image in host memory");
}

// Build-order step 2 (src/twin_content.h): buffers, shared
// host memory, buffer write ranges, and buffer keys in the content tracker.
void testTwinBuffers() {
    gTest = "twin buffers: shareable memory";
    VkPhysicalDeviceMemoryProperties a{};
    a.memoryTypeCount = 5;
    a.memoryTypes[0] = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0};
    a.memoryTypes[1] = {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1};
    a.memoryTypes[2] = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0};  // resizable BAR: step 7
    a.memoryTypes[3] = {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 1};  // not coherent
    a.memoryTypes[4] = {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                            VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 1};
    CHECK(!shareableType(a, 0) && shareableType(a, 1) && !shareableType(a, 2) && !shareableType(a, 3) &&
          shareableType(a, 4));
    CHECK(!shareableType(a, 5) && !shareableType(a, 999));  // past the count
    a.memoryTypes[1].propertyFlags |= VK_MEMORY_PROPERTY_PROTECTED_BIT;
    CHECK(!shareableType(a, 1));

    gTest = "twin buffers: host page sizes";
    CHECK(hostShareSize(1, 4096) == 4096 && hostShareSize(4096, 4096) == 4096 && hostShareSize(4097, 4096) == 8192);
    CHECK(hostShareSize(100000, 65536) == 131072);
    CHECK(hostShareSize(0, 4096) == 0 && hostShareSize(10, 0) == 0 && hostShareSize(10, 3000) == 0);  // empty, bad
    CHECK(hostShareSize(~VkDeviceSize(0) - 10, 4096) == 0);  // would overflow
    CHECK(hostShareSize(~VkDeviceSize(0) - 4095, 4096) == ~VkDeviceSize(0) - 4095);  // the largest that fits

    gTest = "twin buffers: write ranges";
    CHECK(bufferWrite(1024, 0, 1024) == BufWrite::Whole && bufferWrite(1024, 0, VK_WHOLE_SIZE) == BufWrite::Whole);
    CHECK(bufferWrite(1024, 0, 2048) == BufWrite::Whole);  // more than the buffer (not valid, but all of it)
    CHECK(bufferWrite(1024, 0, 1020) == BufWrite::Part && bufferWrite(1024, 4, VK_WHOLE_SIZE) == BufWrite::Part &&
          bufferWrite(1024, 4, 1020) == BufWrite::Part);
    CHECK(bufferWrite(0, 0, 4) == BufWrite::Whole);  // an unknown size (0) is covered by any write from 0

    gTest = "twin buffers: keys";
    CHECK(bufferKey(0x1234) != 0x1234 && isBufferKey(bufferKey(0x1234)) && !isBufferKey(0x1234) &&
          bufferKey(bufferKey(0x1234)) == 0x1234);
    CHECK(bufferKey(0x55aa00001000ull) != 0x55aa00001000ull);  // a pointer-like handle: images and buffers apart

    gTest = "twin buffers: book";
    ContentBook book;
    std::string why;
    CHECK(book.buffer(0, why) == 0 && why == "a null buffer");
    CHECK(book.buffer(5, why) == 0 && why == "a buffer without a twin");
    book.buffers[5] = ContentBook::Buffer{50, 0, false, 256};
    CHECK(book.buffer(5, why) == 0 && why == "a buffer whose twin is not bound to memory");
    CHECK(!book.tracked(5) && !book.inHostMemory(5) && book.bufferSize(5) == 256 && book.bufferSize(6) == 0);
    book.buffers[5] = ContentBook::Buffer{50, 7, true, 256};
    CHECK(book.buffer(5, why) == 0 && why == "a buffer in memory without a twin");
    CHECK(!book.tracked(5) && !book.inHostMemory(5));
    book.memory[7] = ContentBook::Memory{70, 4096, 0, false};
    why.clear();
    CHECK(book.buffer(5, why) == 50 && why.empty() && book.tracked(5) && !book.inHostMemory(5));
    book.memory[7].mapped = true;  // device memory the CPU maps (not shared): no twin use
    CHECK(book.buffer(5, why) == 0 && why == "a buffer in memory the CPU writes (mapped)");
    book.memory[7].shared = true;  // shared pages: the CPU's bytes are on both GPUs
    why.clear();
    CHECK(book.buffer(5, why) == 50 && why.empty() && book.inHostMemory(5) && !book.tracked(5));
    CHECK(!book.tracked(6) && !book.inHostMemory(6));

    gTest = "twin buffers: tracked contents";
    ContentTracker t;
    const uint64_t img = 0xA, buf = bufferKey(0xA);  // the same handle value as an image and as a buffer
    CmdUses up, rd;
    up.uses = {{buf, Use::Write}};
    rd.uses = {{buf, Use::Read}, {img, Use::Read}};
    t.ran(1, {&up});  // the buffer's update ran on GPU0 only
    CHECK(t.stale(1, {&rd}) == buf && t.validOn(1, img) && !t.validOn(1, buf) && t.stale(0, {&rd}) == 0);
    t.ran(3, {&up});  // on both
    CHECK(t.stale(1, {&rd}) == 0);
    t.endFrame();  // written first in that frame: per-frame
    CHECK(t.keptCount() == 0);
    t.ran(2, {&rd});
    t.endFrame();  // read first in the next: kept
    CHECK(t.tracked() == 2 && t.tracked(isBufferKey) == 1 && t.tracked([](uint64_t k) { return !isBufferKey(k); }) == 1);
    CHECK(t.keptCount() == 2 && t.keptCount(isBufferKey) == 1);
    CHECK(t.wantsBoth(0, {&up}, false));  // a write to a kept buffer runs on both GPUs
    t.forget(buf);
    CHECK(t.tracked(isBufferKey) == 0 && t.tracked() == 1);
}

// RouteHistory (src/route_history.h): set-up before the start, the start,
// changes, repeats, the kept list's end.
void testRouteHistory() {
    gTest = "route history";
    using o2g::layer::RouteHistory;
    RouteHistory h;
    h.set(1, 0);  // the route's set-up inside vkCreateDevice: not a change
    CHECK(!h.started && h.current == 1 && h.changes == 0 && h.kept == 0);
    h.start();
    CHECK(h.started && h.initial == 1 && h.min == 1 && h.max == 1 && h.current == 1 && h.changes == 0);
    h.set(1, 5);  // the same state again: no change
    CHECK(h.changes == 0 && h.kept == 0);
    h.set(2, 7);
    CHECK(h.changes == 1 && h.kept == 1 && h.first[0].frame == 7 && h.first[0].from == 1 && h.first[0].to == 2);
    CHECK(h.min == 1 && h.max == 2 && h.current == 2 && h.initial == 1 && h.dropped() == 0);
    h.set(0, 9);  // teardown
    CHECK(h.min == 0 && h.max == 2 && h.changes == 2 && h.first[1].from == 2 && h.first[1].to == 0);

    RouteHistory off;
    off.start();  // never set up: off from the start
    CHECK(off.initial == 0 && off.min == 0 && off.max == 0 && off.changes == 0);

    RouteHistory many;
    many.start();
    for (uint32_t k = 0; k < 40; ++k) many.set(k % 2 ? 0 : 3, 1000 + k);
    CHECK(many.changes == 40 && many.kept == RouteHistory::kKept && many.dropped() == 40 - RouteHistory::kKept);
    CHECK(many.first[15].frame == 1015 && many.first[15].from == 3 && many.first[15].to == 0);
    CHECK(many.min == 0 && many.max == 3 && many.current == 0);
    // a state at its largest value
    RouteHistory big;
    big.start();
    big.set(UINT32_MAX, UINT64_MAX);
    CHECK(big.max == UINT32_MAX && big.first[0].frame == UINT64_MAX && big.changes == 1);
}

}  // namespace

// realTwinGate: every switch in turn, on a made-up file system.
void testRealTwinGate() {
    using o2g::layer::PathKind;
    using o2g::layer::realTwinGate;
    std::map<std::string, PathKind> fs = {{"/t/ok", PathKind::File}, {"/t", PathKind::Other},
                                          {"/u/ok", PathKind::File}, {"/u/GPU_STOP", PathKind::File},
                                          {"/ok", PathKind::File}, {"/s/stop", PathKind::File},
                                          {"/v/ok", PathKind::File}, {"/v/GPU1_IN_VM", PathKind::File},
                                          {"/w/ok", PathKind::File}, {"/w/GPU_STOP", PathKind::File},
                                          {"/w/GPU1_IN_VM", PathKind::File},
                                          {"/x/ok", PathKind::File}, {"/x/GPU1_VM_ONLY", PathKind::File}};
    std::vector<std::string> asked;
    auto kind = [&](const std::string& p) {
        asked.push_back(p);
        auto it = fs.find(p);
        return it == fs.end() ? PathKind::Missing : it->second;
    };
    auto note = [&](bool build, const char* ok, const char* stop) { return realTwinGate(build, ok, stop, kind); };
    // the build switch first: nothing else is even looked at
    auto v = note(false, "/t/ok", nullptr);
    CHECK(!v.allowed && v.note == "not created: real GPU, creation is limited to the test driver" && asked.empty());
    CHECK(!note(true, nullptr, nullptr).allowed && note(true, nullptr, nullptr).note.find("is not set") != std::string::npos);
    CHECK(note(true, "", nullptr).note.find("is not set") != std::string::npos);
    CHECK(note(true, "t/ok", nullptr).note.find("not an absolute path") != std::string::npos);
    CHECK(note(true, "/t/none", nullptr).note.find("names no file") != std::string::npos);
    CHECK(note(true, "/t", nullptr).note.find("names no file") != std::string::npos);  // a folder
    CHECK(note(true, "/u/ok", nullptr).note.find("GPU_STOP exists next to the OK file") != std::string::npos);
    CHECK(note(true, "/t/ok", "/s/stop").note.find("the stop file (O2G_LAYER_STOP_FILE) exists") != std::string::npos);
    // GPU1_IN_VM next to the OK file: no twin, whatever the stop variable says
    v = note(true, "/v/ok", nullptr);
    CHECK(!v.allowed && v.note.find("GPU1_IN_VM exists next to the OK file") != std::string::npos);
    CHECK(!note(true, "/v/ok", "/s/none").allowed);
    CHECK(!note(true, "/v/ok", "").allowed);
    // GPU1_VM_ONLY next to the OK file: the same (the second GPU is kept for the VM)
    v = note(true, "/x/ok", nullptr);
    CHECK(!v.allowed && v.note.find("GPU1_VM_ONLY exists next to the OK file") != std::string::npos);
    CHECK(!note(true, "/x/ok", "/s/none").allowed);
    v = note(true, "/w/ok", nullptr);  // both flags: GPU_STOP is named first, still no twin
    CHECK(!v.allowed && v.note.find("GPU_STOP exists") != std::string::npos);
    asked.clear();
    v = note(true, "/t/ok", "/s/none");
    CHECK(v.allowed && v.note.find("allowed") != std::string::npos);
    CHECK((asked == std::vector<std::string>{"/t/ok", "/t/GPU_STOP", "/t/GPU1_IN_VM", "/t/GPU1_VM_ONLY", "/s/none"}));
    CHECK(note(true, "/t/ok", "").allowed);  // an empty stop variable is no stop file
    v = note(true, "/ok", nullptr);          // the OK file in the root folder: GPU_STOP looked for there
    CHECK(v.allowed);
    fs["/GPU1_IN_VM"] = PathKind::Other;  // anything there counts, not only a regular file
    CHECK(!note(true, "/ok", nullptr).allowed);
    CHECK(note(true, "/ok", nullptr).note.find("GPU1_IN_VM") != std::string::npos);
    fs.erase("/GPU1_IN_VM");
    fs["/GPU1_VM_ONLY"] = PathKind::Other;
    CHECK(!note(true, "/ok", nullptr).allowed);
    CHECK(note(true, "/ok", nullptr).note.find("GPU1_VM_ONLY") != std::string::npos);
    fs["/GPU_STOP"] = PathKind::Other;
    CHECK(!note(true, "/ok", nullptr).allowed);
}

// ---- the "O2G:" lines (src/log_line.h) ---------------------------------------
std::string lineOf(o2g::layer::LogLine& l) {
    size_t n = 0;
    const char* p = l.finish(&n);
    return std::string(p, n);
}

void testLogLine() {
    using namespace o2g::layer;
    gTest = "log: level";
    CHECK(parseLogLevel(nullptr) == LogLevel::Off && parseLogLevel("") == LogLevel::Off);
    CHECK(parseLogLevel("0") == LogLevel::Off && parseLogLevel("yes") == LogLevel::Off);
    CHECK(parseLogLevel("1 ") == LogLevel::Off && parseLogLevel("12") == LogLevel::Off && parseLogLevel("3") == LogLevel::Off);
    CHECK(parseLogLevel("1") == LogLevel::Lines && parseLogLevel("2") == LogLevel::Presents);

    gTest = "log: fields";
    {
        LogLine l;
        l.raw("O2G: start");
        l.u("n", 18446744073709551615ull);
        l.hex("vendor", 0x10de);
        l.word("w", nullptr);
        l.word("x", "abc");
        l.version("api", VK_MAKE_API_VERSION(0, 1, 3, 280));
        l.ms("a", true, 2061234);
        l.ms("b", false, 5);
        l.ms("c", true, 999);
        CHECK(lineOf(l) == "O2G: start n=18446744073709551615 vendor=0x10de w=none x=abc api=1.3.280 a=2.061 b=na c=0.000\n");
        CHECK(!l.cut());
    }
    gTest = "log: text";
    {
        LogLine l;
        l.text("none", nullptr);
        l.text("empty", "");
        l.text("q", "a\"b\\c");
        l.text("ctl", "x\ty\n\x7f\xc3\xa9");
        CHECK(lineOf(l) == " none=none empty=\"\" q=\"a\\\"b\\\\c\" ctl=\"x\\x09y\\x0a\\x7f\\xc3\\xa9\"\n");
        LogLine m;
        std::string longName(200, 'n');
        m.text("t", longName.c_str());
        CHECK(lineOf(m) == " t=\"" + std::string(LogLine::kMaxText, 'n') + "...\"\n");
        LogLine e;  // exactly the maximum: no "..."
        std::string exact(LogLine::kMaxText, 'e');
        e.text("t", exact.c_str());
        CHECK(lineOf(e) == " t=\"" + exact + "\"\n");
    }
    gTest = "log: too long";
    {
        LogLine l;
        l.raw("O2G: end");
        for (int i = 0; i < 400; ++i) l.u("key", 1234567);
        const std::string s = lineOf(l);
        CHECK(l.cut());
        CHECK(s.size() <= LogLine::kCap + 1 && s.size() > LogLine::kCap - 64);
        CHECK(s.rfind("O2G: end", 0) == 0);
        CHECK(s.size() > 14 && s.compare(s.size() - 13, 13, " truncated=1\n") == 0);
        CHECK(s.find('\n') == s.size() - 1);  // still one line
    }
    gTest = "log: result names";
    {
        char tmp[16];
        CHECK(std::string(resultName(VK_SUCCESS, tmp)) == "VK_SUCCESS");
        CHECK(std::string(resultName(VK_SUBOPTIMAL_KHR, tmp)) == "VK_SUBOPTIMAL_KHR");
        CHECK(std::string(resultName(VK_ERROR_DEVICE_LOST, tmp)) == "VK_ERROR_DEVICE_LOST");
        CHECK(std::string(resultName(VK_ERROR_OUT_OF_DATE_KHR, tmp)) == "VK_ERROR_OUT_OF_DATE_KHR");
        CHECK(std::string(resultName(static_cast<VkResult>(-1000999), tmp)) == "-1000999");
    }
    gTest = "log: result record";
    {
        ResultRecord r;
        char names[64];
        r.names(names, sizeof names);
        CHECK(std::string(names) == "none" && r.count == 0);
        r.note(VK_SUCCESS);
        CHECK(r.count == 0);
        r.note(VK_SUBOPTIMAL_KHR);
        r.note(VK_ERROR_OUT_OF_DATE_KHR);
        r.names(names, sizeof names);
        CHECK(std::string(names) == "VK_SUBOPTIMAL_KHR,VK_ERROR_OUT_OF_DATE_KHR" && r.count == 2);
        r.note(VK_ERROR_DEVICE_LOST);
        r.note(VK_TIMEOUT);  // counted, not kept
        r.names(names, sizeof names);
        CHECK(std::string(names) == "VK_SUBOPTIMAL_KHR,VK_ERROR_OUT_OF_DATE_KHR,VK_ERROR_DEVICE_LOST" && r.count == 4);
        char small[20];
        r.names(small, sizeof small);
        CHECK(std::string(small) == "VK_SUBOPTIMAL_KHR");  // cut at a name, never in one
        ResultRecord t;  // from threads: every note counted, three kept
        std::vector<std::thread> ts;
        for (int k = 0; k < 4; ++k)
            ts.emplace_back([&] {
                for (int i = 0; i < 10000; ++i) t.note(VK_NOT_READY);
            });
        for (auto& th : ts) th.join();
        t.names(names, sizeof names);
        CHECK(t.count == 40000 && std::string(names) == "VK_NOT_READY,VK_NOT_READY,VK_NOT_READY");
    }
    gTest = "log: present gaps";
    {
        PresentGaps g;
        uint64_t q = 0;
        CHECK(!g.quantile(0.5, &q) && g.gaps() == 0);
        g.note(1000000000);  // first present: no gap yet
        CHECK(g.presents == 1 && g.gaps() == 0 && g.firstNs == 1000000000);
        // 98 gaps of 12.12 ms, then one of 50 ms and one of 300 ms (overflow)
        uint64_t t = 1000000000;
        for (int i = 0; i < 98; ++i) g.note(t += 12120000);
        g.note(t += 50000000);
        g.note(t += 300000000);
        CHECK(g.presents == 101 && g.gaps() == 100 && g.lastNs == t && g.firstNs == 1000000000);
        CHECK(g.maxGapNs == 300000000);
        CHECK(g.quantile(0.5, &q) && q == 12200000);   // bucket [12.1, 12.2) ms: upper edge
        CHECK(g.quantile(0.98, &q) && q == 12200000);  // rank 98
        CHECK(g.quantile(0.99, &q) && q == 50100000);  // rank 99: the 50 ms gap
        CHECK(g.quantile(1.0, &q) && q == 300000000);  // the overflow bucket reports the largest gap
        PresentGaps h;  // a gap smaller than its bucket's edge: never above the largest gap
        h.note(5);
        h.note(5 + 40000);
        CHECK(h.quantile(0.5, &q) && q == 40000 && h.maxGapNs == 40000);
        PresentGaps z;  // time 0 still counts as a present
        z.note(0);
        z.note(0);
        CHECK(z.presents == 2 && z.gaps() == 1 && z.quantile(0.5, &q) && q == 0);
        PresentGaps back;  // a later stamp below the last one (two threads crossing): a gap of 0
        back.note(2000);
        back.note(1000);
        CHECK(back.gaps() == 1 && back.maxGapNs == 0);
    }
}

int main() {
    testRealTwinGate();
    testGateEnv();
    testGateEngines();
    testRouting();
    testOwnerRuleMatchesCore();
    testSwapchainBook();
    testTwinPlan();
    testChainCopy();
    testVisibleGpus();
    testGameExtensions();
    testJsonDump();
    testTwinContent();
    testTwinBuffers();
    testFrameTrack();
    testRouteHistory();
    testLogLine();
    std::printf("layer_logic_test: %d checks, %d failed\n", gChecks, gFailed);
    return gFailed ? 1 : 0;
}
