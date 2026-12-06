// Open2GPU - core/link Vulkan helpers. SPDX-License-Identifier: MIT
#include "link/link_vk.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace o2g {

const char* vkResultStr(VkResult r) {
    switch (r) {
#define C(x) case x: return #x;
        C(VK_SUCCESS) C(VK_NOT_READY) C(VK_TIMEOUT) C(VK_EVENT_SET) C(VK_EVENT_RESET)
        C(VK_INCOMPLETE) C(VK_ERROR_OUT_OF_HOST_MEMORY) C(VK_ERROR_OUT_OF_DEVICE_MEMORY)
        C(VK_ERROR_INITIALIZATION_FAILED) C(VK_ERROR_DEVICE_LOST) C(VK_ERROR_MEMORY_MAP_FAILED)
        C(VK_ERROR_LAYER_NOT_PRESENT) C(VK_ERROR_EXTENSION_NOT_PRESENT)
        C(VK_ERROR_FEATURE_NOT_PRESENT) C(VK_ERROR_INCOMPATIBLE_DRIVER)
        C(VK_ERROR_TOO_MANY_OBJECTS) C(VK_ERROR_FORMAT_NOT_SUPPORTED)
        C(VK_ERROR_FRAGMENTED_POOL) C(VK_ERROR_UNKNOWN) C(VK_ERROR_OUT_OF_POOL_MEMORY)
        C(VK_ERROR_INVALID_EXTERNAL_HANDLE) C(VK_ERROR_FRAGMENTATION)
        C(VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS)
#undef C
        default: return "VK_RESULT_OTHER";
    }
}

std::string PciAddr::str() const {
    char b[32];
    snprintf(b, sizeof b, "%04x:%02x:%02x.%x", domain, bus, dev, func);
    return b;
}
bool PciAddr::parse(const std::string& s) {
    unsigned d = 0, b = 0, v = 0, f = 0;
    if (sscanf(s.c_str(), "%x:%x:%x.%x", &d, &b, &v, &f) == 4) {
        domain = d; bus = b; dev = v; func = f; return true;
    }
    if (sscanf(s.c_str(), "%x:%x.%x", &b, &v, &f) == 3) {
        domain = 0; bus = b; dev = v; func = f; return true;
    }
    return false;
}
bool PciAddr::operator<(const PciAddr& o) const {
    if (domain != o.domain) return domain < o.domain;
    if (bus != o.bus) return bus < o.bus;
    if (dev != o.dev) return dev < o.dev;
    return func < o.func;
}
bool PciAddr::operator==(const PciAddr& o) const {
    return domain == o.domain && bus == o.bus && dev == o.dev && func == o.func;
}

int64_t monoNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

std::string hex(const uint8_t* p, size_t n) {
    std::string s;
    char b[4];
    for (size_t i = 0; i < n; i++) { snprintf(b, sizeof b, "%02x", p[i]); s += b; }
    return s;
}

bool Gpu::hasExt(const char* e) const {
    return std::find(exts.begin(), exts.end(), std::string(e)) != exts.end();
}

uint32_t Gpu::findMemType(uint32_t bits, VkMemoryPropertyFlags req,
                          VkMemoryPropertyFlags avoid) const {
    for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
        if (!(bits & (1u << i))) continue;
        VkMemoryPropertyFlags f = memProps.memoryTypes[i].propertyFlags;
        if ((f & req) == req && (f & avoid) == 0) return i;
    }
    return ~0u;
}

void Gpu::vramBudget(uint64_t& budget, uint64_t& usage) const {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT b{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &b};
    vkGetPhysicalDeviceMemoryProperties2(phys, &p);
    budget = usage = 0;
    for (uint32_t h = 0; h < p.memoryProperties.memoryHeapCount; h++) {
        if (p.memoryProperties.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
            // largest device-local heap
            if (b.heapBudget[h] > budget) { budget = b.heapBudget[h]; usage = b.heapUsage[h]; }
        }
    }
}

void Gpu::calibrate() {
    if (!getCalibrated) return;
    VkCalibratedTimestampInfoKHR info[2] = {
        {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, nullptr, VK_TIME_DOMAIN_DEVICE_KHR},
        {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, nullptr, VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR}};
    // take the sample with the smallest deviation out of 8
    uint64_t best = ~0ull;
    for (int i = 0; i < 8; i++) {
        uint64_t ts[2], dev = 0;
        if (getCalibrated(this->dev, 2, info, ts, &dev) != VK_SUCCESS) return;
        if (dev < best) { best = dev; calGpuTicks = ts[0]; calMonoNs = int64_t(ts[1]); }
    }
    calMaxDevNs = best;
    calibrated = true;
}

int64_t Gpu::toMonoNs(uint64_t ticks) const {
    double d = (double(int64_t(ticks - calGpuTicks))) * tsPeriodNs;
    return calMonoNs + int64_t(d);
}

Context::~Context() {
    for (auto& g : gpus)
        if (g.dev) { vkDeviceWaitIdle(g.dev); vkDestroyDevice(g.dev, nullptr); }
    if (inst) vkDestroyInstance(inst, nullptr);
}

static bool createDevice(Gpu& g, std::string& err) {
    uint32_t n = 0;
    vkEnumerateDeviceExtensionProperties(g.phys, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> ep(n);
    vkEnumerateDeviceExtensionProperties(g.phys, nullptr, &n, ep.data());
    for (auto& e : ep) g.exts.push_back(e.extensionName);

    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &qn, nullptr);
    std::vector<VkQueueFamilyProperties> qf(qn);
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &qn, qf.data());
    for (uint32_t i = 0; i < qn; i++) {
        auto f = qf[i].queueFlags;
        if (g.gfxFam == ~0u && (f & VK_QUEUE_GRAPHICS_BIT)) g.gfxFam = i;
        // pure copy-engine family: transfer only (no gfx/compute/video)
        if (g.xferFam == ~0u && (f & VK_QUEUE_TRANSFER_BIT) &&
            !(f & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) &&
            !(f & (VK_QUEUE_VIDEO_DECODE_BIT_KHR | VK_QUEUE_VIDEO_ENCODE_BIT_KHR)) &&
            qf[i].timestampValidBits >= 36)
            g.xferFam = i;
    }
    if (g.gfxFam == ~0u) { err = "no graphics queue family"; return false; }
    if (g.xferFam == ~0u) g.xferFam = g.gfxFam;  // fallback, noted in output
    float prio[2] = {1.0f, 0.5f};
    std::vector<VkDeviceQueueCreateInfo> qci;
    uint32_t gfxCount = std::min<uint32_t>(2, qf[g.gfxFam].queueCount);
    qci.push_back({VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, g.gfxFam, gfxCount, prio});
    if (g.xferFam != g.gfxFam)
        qci.push_back({VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, g.xferFam, 1, prio});

    std::vector<const char*> want = {
        VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
        VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
        VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME};
    std::vector<const char*> en;
    for (auto w : want) if (g.hasExt(w)) en.push_back(w);

    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
    vkGetPhysicalDeviceFeatures2(g.phys, &f2);
    VkPhysicalDeviceVulkan12Features e12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    e12.timelineSemaphore = f12.timelineSemaphore;
    e12.bufferDeviceAddress = f12.bufferDeviceAddress;
    e12.bufferDeviceAddressCaptureReplay = f12.bufferDeviceAddressCaptureReplay;
    e12.hostQueryReset = f12.hostQueryReset;
    if (!e12.timelineSemaphore || !e12.hostQueryReset) {
        err = "timelineSemaphore/hostQueryReset not supported"; return false;
    }
    VkPhysicalDeviceFeatures2 e2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &e12};
    e2.features.shaderStorageImageWriteWithoutFormat = f2.features.shaderStorageImageWriteWithoutFormat;
    e2.features.shaderInt64 = f2.features.shaderInt64;

    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &e2};
    dci.queueCreateInfoCount = uint32_t(qci.size());
    dci.pQueueCreateInfos = qci.data();
    dci.enabledExtensionCount = uint32_t(en.size());
    dci.ppEnabledExtensionNames = en.data();
    VkResult r = vkCreateDevice(g.phys, &dci, nullptr, &g.dev);
    if (r != VK_SUCCESS) { err = std::string("vkCreateDevice: ") + vkResultStr(r); return false; }
    vkGetDeviceQueue(g.dev, g.gfxFam, 0, &g.gfxQ);
    vkGetDeviceQueue(g.dev, g.gfxFam, gfxCount > 1 ? 1 : 0, &g.gfxQ2);
    vkGetDeviceQueue(g.dev, g.xferFam, 0, &g.xferQ);

#define LOAD(field, name) g.field = (decltype(g.field))vkGetDeviceProcAddr(g.dev, name)
    LOAD(getHostPtrProps, "vkGetMemoryHostPointerPropertiesEXT");
    LOAD(getMemoryFd, "vkGetMemoryFdKHR");
    LOAD(getMemoryFdProps, "vkGetMemoryFdPropertiesKHR");
    LOAD(getSemaphoreFd, "vkGetSemaphoreFdKHR");
    LOAD(importSemaphoreFd, "vkImportSemaphoreFdKHR");
    LOAD(getCalibrated, "vkGetCalibratedTimestampsKHR");
#undef LOAD
    g.calibrate();
    return true;
}

bool createContext(Context& ctx, std::string gpu0Pci, std::string gpu1Pci, std::string& err) {
    if (gpu0Pci.empty() && getenv("O2G_GPU0")) gpu0Pci = getenv("O2G_GPU0");
    if (gpu1Pci.empty() && getenv("O2G_GPU1")) gpu1Pci = getenv("O2G_GPU1");

    VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    ai.pApplicationName = "open2gpu-linktest";
    ai.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &ai;
    VkResult r = vkCreateInstance(&ici, nullptr, &ctx.inst);
    if (r != VK_SUCCESS) { err = std::string("vkCreateInstance: ") + vkResultStr(r); return false; }

    uint32_t n = 0;
    vkEnumeratePhysicalDevices(ctx.inst, &n, nullptr);
    std::vector<VkPhysicalDevice> pds(n);
    vkEnumeratePhysicalDevices(ctx.inst, &n, pds.data());

    std::vector<Gpu> cands;
    for (auto pd : pds) {
        Gpu g;
        g.phys = pd;
        VkPhysicalDevicePCIBusInfoPropertiesEXT pci{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT};
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT, &pci};
        VkPhysicalDeviceIDProperties idp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES, &hp};
        VkPhysicalDeviceDriverProperties drv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES, &idp};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drv};
        // only chain pci/host structs if supported
        uint32_t en = 0;
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &en, nullptr);
        std::vector<VkExtensionProperties> ep(en);
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &en, ep.data());
        bool hasPci = false, hasHost = false;
        for (auto& e : ep) {
            if (!strcmp(e.extensionName, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME)) hasPci = true;
            if (!strcmp(e.extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME)) hasHost = true;
        }
        if (!hasPci) hp.pNext = nullptr;
        if (!hasHost) idp.pNext = hasPci ? (void*)&pci : nullptr;
        vkGetPhysicalDeviceProperties2(pd, &p2);
        if (p2.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU || !hasPci) continue;
        g.name = p2.properties.deviceName;
        g.driverName = drv.driverName;
        g.driverInfo = drv.driverInfo;
        g.apiVersion = p2.properties.apiVersion;
        g.pci.domain = pci.pciDomain; g.pci.bus = pci.pciBus;
        g.pci.dev = pci.pciDevice; g.pci.func = pci.pciFunction;
        memcpy(g.deviceUUID, idp.deviceUUID, 16);
        memcpy(g.driverUUID, idp.driverUUID, 16);
        g.tsPeriodNs = p2.properties.limits.timestampPeriod;
        if (hasHost) g.minHostAlign = hp.minImportedHostPointerAlignment;
        vkGetPhysicalDeviceMemoryProperties(pd, &g.memProps);
        cands.push_back(g);
    }
    std::sort(cands.begin(), cands.end(), [](const Gpu& a, const Gpu& b) { return a.pci < b.pci; });

    auto pick = [&](const std::string& want, int fallbackIdx, Gpu& out) -> bool {
        if (!want.empty()) {
            PciAddr a;
            if (!a.parse(want)) { err = "bad PCI address: " + want; return false; }
            for (auto& c : cands) if (c.pci == a) { out = c; return true; }
            err = "no GPU at PCI " + want; return false;
        }
        if (fallbackIdx >= (int)cands.size()) { err = "need 2 GPUs, found " + std::to_string(cands.size()); return false; }
        out = cands[fallbackIdx];
        return true;
    };
    Gpu g0, g1;
    if (!pick(gpu0Pci, 0, g0)) return false;
    if (!pick(gpu1Pci, 1, g1)) return false;
    if (g0.pci == g1.pci) { err = "GPU0 and GPU1 are the same device"; return false; }
    g0.index = 0; g1.index = 1;
    ctx.gpus = {g0, g1};
    for (auto& g : ctx.gpus) {
        std::string e;
        if (!createDevice(g, e)) { err = "GPU" + std::to_string(g.index) + ": " + e; return false; }
    }
    return true;
}

Buffer createBuffer(Gpu& g, VkDeviceSize size, VkBufferUsageFlags usage,
                    VkMemoryPropertyFlags req, VkMemoryPropertyFlags avoid,
                    VkBufferCreateFlags flags, const void* bufNext, const void* allocNext) {
    Buffer b;
    b.size = size;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, bufNext, flags, size, usage,
                           VK_SHARING_MODE_EXCLUSIVE};
    O2G_VK(vkCreateBuffer(g.dev, &bci, nullptr, &b.buf));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(g.dev, b.buf, &mr);
    uint32_t t = g.findMemType(mr.memoryTypeBits, req, avoid);
    if (t == ~0u) t = g.findMemType(mr.memoryTypeBits, req, 0);
    if (t == ~0u) { vkDestroyBuffer(g.dev, b.buf, nullptr); throw VkErr("no memory type", VK_ERROR_FEATURE_NOT_PRESENT); }
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, allocNext, mr.size, t};
    VkResult r = vkAllocateMemory(g.dev, &mai, nullptr, &b.mem);
    if (r != VK_SUCCESS) { vkDestroyBuffer(g.dev, b.buf, nullptr); throw VkErr("vkAllocateMemory", r); }
    O2G_VK(vkBindBufferMemory(g.dev, b.buf, b.mem, 0));
    b.memType = t;
    b.flags = g.memProps.memoryTypes[t].propertyFlags;
    if (b.flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) O2G_VK(vkMapMemory(g.dev, b.mem, 0, VK_WHOLE_SIZE, 0, &b.map));
    return b;
}

void destroyBuffer(Gpu& g, Buffer& b) {
    if (b.buf) vkDestroyBuffer(g.dev, b.buf, nullptr);
    if (b.mem) vkFreeMemory(g.dev, b.mem, nullptr);
    b = Buffer{};
}

void invalidate(Gpu& g, const Buffer& b) {
    if (b.flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) return;
    VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, b.mem, 0, VK_WHOLE_SIZE};
    vkInvalidateMappedMemoryRanges(g.dev, 1, &r);
}
void flush(Gpu& g, const Buffer& b) {
    if (b.flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) return;
    VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, b.mem, 0, VK_WHOLE_SIZE};
    vkFlushMappedMemoryRanges(g.dev, 1, &r);
}

Image createImage(Gpu& g, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
                  std::vector<uint32_t> families) {
    Image i;
    i.w = w; i.h = h; i.fmt = fmt;
    std::sort(families.begin(), families.end());
    families.erase(std::unique(families.begin(), families.end()), families.end());
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = fmt;
    ci.extent = {w, h, 1};
    ci.mipLevels = 1; ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = families.size() > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
    ci.queueFamilyIndexCount = families.size() > 1 ? uint32_t(families.size()) : 0;
    ci.pQueueFamilyIndices = families.size() > 1 ? families.data() : nullptr;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    O2G_VK(vkCreateImage(g.dev, &ci, nullptr, &i.img));
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(g.dev, i.img, &mr);
    uint32_t t = g.findMemType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, t};
    VkResult r = vkAllocateMemory(g.dev, &mai, nullptr, &i.mem);
    if (r != VK_SUCCESS) { vkDestroyImage(g.dev, i.img, nullptr); throw VkErr("vkAllocateMemory(image)", r); }
    O2G_VK(vkBindImageMemory(g.dev, i.img, i.mem, 0));
    if (usage & VK_IMAGE_USAGE_STORAGE_BIT) {
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = i.img;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = fmt;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        O2G_VK(vkCreateImageView(g.dev, &vci, nullptr, &i.view));
    }
    return i;
}

void destroyImage(Gpu& g, Image& i) {
    if (i.view) vkDestroyImageView(g.dev, i.view, nullptr);
    if (i.img) vkDestroyImage(g.dev, i.img, nullptr);
    if (i.mem) vkFreeMemory(g.dev, i.mem, nullptr);
    i = Image{};
}

void submitOnce(Gpu& g, VkQueue q, uint32_t family, const std::function<void(VkCommandBuffer)>& rec) {
    VkCommandPool pool;
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, family};
    O2G_VK(vkCreateCommandPool(g.dev, &pci, nullptr, &pool));
    VkCommandBuffer cb;
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                    VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    O2G_VK(vkAllocateCommandBuffers(g.dev, &cai, &cb));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    O2G_VK(vkBeginCommandBuffer(cb, &bi));
    rec(cb);
    O2G_VK(vkEndCommandBuffer(cb));
    VkFence f;
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    O2G_VK(vkCreateFence(g.dev, &fci, nullptr, &f));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    O2G_VK(vkQueueSubmit(q, 1, &si, f));
    VkResult r = vkWaitForFences(g.dev, 1, &f, VK_TRUE, 5000000000ull);
    vkDestroyFence(g.dev, f, nullptr);
    vkDestroyCommandPool(g.dev, pool, nullptr);
    if (r != VK_SUCCESS) throw VkErr("submitOnce wait", r);
}

VkSemaphore createTimeline(Gpu& g, uint64_t initial) {
    VkSemaphoreTypeCreateInfo t{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr,
                                VK_SEMAPHORE_TYPE_TIMELINE, initial};
    VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &t};
    VkSemaphore s;
    O2G_VK(vkCreateSemaphore(g.dev, &ci, nullptr, &s));
    return s;
}

VkResult waitTimeline(Gpu& g, VkSemaphore s, uint64_t value, uint64_t timeoutNs) {
    VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    wi.semaphoreCount = 1;
    wi.pSemaphores = &s;
    wi.pValues = &value;
    return vkWaitSemaphores(g.dev, &wi, timeoutNs);
}

ComputePipe createComputePipe(Gpu& g, const uint32_t* spv, size_t bytes,
                              std::vector<VkDescriptorType> bindings, uint32_t pushBytes,
                              uint32_t maxSets) {
    ComputePipe p;
    std::vector<VkDescriptorSetLayoutBinding> b;
    for (uint32_t i = 0; i < bindings.size(); i++)
        b.push_back({i, bindings[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    VkDescriptorSetLayoutCreateInfo dci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dci.bindingCount = uint32_t(b.size());
    dci.pBindings = b.data();
    O2G_VK(vkCreateDescriptorSetLayout(g.dev, &dci, nullptr, &p.dsl));
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, pushBytes};
    VkPipelineLayoutCreateInfo lci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    lci.setLayoutCount = 1;
    lci.pSetLayouts = &p.dsl;
    lci.pushConstantRangeCount = pushBytes ? 1 : 0;
    lci.pPushConstantRanges = &pcr;
    O2G_VK(vkCreatePipelineLayout(g.dev, &lci, nullptr, &p.layout));
    VkShaderModuleCreateInfo sci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, bytes, spv};
    VkShaderModule sm;
    O2G_VK(vkCreateShaderModule(g.dev, &sci, nullptr, &sm));
    VkComputePipelineCreateInfo cci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                 VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", nullptr};
    cci.layout = p.layout;
    VkResult r = vkCreateComputePipelines(g.dev, VK_NULL_HANDLE, 1, &cci, nullptr, &p.pipe);
    vkDestroyShaderModule(g.dev, sm, nullptr);
    O2G_VK(r);
    if (!bindings.empty() && maxSets) {
        std::vector<VkDescriptorPoolSize> ps;
        for (auto t : bindings) ps.push_back({t, maxSets});
        VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pci.maxSets = maxSets;
        pci.poolSizeCount = uint32_t(ps.size());
        pci.pPoolSizes = ps.data();
        O2G_VK(vkCreateDescriptorPool(g.dev, &pci, nullptr, &p.pool));
    }
    return p;
}

void destroyComputePipe(Gpu& g, ComputePipe& p) {
    if (p.pool) vkDestroyDescriptorPool(g.dev, p.pool, nullptr);
    if (p.pipe) vkDestroyPipeline(g.dev, p.pipe, nullptr);
    if (p.layout) vkDestroyPipelineLayout(g.dev, p.layout, nullptr);
    if (p.dsl) vkDestroyDescriptorSetLayout(g.dev, p.dsl, nullptr);
    p = ComputePipe{};
}

}  // namespace o2g
