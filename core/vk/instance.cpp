// Open2GPU core: Vulkan instance and GPU discovery. SPDX-License-Identifier: MIT
#include "vk/instance.h"

#include "vk/check.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace o2g::core {

// ---------------------------------------------------------------- PciAddress

std::string PciAddress::str() const {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%04x:%02x:%02x.%x", domain, bus, device, function);
    return buf;
}

bool PciAddress::parse(const std::string& text, PciAddress& out) {
    // Split off "[domain:]bus:dev.fn".
    unsigned d = 0, b = 0, dv = 0, f = 0;
    char tail = 0;
    const size_t colons = std::count(text.begin(), text.end(), ':');
    int n = 0;
    if (colons == 2) {
        n = std::sscanf(text.c_str(), "%x:%x:%x.%x%c", &d, &b, &dv, &f, &tail);
        if (n != 4) return false;
    } else if (colons == 1) {
        n = std::sscanf(text.c_str(), "%x:%x.%x%c", &b, &dv, &f, &tail);
        if (n != 3) return false;
    } else {
        return false;
    }
    if (b > 0xff || dv > 0x1f || f > 7) return false;
    out = PciAddress{d, b, dv, f};
    return true;
}

bool PciAddress::operator<(const PciAddress& o) const {
    if (domain != o.domain) return domain < o.domain;
    if (bus != o.bus) return bus < o.bus;
    if (device != o.device) return device < o.device;
    return function < o.function;
}

bool PciAddress::operator==(const PciAddress& o) const {
    return domain == o.domain && bus == o.bus && device == o.device &&
           function == o.function;
}

// ------------------------------------------------------------------ Instance

namespace {

bool deviceHasExtension(VkPhysicalDevice pd, const char* name) {
    uint32_t n = 0;
    vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> exts(n);
    vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, exts.data());
    for (const auto& e : exts)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

bool layerPresent(const char* name) {
    uint32_t n = 0;
    vkEnumerateInstanceLayerProperties(&n, nullptr);
    std::vector<VkLayerProperties> layers(n);
    vkEnumerateInstanceLayerProperties(&n, layers.data());
    for (const auto& l : layers)
        if (std::strcmp(l.layerName, name) == 0) return true;
    return false;
}

}  // namespace

Instance::Instance(const Options& opts) {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = opts.appName;
    app.pEngineName = "open2gpu-core";
    app.apiVersion = VK_API_VERSION_1_3;

    const char* kValidation = "VK_LAYER_KHRONOS_validation";
    std::vector<const char*> layers;
    if (opts.validation) {
        if (layerPresent(kValidation)) {
            layers.push_back(kValidation);
            validation_ = true;
        } else {
            std::fprintf(stderr, "o2g: validation layer not installed, continuing without it\n");
        }
    }

    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    ci.enabledLayerCount = uint32_t(layers.size());
    ci.ppEnabledLayerNames = layers.data();
    O2G_CHECK(vkCreateInstance(&ci, nullptr, &inst_));

    uint32_t n = 0;
    O2G_CHECK(vkEnumeratePhysicalDevices(inst_, &n, nullptr));
    std::vector<VkPhysicalDevice> pds(n);
    O2G_CHECK(vkEnumeratePhysicalDevices(inst_, &n, pds.data()));

    for (VkPhysicalDevice pd : pds) {
        VkPhysicalDeviceProperties base{};
        vkGetPhysicalDeviceProperties(pd, &base);
        if (base.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) continue;
        if (base.apiVersion < VK_API_VERSION_1_3) continue;
        if (!deviceHasExtension(pd, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME)) continue;

        VkPhysicalDevicePCIBusInfoPropertiesEXT pci{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT};
        VkPhysicalDeviceDriverProperties drv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        drv.pNext = &pci;
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        props.pNext = &drv;
        vkGetPhysicalDeviceProperties2(pd, &props);

        GpuInfo g;
        g.phys = pd;
        g.pci = PciAddress{pci.pciDomain, pci.pciBus, pci.pciDevice, pci.pciFunction};
        g.name = base.deviceName;
        g.driverName = drv.driverName;
        g.driverInfo = drv.driverInfo;
        g.type = base.deviceType;
        g.apiVersion = base.apiVersion;

        VkPhysicalDeviceMemoryProperties mem{};
        vkGetPhysicalDeviceMemoryProperties(pd, &mem);
        for (uint32_t h = 0; h < mem.memoryHeapCount; ++h)
            if (mem.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                g.deviceLocalBytes = std::max<uint64_t>(g.deviceLocalBytes, mem.memoryHeaps[h].size);

        // The same GPU can show up twice (e.g. through two ICDs); keep one.
        bool dup = false;
        for (const auto& o : gpus_) dup |= (o.pci == g.pci);
        if (!dup) gpus_.push_back(std::move(g));
    }

    std::sort(gpus_.begin(), gpus_.end(),
              [](const GpuInfo& a, const GpuInfo& b) { return a.pci < b.pci; });
    for (size_t i = 0; i < gpus_.size(); ++i) gpus_[i].ordinal = int(i);
}

Instance::~Instance() {
    if (inst_) vkDestroyInstance(inst_, nullptr);
}

const GpuInfo& Instance::select(const std::string& spec) const {
    std::string want = spec;
    int alias = -1;
    if (spec == "gpu0" || spec == "0") alias = 0;
    if (spec == "gpu1" || spec == "1") alias = 1;
    if (alias >= 0) {
        const char* env = std::getenv(alias == 0 ? "O2G_GPU0" : "O2G_GPU1");
        if (env && *env) {
            want = env;
        } else {
            if (size_t(alias) >= gpus_.size())
                throw std::runtime_error("no " + spec + ": only " +
                                         std::to_string(gpus_.size()) + " GPU(s) found");
            return gpus_[size_t(alias)];
        }
    }
    PciAddress addr;
    if (!PciAddress::parse(want, addr))
        throw std::runtime_error("bad GPU '" + want +
                                 "': use gpu0, gpu1 or a PCI address like 07:00.0");
    for (const auto& g : gpus_)
        if (g.pci == addr) return g;
    // "07:00.0" form leaves the domain at 0; that is what we want here.
    throw std::runtime_error("no Vulkan GPU at PCI address " + addr.str());
}

}  // namespace o2g::core
