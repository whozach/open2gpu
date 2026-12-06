// Open2GPU core: Vulkan error checking. SPDX-License-Identifier: MIT
#include "vk/check.h"

namespace o2g::core {

const char* resultName(VkResult r) {
    switch (r) {
#define O2G_CASE(x) \
    case x:         \
        return #x;
        O2G_CASE(VK_SUCCESS)
        O2G_CASE(VK_NOT_READY)
        O2G_CASE(VK_TIMEOUT)
        O2G_CASE(VK_EVENT_SET)
        O2G_CASE(VK_EVENT_RESET)
        O2G_CASE(VK_INCOMPLETE)
        O2G_CASE(VK_ERROR_OUT_OF_HOST_MEMORY)
        O2G_CASE(VK_ERROR_OUT_OF_DEVICE_MEMORY)
        O2G_CASE(VK_ERROR_INITIALIZATION_FAILED)
        O2G_CASE(VK_ERROR_DEVICE_LOST)
        O2G_CASE(VK_ERROR_MEMORY_MAP_FAILED)
        O2G_CASE(VK_ERROR_LAYER_NOT_PRESENT)
        O2G_CASE(VK_ERROR_EXTENSION_NOT_PRESENT)
        O2G_CASE(VK_ERROR_FEATURE_NOT_PRESENT)
        O2G_CASE(VK_ERROR_INCOMPATIBLE_DRIVER)
        O2G_CASE(VK_ERROR_TOO_MANY_OBJECTS)
        O2G_CASE(VK_ERROR_FORMAT_NOT_SUPPORTED)
        O2G_CASE(VK_ERROR_FRAGMENTED_POOL)
        O2G_CASE(VK_ERROR_UNKNOWN)
        O2G_CASE(VK_ERROR_OUT_OF_POOL_MEMORY)
        O2G_CASE(VK_ERROR_INVALID_EXTERNAL_HANDLE)
        O2G_CASE(VK_ERROR_FRAGMENTATION)
        O2G_CASE(VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS)
#undef O2G_CASE
        default:
            return "VK_RESULT_OTHER";
    }
}

VulkanError::VulkanError(const std::string& what, VkResult r)
    : std::runtime_error(what), result(r) {}

void throwVulkan(const char* expr, VkResult r) {
    throw VulkanError(std::string(expr) + " failed: " + resultName(r) + " (" +
                          std::to_string(static_cast<int>(r)) + ")",
                      r);
}

}  // namespace o2g::core
