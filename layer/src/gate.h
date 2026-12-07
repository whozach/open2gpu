// Open2GPU layer: when the layer does anything at all. Pure logic, no Vulkan.
// SPDX-License-Identifier: MIT
#pragma once

#include <cstring>

namespace o2g::layer {

// The inputs are the raw values (nullptr = not set), so tests need no
// environment changes.
struct GateInput {
    const char* afr = nullptr;        // OPEN2GPU_AFR
    const char* disable = nullptr;    // DISABLE_OPEN2GPU_AFR
    const char* testHooks = nullptr;  // OPEN2GPU_AFR_TEST_HOOKS
    const char* engine = nullptr;     // VkApplicationInfo::pEngineName
};

enum class Gate {
    On,               // hooks installed
    OffNoEnv,         // OPEN2GPU_AFR is not exactly "1"
    OffDisabled,      // DISABLE_OPEN2GPU_AFR is set to a non-empty value
    OffNoTestSwitch,  // OPEN2GPU_AFR=1 alone: loaded, pure pass-through
    OffDxvk,          // DXVK does the split itself
    OffVkd3d,         // VKD3D-Proton does the split itself
};

inline const char* gateName(Gate g) {
    switch (g) {
        case Gate::On: return "on";
        case Gate::OffNoEnv: return "off: OPEN2GPU_AFR not 1";
        case Gate::OffDisabled: return "off: DISABLE_OPEN2GPU_AFR";
        case Gate::OffNoTestSwitch: return "off: no OPEN2GPU_AFR_TEST_HOOKS=1";
        case Gate::OffDxvk: return "off: engine DXVK";
        case Gate::OffVkd3d: return "off: engine vkd3d";
    }
    return "?";
}

// Engine names are compared exactly (case-sensitive): "DXVK" is what DXVK
// sets, "vkd3d" what VKD3D-Proton sets (both read in their sources). Any other
// name, including look-alikes, is an ordinary game. While the AFR path is
// being built, the hooks also need OPEN2GPU_AFR_TEST_HOOKS=1.
inline Gate evaluateGate(const GateInput& in) {
    if (!in.afr || std::strcmp(in.afr, "1") != 0) return Gate::OffNoEnv;
    if (in.disable && *in.disable) return Gate::OffDisabled;  // non-empty, as the loader reads it
    if (in.engine && std::strcmp(in.engine, "DXVK") == 0) return Gate::OffDxvk;
    if (in.engine && std::strcmp(in.engine, "vkd3d") == 0) return Gate::OffVkd3d;
    if (!in.testHooks || std::strcmp(in.testHooks, "1") != 0) return Gate::OffNoTestSwitch;
    return Gate::On;
}

}  // namespace o2g::layer
