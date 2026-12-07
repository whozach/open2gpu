// Open2GPU core platform layer: shared libraries at run time (see dynlib.h). SPDX-License-Identifier: MIT
#include "platform/dynlib.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace o2g::core::platform {

#ifdef _WIN32

namespace {
std::wstring wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
    return w;
}
}  // namespace

bool DynamicLibrary::open(const std::vector<std::string>& candidates, std::string* err) {
    close();
    std::string fails;
    for (const std::string& c : candidates) {
        const bool bare = c.find_first_of("/\\") == std::string::npos;
        HMODULE h = LoadLibraryExW(wide(c).c_str(), nullptr, bare ? LOAD_LIBRARY_SEARCH_SYSTEM32 : 0);
        if (h) {
            handle_ = reinterpret_cast<void*>(h);
            path_ = c;
            return true;
        }
        fails += (fails.empty() ? "" : "; ") + c + ": error " + std::to_string(GetLastError());
    }
    if (err) *err = fails.empty() ? "no library named" : fails;
    return false;
}

void* DynamicLibrary::symbol(const char* name) const {
    if (!handle_) return nullptr;
    return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(handle_), name));
}

void DynamicLibrary::close() {
    if (handle_) FreeLibrary(reinterpret_cast<HMODULE>(handle_));
    handle_ = nullptr;
    path_.clear();
}

#else

bool DynamicLibrary::open(const std::vector<std::string>& candidates, std::string* err) {
    close();
    std::string fails;
    for (const std::string& c : candidates) {
        void* h = dlopen(c.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (h) {
            handle_ = h;
            path_ = c;
            return true;
        }
        const char* e = dlerror();
        fails += (fails.empty() ? "" : "; ") + (e ? std::string(e) : c + ": not loaded");
    }
    if (err) *err = fails.empty() ? "no library named" : fails;
    return false;
}

void* DynamicLibrary::symbol(const char* name) const { return handle_ ? dlsym(handle_, name) : nullptr; }

void DynamicLibrary::close() {
    if (handle_) dlclose(handle_);
    handle_ = nullptr;
    path_.clear();
}

#endif

}  // namespace o2g::core::platform
