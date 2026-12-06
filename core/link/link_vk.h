// Open2GPU - core/link: small Vulkan helpers for two independent GPUs
// (one VkDevice per physical GPU, picked by PCI address, never by
// enumeration order). SPDX-License-Identifier: MIT
#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace o2g {

const char* vkResultStr(VkResult r);

struct VkErr : std::runtime_error {
    VkResult result;
    VkErr(const std::string& what, VkResult r)
        : std::runtime_error(what + " -> " + vkResultStr(r)), result(r) {}
};

#define O2G_VK(x)                                              \
    do {                                                       \
        VkResult o2g_r_ = (x);                                 \
        if (o2g_r_ != VK_SUCCESS) throw ::o2g::VkErr(#x, o2g_r_); \
    } while (0)

struct PciAddr {
    uint32_t domain = 0, bus = 0, dev = 0, func = 0;
    std::string str() const;  // "0000:07:00.0" (sysfs form)
    bool parse(const std::string& s);  // accepts "07:00.0" or "0000:07:00.0"
    bool operator<(const PciAddr& o) const;
    bool operator==(const PciAddr& o) const;
};

struct Gpu {
    int index = -1;  // logical index: 0 = display GPU, 1 = second GPU
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    std::string name, driverName, driverInfo;
    uint32_t apiVersion = 0;
    PciAddr pci;
    uint8_t deviceUUID[16]{}, driverUUID[16]{};
    uint32_t gfxFam = ~0u, xferFam = ~0u;
    VkQueue gfxQ = VK_NULL_HANDLE;   // queue 0 of graphics family
    VkQueue gfxQ2 = VK_NULL_HANDLE;  // queue 1 of graphics family (load generator)
    VkQueue xferQ = VK_NULL_HANDLE;  // dedicated transfer (copy engine) queue
    VkPhysicalDeviceMemoryProperties memProps{};
    double tsPeriodNs = 1.0;
    uint64_t minHostAlign = 4096;
    bool calibrated = false;
    std::vector<std::string> exts;

    PFN_vkGetMemoryHostPointerPropertiesEXT getHostPtrProps = nullptr;
    PFN_vkGetMemoryFdKHR getMemoryFd = nullptr;
    PFN_vkGetMemoryFdPropertiesKHR getMemoryFdProps = nullptr;
    PFN_vkGetSemaphoreFdKHR getSemaphoreFd = nullptr;
    PFN_vkImportSemaphoreFdKHR importSemaphoreFd = nullptr;
    PFN_vkGetCalibratedTimestampsKHR getCalibrated = nullptr;

    bool hasExt(const char* e) const;
    // Returns ~0u if none. 'req' must all be set, 'avoid' must all be clear.
    uint32_t findMemType(uint32_t bits, VkMemoryPropertyFlags req,
                         VkMemoryPropertyFlags avoid = 0) const;
    // Device-local heap budget/usage via VK_EXT_memory_budget (bytes).
    void vramBudget(uint64_t& budget, uint64_t& usage) const;
    // GPU timestamp ticks -> CLOCK_MONOTONIC ns using one calibration pair.
    void calibrate();
    int64_t toMonoNs(uint64_t ticks) const;
    uint64_t calGpuTicks = 0;
    int64_t calMonoNs = 0;
    uint64_t calMaxDevNs = 0;
};

struct Context {
    VkInstance inst = VK_NULL_HANDLE;
    std::vector<Gpu> gpus;  // gpus[0] = GPU0, gpus[1] = GPU1
    ~Context();
};

// Picks the NVIDIA (or any non-CPU) GPUs, sorted by PCI address unless
// gpu0Pci/gpu1Pci (or env O2G_GPU0 / O2G_GPU1) name them. Creates devices.
bool createContext(Context& ctx, std::string gpu0Pci, std::string gpu1Pci,
                   std::string& err);

int64_t monoNs();

struct Buffer {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* map = nullptr;
    uint32_t memType = ~0u;
    VkMemoryPropertyFlags flags = 0;
};
Buffer createBuffer(Gpu& g, VkDeviceSize size, VkBufferUsageFlags usage,
                    VkMemoryPropertyFlags req, VkMemoryPropertyFlags avoid = 0,
                    VkBufferCreateFlags flags = 0, const void* bufNext = nullptr,
                    const void* allocNext = nullptr);
void destroyBuffer(Gpu& g, Buffer& b);
void invalidate(Gpu& g, const Buffer& b);
void flush(Gpu& g, const Buffer& b);

struct Image {
    VkImage img = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint32_t w = 0, h = 0;
    VkFormat fmt = VK_FORMAT_UNDEFINED;
};
// Device-local optimal-tiling 2D image. 'families' > 1 entry => CONCURRENT.
Image createImage(Gpu& g, uint32_t w, uint32_t h, VkFormat fmt,
                  VkImageUsageFlags usage, std::vector<uint32_t> families);
void destroyImage(Gpu& g, Image& i);

// Record + submit + wait (5 s timeout) a one-off command buffer.
void submitOnce(Gpu& g, VkQueue q, uint32_t family,
                const std::function<void(VkCommandBuffer)>& rec);

VkSemaphore createTimeline(Gpu& g, uint64_t initial = 0);
// Returns VK_SUCCESS or VK_TIMEOUT.
VkResult waitTimeline(Gpu& g, VkSemaphore s, uint64_t value, uint64_t timeoutNs);

struct ComputePipe {
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
};
// bindings: descriptor types for set 0 (binding i = types[i]).
ComputePipe createComputePipe(Gpu& g, const uint32_t* spv, size_t bytes,
                              std::vector<VkDescriptorType> bindings,
                              uint32_t pushBytes, uint32_t maxSets);
void destroyComputePipe(Gpu& g, ComputePipe& p);

std::string hex(const uint8_t* p, size_t n);

}  // namespace o2g
