// Open2GPU core: Vulkan error checking. SPDX-License-Identifier: MIT
#pragma once

#include <vulkan/vulkan.h>

#include <stdexcept>
#include <string>

namespace o2g::core {

const char* resultName(VkResult r);

struct VulkanError : std::runtime_error {
    VkResult result;
    VulkanError(const std::string& what, VkResult r);
};

[[noreturn]] void throwVulkan(const char* expr, VkResult r);

}  // namespace o2g::core

// Throws o2g::core::VulkanError when a Vulkan call returns an error code
// (negative VkResult). Positive codes such as VK_TIMEOUT pass through.
#define O2G_CHECK(expr)                                                   \
    do {                                                                  \
        VkResult o2g_core_r_ = (expr);                                    \
        if (o2g_core_r_ < 0) ::o2g::core::throwVulkan(#expr, o2g_core_r_); \
    } while (0)
