// Open2GPU layer: copy the game's VkDeviceCreateInfo pNext chain for the twin
// device. SPDX-License-Identifier: MIT
//
// The twin must enable the same features as the game's device, so its create
// info gets a copy of the game's feature structs. Only structs whose size is
// known here are copied; the loader's own structs are left out (the loader
// adds fresh ones). Anything else, including a device-group create info, stops
// the copy: the layer then does not create a twin rather than guess.
#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace o2g::layer {

inline size_t knownStructSize(VkStructureType t) {
    switch (t) {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2: return sizeof(VkPhysicalDeviceFeatures2);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES: return sizeof(VkPhysicalDeviceVulkan11Features);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES: return sizeof(VkPhysicalDeviceVulkan12Features);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES: return sizeof(VkPhysicalDeviceVulkan13Features);
#ifdef VK_VERSION_1_4  // headers older than 1.4 (Ubuntu 24.04: 1.3.275) do not know it
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES: return sizeof(VkPhysicalDeviceVulkan14Features);
#endif
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES:
            return sizeof(VkPhysicalDeviceTimelineSemaphoreFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES:
            return sizeof(VkPhysicalDeviceSynchronization2Features);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES:
            return sizeof(VkPhysicalDeviceBufferDeviceAddressFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES:
            return sizeof(VkPhysicalDeviceDynamicRenderingFeatures);
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES:
            return sizeof(VkPhysicalDeviceDescriptorIndexingFeatures);
        default: return 0;
    }
}

class ChainCopy {
public:
    // Returns false (and keeps nothing) if the chain holds a struct that is
    // not copied; `why` names it.
    bool copy(const void* pNext, std::string* why = nullptr) {
        bufs_.clear();
        head_ = nullptr;
        VkBaseOutStructure* tail = nullptr;
        for (auto* s = static_cast<const VkBaseInStructure*>(pNext); s; s = s->pNext) {
            if (s->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO) continue;  // the loader's own
            size_t size = knownStructSize(s->sType);
            if (size == 0) {
                if (why) *why = "struct sType " + std::to_string(static_cast<int>(s->sType)) + " in the game's device chain";
                bufs_.clear();
                head_ = nullptr;
                return false;
            }
            std::unique_ptr<uint8_t[]> b(new uint8_t[size]);
            std::memcpy(b.get(), s, size);
            auto* out = reinterpret_cast<VkBaseOutStructure*>(b.get());
            out->pNext = nullptr;
            if (tail)
                tail->pNext = out;
            else
                head_ = out;
            tail = out;
            bufs_.push_back(std::move(b));
        }
        return true;
    }
    const void* head() const { return head_; }
    size_t size() const { return bufs_.size(); }

private:
    std::vector<std::unique_ptr<uint8_t[]>> bufs_;
    const void* head_ = nullptr;
};

}  // namespace o2g::layer
