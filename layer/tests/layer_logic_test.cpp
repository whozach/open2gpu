// Open2GPU layer: tests for the pure logic (gate, routing, swapchain book,
// twin plan). No Vulkan library, no GPU. SPDX-License-Identifier: MIT
#include "chain_copy.h"
#include "gate.h"
#include "routing.h"
#include "swapchain_book.h"
#include "twin_plan.h"

#include <cstdio>
#include <string>
#include <utility>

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

}  // namespace

int main() {
    testGateEnv();
    testGateEngines();
    testRouting();
    testSwapchainBook();
    testTwinPlan();
    testChainCopy();
    testVisibleGpus();
    testGameExtensions();
    std::printf("layer_logic_test: %d checks, %d failed\n", gChecks, gFailed);
    return gFailed ? 1 : 0;
}
