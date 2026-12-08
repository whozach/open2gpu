// Open2GPU: CPU-only pass-through check of the AFR-off layer on the CPU Vulkan driver (lavapipe).
// SPDX-License-Identifier: MIT
//
// Modes (argv[1]):
//   ptrs  NAMES.txt   for every command name: pointer from the loader's vkGetDeviceProcAddr (through whatever
//                     layers the environment loads) versus the pointer the lavapipe driver itself returns for a
//                     device it created directly (dlopen, no loader). Prints "name eq|ne|nullL|nullD|none".
//   calls N           ns per call of empty vkQueueSubmit and vkCmdSetScissor, through the loader's exported
//                     functions and through pointers from vkGetDeviceProcAddr; prints one "key value" per line.
//   create            ns of vkCreateInstance, vkEnumeratePhysicalDevices, vkCreateDevice, vkDestroyDevice,
//                     vkDestroyInstance in this process.
// The program never opens a GPU: the runner pins the driver manifest to lavapipe inside a sandbox.
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <time.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

static long long nowns() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}
#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { std::fprintf(stderr, "FAIL %s = %d\n", #x, r_); return 2; } } while (0)

struct Loaded { VkInstance inst; VkPhysicalDevice pd; VkDevice dev; VkQueue q; };

static int makeLoaded(Loaded& L, long long* tInst = nullptr, long long* tEnum = nullptr, long long* tDev = nullptr) {
    VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    ai.pApplicationName = "o2g-ptrcheck"; ai.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ci.pApplicationInfo = &ai;
    const char* iext[] = {"VK_KHR_surface"};
    ci.enabledExtensionCount = 1; ci.ppEnabledExtensionNames = iext;  // so VK_KHR_swapchain can be enabled below
    long long a = nowns();
    CK(vkCreateInstance(&ci, nullptr, &L.inst));
    long long b = nowns();
    uint32_t n = 0;
    CK(vkEnumeratePhysicalDevices(L.inst, &n, nullptr));
    std::vector<VkPhysicalDevice> pds(n);
    CK(vkEnumeratePhysicalDevices(L.inst, &n, pds.data()));
    long long c = nowns();
    if (n != 1) { std::fprintf(stderr, "FAIL: %u physical devices (expected exactly 1, the CPU driver)\n", n); return 3; }
    VkPhysicalDeviceProperties pr; vkGetPhysicalDeviceProperties(pds[0], &pr);
    if (pr.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) { std::fprintf(stderr, "FAIL: device %s is not a CPU device\n", pr.deviceName); return 3; }
    L.pd = pds[0];
    float prio = 1.f;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueFamilyIndex = 0; qi.queueCount = 1; qi.pQueuePriorities = &prio;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi;
    const char* dext[] = {"VK_KHR_swapchain"};
    di.enabledExtensionCount = 1; di.ppEnabledExtensionNames = dext;
    long long d0 = nowns();
    VkResult dr = vkCreateDevice(L.pd, &di, nullptr, &L.dev);
    if (dr != VK_SUCCESS) { di.enabledExtensionCount = 0; std::fprintf(stderr, "note: no VK_KHR_swapchain on this device\n"); dr = vkCreateDevice(L.pd, &di, nullptr, &L.dev); }
    CK(dr);
    long long d1 = nowns();
    vkGetDeviceQueue(L.dev, 0, 0, &L.q);
    if (tInst) *tInst = b - a;
    if (tEnum) *tEnum = c - b;
    if (tDev) *tDev = d1 - d0;
    return 0;
}

// The driver, used directly (no loader, no layer).
struct Direct { void* lib = nullptr; PFN_vkGetDeviceProcAddr gdpa = nullptr; VkInstance inst{}; VkDevice dev{}; };
static int makeDirect(Direct& D) {
    const char* path = std::getenv("O2G_LVP_LIB");
    if (!path) path = "/usr/lib/libvulkan_lvp.so";
    D.lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!D.lib) { std::fprintf(stderr, "FAIL dlopen %s: %s\n", path, dlerror()); return 2; }
    auto gipa = (PFN_vkGetInstanceProcAddr)dlsym(D.lib, "vk_icdGetInstanceProcAddr");
    if (!gipa) { std::fprintf(stderr, "FAIL: no vk_icdGetInstanceProcAddr\n"); return 2; }
    auto ci = (PFN_vkCreateInstance)gipa(nullptr, "vkCreateInstance");
    VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &ai;
    const char* iext[] = {"VK_KHR_surface"};
    ici.enabledExtensionCount = 1; ici.ppEnabledExtensionNames = iext;
    CK(ci(&ici, nullptr, &D.inst));
    auto en = (PFN_vkEnumeratePhysicalDevices)gipa(D.inst, "vkEnumeratePhysicalDevices");
    uint32_t n = 1; VkPhysicalDevice pd{};
    VkResult r = en(D.inst, &n, &pd);
    if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || n < 1) { std::fprintf(stderr, "FAIL direct enumerate\n"); return 2; }
    float prio = 1.f;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueFamilyIndex = 0; qi.queueCount = 1; qi.pQueuePriorities = &prio;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi;
    auto cd = (PFN_vkCreateDevice)gipa(D.inst, "vkCreateDevice");
    const char* dext[] = {"VK_KHR_swapchain"};
    di.enabledExtensionCount = 1; di.ppEnabledExtensionNames = dext;
    VkResult dr = cd(pd, &di, nullptr, &D.dev);
    if (dr != VK_SUCCESS) { di.enabledExtensionCount = 0; dr = cd(pd, &di, nullptr, &D.dev); }
    CK(dr);
    D.gdpa = (PFN_vkGetDeviceProcAddr)gipa(D.inst, "vkGetDeviceProcAddr");
    return D.gdpa ? 0 : 2;
}

static int modePtrs(const char* namesFile) {
    Loaded L; if (int e = makeLoaded(L)) return e;
    Direct D; if (int e = makeDirect(D)) return e;
    std::ifstream f(namesFile); std::string name; int n = 0;
    while (f >> name) {
        PFN_vkVoidFunction l = vkGetDeviceProcAddr(L.dev, name.c_str());
        PFN_vkVoidFunction d = D.gdpa(D.dev, name.c_str());
        const char* v = (!l && !d) ? "none" : (!l ? "nullL" : (!d ? "nullD" : (l == d ? "eq" : "ne")));
        std::printf("%s %s\n", name.c_str(), v);
        ++n;
    }
    std::fprintf(stderr, "checked %d names\n", n);
    return 0;
}

static double perCall(long long total, long long n) { return double(total) / double(n); }

static int modeCalls(long long N) {
    Loaded L; if (int e = makeLoaded(L)) return e;
    auto gSubmit = (PFN_vkQueueSubmit)vkGetDeviceProcAddr(L.dev, "vkQueueSubmit");
    auto gScissor = (PFN_vkCmdSetScissor)vkGetDeviceProcAddr(L.dev, "vkCmdSetScissor");
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pi.queueFamilyIndex = 0;
    VkCommandPool pool; CK(vkCreateCommandPool(L.dev, &pi, nullptr, &pool));
    VkCommandBufferAllocateInfo ba{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ba.commandPool = pool; ba.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ba.commandBufferCount = 1;
    VkCommandBuffer cb; CK(vkAllocateCommandBuffers(L.dev, &ba, &cb));
    VkRect2D rc{{0, 0}, {64, 64}};
    for (int warm = 0; warm < 2000; ++warm) vkQueueSubmit(L.q, 0, nullptr, VK_NULL_HANDLE);
    long long t0 = nowns();
    for (long long i = 0; i < N; ++i) vkQueueSubmit(L.q, 0, nullptr, VK_NULL_HANDLE);
    long long t1 = nowns();
    for (long long i = 0; i < N; ++i) gSubmit(L.q, 0, nullptr, VK_NULL_HANDLE);
    long long t2 = nowns();
    // cmd recording: chunks of 10000 per command buffer
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    long long tl = 0, tg = 0; const int chunk = 10000;
    for (long long done = 0; done < N; done += chunk) {
        CK(vkResetCommandBuffer(cb, 0)); CK(vkBeginCommandBuffer(cb, &bi));
        long long a = nowns(); for (int i = 0; i < chunk; ++i) vkCmdSetScissor(cb, 0, 1, &rc); long long b = nowns();
        tl += b - a;
        CK(vkEndCommandBuffer(cb));
        CK(vkResetCommandBuffer(cb, 0)); CK(vkBeginCommandBuffer(cb, &bi));
        a = nowns(); for (int i = 0; i < chunk; ++i) gScissor(cb, 0, 1, &rc); b = nowns();
        tg += b - a;
        CK(vkEndCommandBuffer(cb));
    }
    long long calls = (N / chunk) * chunk; if (calls == 0) calls = 1;
    std::printf("submit_loader_ns %.2f\nsubmit_gdpa_ns %.2f\nscissor_loader_ns %.2f\nscissor_gdpa_ns %.2f\n",
                perCall(t1 - t0, N), perCall(t2 - t1, N), perCall(tl, calls), perCall(tg, calls));
    return 0;
}

static int modeCreate() {
    long long ti = 0, te = 0, td = 0;
    Loaded L; if (int e = makeLoaded(L, &ti, &te, &td)) return e;
    long long a = nowns(); vkDestroyDevice(L.dev, nullptr); long long b = nowns(); vkDestroyInstance(L.inst, nullptr); long long c = nowns();
    std::printf("create_instance_ns %lld\nenumerate_ns %lld\ncreate_device_ns %lld\ndestroy_device_ns %lld\ndestroy_instance_ns %lld\n", ti, te, td, b - a, c - b);
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    if (!std::strcmp(argv[1], "ptrs") && argc >= 3) return modePtrs(argv[2]);
    if (!std::strcmp(argv[1], "calls") && argc >= 3) return modeCalls(std::atoll(argv[2]));
    if (!std::strcmp(argv[1], "create")) return modeCreate();
    return 1;
}
