// Open2GPU core platform layer: load a shared library at run time (the GPU
// monitor's NVML, core/link/gpu_monitor.cpp). SPDX-License-Identifier: MIT
//
// Linux: dlopen(RTLD_NOW | RTLD_LOCAL). Windows: LoadLibraryExW; a bare name
// (no folder) is searched in the system folder only (LOAD_LIBRARY_SEARCH_SYSTEM32),
// never in the current or the program's folder, so a planted DLL is not loaded.
// A path with a folder loads that file.
#pragma once

#include <string>
#include <vector>

namespace o2g::core::platform {

class DynamicLibrary {
public:
    DynamicLibrary() = default;
    ~DynamicLibrary() { close(); }
    DynamicLibrary(const DynamicLibrary&) = delete;
    DynamicLibrary& operator=(const DynamicLibrary&) = delete;

    // The first of 'candidates' that loads. false (and *err lists each
    // failure) if none does. Closes what was open before.
    bool open(const std::vector<std::string>& candidates, std::string* err = nullptr);
    bool isOpen() const { return handle_ != nullptr; }
    const std::string& path() const { return path_; }  // the candidate that loaded
    void* symbol(const char* name) const;                // nullptr if missing
    void close();

private:
    void* handle_ = nullptr;
    std::string path_;
};

}  // namespace o2g::core::platform
