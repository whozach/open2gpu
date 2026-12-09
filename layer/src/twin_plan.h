// Open2GPU layer: the twin device request for GPU1. Pure logic, no Vulkan.
// SPDX-License-Identifier: MIT
//
// When the game creates its device, the layer works out the device it would
// create on the second GPU (the "twin"): which GPU, and which extensions it
// needs (the game's own plus what the link needs). This version only records
// the request; it creates nothing.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace o2g::layer {

struct GpuDesc {
    uint32_t vendorID = 0, deviceID = 0;
    std::string name;
    std::vector<std::string> extensions;  // device extensions it supports
};

// Vendor ID of the fake test driver. Until a real second device is allowed,
// the layer creates a twin only when both GPUs report this ID (a build with
// O2G_LAYER_ALLOW_REAL_TWIN lifts that). It is not a registered Khronos or
// PCI vendor ID.
constexpr uint32_t kTestDriverVendorID = 0x1FFFF;

// What the link (core/link) needs on both devices.
inline const std::vector<std::string>& linkRequiredExtensions() {
    static const std::vector<std::string> v = {"VK_EXT_external_memory_host"};
    return v;
}
// Used when present, not needed (the link falls back to a CPU wait): the GPU
// hand-off's extension, handoffExtension(kHandoffBackend) of sem_handoff.h.
inline const std::vector<std::string>& linkOptionalExtensions() {
#if defined(O2G_LAYER_HOST_RELAY)
    static const std::vector<std::string> v;  // the host relay needs no semaphore extension (src/sem_handoff.h)
#elif defined(_WIN32) || defined(O2G_LAYER_HANDOFF_FORCE_WIN32)
    static const std::vector<std::string> v = {"VK_KHR_external_semaphore_win32"};
#else
    static const std::vector<std::string> v = {"VK_KHR_external_semaphore_fd"};
#endif
    return v;
}

struct TwinPlan {
    bool planned = false;  // a matching second GPU with every needed extension
    bool created = false;  // set by the layer once the twin device exists
    uint32_t gameIndex = UINT32_MAX, twinIndex = UINT32_MAX;
    std::vector<std::string> requested;    // the twin's extension list
    std::vector<std::string> twinMissing;  // requested but not supported by the twin GPU
    std::vector<std::string> gameMissing;  // link extensions the game's GPU lacks
    std::string note;
};

// Which GPUs the game sees: the first GPU of each model. A later GPU of the
// same model (vendor and device ID) is a twin candidate and stays hidden, so
// the game cannot pick it for itself.
inline std::vector<uint32_t> visibleGpus(const std::vector<GpuDesc>& gpus) {
    std::vector<uint32_t> out;
    for (uint32_t i = 0; i < gpus.size(); ++i) {
        bool earlierTwin = false;
        for (uint32_t j = 0; j < i && !earlierTwin; ++j)
            earlierTwin = gpus[j].vendorID == gpus[i].vendorID && gpus[j].deviceID == gpus[i].deviceID;
        if (!earlierTwin) out.push_back(i);
    }
    return out;
}

inline bool hasExt(const GpuDesc& g, const std::string& e) {
    return std::find(g.extensions.begin(), g.extensions.end(), e) != g.extensions.end();
}

inline TwinPlan planTwin(const std::vector<GpuDesc>& gpus, uint32_t gameIndex,
                         const std::vector<std::string>& gameExtensions) {
    TwinPlan p;
    p.gameIndex = gameIndex;
    if (gameIndex >= gpus.size()) {
        p.note = "game GPU not in the instance's list";
        return p;
    }
    const GpuDesc& game = gpus[gameIndex];
    // The twin must be the same model: every object exists on both GPUs with
    // the same limits, features and memory types.
    for (uint32_t i = 0; i < gpus.size(); ++i)
        if (i != gameIndex && gpus[i].vendorID == game.vendorID && gpus[i].deviceID == game.deviceID) {
            p.twinIndex = i;
            break;
        }
    if (p.twinIndex == UINT32_MAX) {
        p.note = gpus.size() < 2 ? "only one GPU" : "no second GPU of the same model";
        return p;
    }
    const GpuDesc& twin = gpus[p.twinIndex];
    auto add = [&](const std::string& e) {
        if (std::find(p.requested.begin(), p.requested.end(), e) == p.requested.end()) p.requested.push_back(e);
    };
    for (const std::string& e : gameExtensions) add(e);
    for (const std::string& e : linkRequiredExtensions()) add(e);
    for (const std::string& e : linkOptionalExtensions())
        if (hasExt(twin, e) && hasExt(game, e)) add(e);
    for (const std::string& e : p.requested)
        if (!hasExt(twin, e)) p.twinMissing.push_back(e);
    for (const std::string& e : linkRequiredExtensions())
        if (!hasExt(game, e)) p.gameMissing.push_back(e);
    p.planned = p.twinMissing.empty() && p.gameMissing.empty();
    if (!p.twinMissing.empty())
        p.note = "twin GPU lacks " + p.twinMissing.front();
    else if (!p.gameMissing.empty())
        p.note = "game GPU lacks " + p.gameMissing.front();
    else
        p.note = "twin planned on GPU index " + std::to_string(p.twinIndex);
    return p;
}

// The game's device gets the link's extensions from the twin plan, so memory
// and semaphores can be shared with the twin. The game's own names stay first
// and in order; only names the game's GPU reports are added, and if one is
// missing nothing is added at all.
struct GameExtensions {
    std::vector<std::string> names;  // the list for the game's device
    std::vector<std::string> added;  // the link's extensions the game did not enable itself
    std::string missing;             // a link extension the game's GPU does not report
};

inline GameExtensions gameDeviceExtensions(const TwinPlan& p, const GpuDesc& game,
                                           const std::vector<std::string>& gameExtensions) {
    GameExtensions g;
    g.names = gameExtensions;
    if (!p.planned) return g;
    for (const std::string& e : p.requested) {
        if (std::find(gameExtensions.begin(), gameExtensions.end(), e) != gameExtensions.end()) continue;
        if (!hasExt(game, e)) {
            g.missing = e;
            g.added.clear();
            g.names = gameExtensions;
            return g;
        }
        g.added.push_back(e);
        g.names.push_back(e);
    }
    return g;
}

}  // namespace o2g::layer
