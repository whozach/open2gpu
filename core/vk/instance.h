// Open2GPU core: Vulkan instance and GPU discovery. SPDX-License-Identifier: MIT
//
// GPUs are identified by PCI address, never by Vulkan enumeration order
// (the order can change between drivers, layers and boots).
#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <string>
#include <vector>

namespace o2g::core {

struct PciAddress {
    uint32_t domain = 0, bus = 0, device = 0, function = 0;

    std::string str() const;  // "0000:07:00.0"
    // Accepts "07:00.0", "0000:07:00.0" or nvidia-smi's "00000000:07:00.0".
    static bool parse(const std::string& text, PciAddress& out);
    bool operator<(const PciAddress& o) const;
    bool operator==(const PciAddress& o) const;
};

struct GpuInfo {
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    PciAddress pci;
    std::string name;
    std::string driverName, driverInfo;
    VkPhysicalDeviceType type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
    uint32_t apiVersion = 0;
    uint64_t deviceLocalBytes = 0;  // size of the largest device-local heap
    // Position in the PCI-sorted list: "gpu0" = lowest PCI address.
    int ordinal = -1;
};

class Instance {
public:
    struct Options {
        bool validation = false;  // enable VK_LAYER_KHRONOS_validation if present
        const char* appName = "open2gpu";
    };

    explicit Instance(const Options& opts);
    ~Instance();
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;

    VkInstance handle() const { return inst_; }
    bool validationEnabled() const { return validation_; }

    // Real GPUs (no CPU/software devices) that report a PCI address, sorted
    // by PCI address.
    const std::vector<GpuInfo>& gpus() const { return gpus_; }

    // Picks one GPU. 'spec' is a PCI address ("07:00.0") or an alias
    // "gpu0"/"gpu1"/"0"/"1" (n-th GPU by PCI address). The env vars
    // O2G_GPU0 / O2G_GPU1 (PCI addresses) override what the aliases mean.
    // Throws std::runtime_error with a readable message if not found.
    const GpuInfo& select(const std::string& spec) const;

private:
    VkInstance inst_ = VK_NULL_HANDLE;
    bool validation_ = false;
    std::vector<GpuInfo> gpus_;
};

}  // namespace o2g::core
