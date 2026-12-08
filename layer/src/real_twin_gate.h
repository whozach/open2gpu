// Open2GPU layer: may the layer create its twin device on a real (non-test)
// GPU? Pure logic, no Vulkan; the file system is asked through a callback.
// SPDX-License-Identifier: MIT
//
// On the test driver (both GPUs report kTestDriverVendorID) the twin is
// always allowed. On a real GPU every one of these must hold, checked again
// at each vkCreateDevice:
//   1. the build lifts the lock (O2G_LAYER_ALLOW_REAL_TWIN at compile time);
//   2. O2G_LAYER_REAL_OK_FILE names, by absolute path, an existing regular
//      file (someone said yes for this machine);
//   3. there is no GPU_STOP file in that file's folder (the stop flag the
//      testers keep next to it);
//   4. there is no GPU1_IN_VM file in that folder either (the second GPU is
//      handed to a virtual machine: nothing may touch it), and no
//      GPU1_VM_ONLY file (the second GPU is kept for the virtual machine);
//   5. if O2G_LAYER_STOP_FILE is set, the file it names does not exist.
// The environment alone never unlocks a default build.
#pragma once

#include <functional>
#include <string>

namespace o2g::layer {

enum class PathKind { Missing, File, Other };

struct RealTwinVerdict {
    bool allowed = false;
    std::string note;  // why not (or that it is allowed), for the twin note
};

inline const char* kRealOkFileEnv = "O2G_LAYER_REAL_OK_FILE";
inline const char* kRealStopFileEnv = "O2G_LAYER_STOP_FILE";

inline RealTwinVerdict realTwinGate(bool buildAllows, const char* okFile, const char* stopFile,
                                    const std::function<PathKind(const std::string&)>& kind) {
    RealTwinVerdict v;
    const std::string pre = "not created: real GPU";
    if (!buildAllows) {
        v.note = pre + ", creation is limited to the test driver";
        return v;
    }
    if (!okFile || !*okFile) {
        v.note = pre + " and O2G_LAYER_REAL_OK_FILE is not set";
        return v;
    }
    const std::string ok(okFile);
    if (ok[0] != '/') {
        v.note = pre + " and O2G_LAYER_REAL_OK_FILE is not an absolute path";
        return v;
    }
    if (kind(ok) != PathKind::File) {
        v.note = pre + " and O2G_LAYER_REAL_OK_FILE names no file";
        return v;
    }
    const std::string dir = ok.substr(0, ok.find_last_of('/'));
    if (kind(dir + "/GPU_STOP") != PathKind::Missing) {
        v.note = pre + " and GPU_STOP exists next to the OK file";
        return v;
    }
    if (kind(dir + "/GPU1_IN_VM") != PathKind::Missing) {
        v.note = pre + " and GPU1_IN_VM exists next to the OK file (the second GPU is in a virtual machine)";
        return v;
    }
    if (kind(dir + "/GPU1_VM_ONLY") != PathKind::Missing) {
        v.note = pre + " and GPU1_VM_ONLY exists next to the OK file (the second GPU is kept for a virtual machine)";
        return v;
    }
    if (stopFile && *stopFile && kind(stopFile) != PathKind::Missing) {
        v.note = pre + " and the stop file (O2G_LAYER_STOP_FILE) exists";
        return v;
    }
    v.allowed = true;
    v.note = "real GPU allowed: build switch, OK file, no stop flag";
    return v;
}

}  // namespace o2g::layer
