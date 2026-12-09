// Open2GPU layer: the next layer's entry points, per instance and per device.
// Filled once when the instance or device is created, read-only afterwards.
// A NULL entry means the layer below does not have that command; the layer
// then never offers its own hook for it. SPDX-License-Identifier: MIT
#pragma once

#include <vulkan/vulkan.h>

namespace o2g::layer {

struct InstanceDispatch {
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr = nullptr;
    PFN_vkDestroyInstance DestroyInstance = nullptr;
    PFN_vkEnumeratePhysicalDevices EnumeratePhysicalDevices = nullptr;
    PFN_vkEnumeratePhysicalDeviceGroups EnumeratePhysicalDeviceGroups = nullptr;
    PFN_vkEnumeratePhysicalDeviceGroupsKHR EnumeratePhysicalDeviceGroupsKHR = nullptr;
    PFN_vkGetPhysicalDeviceProperties GetPhysicalDeviceProperties = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties GetPhysicalDeviceQueueFamilyProperties = nullptr;
    PFN_vkEnumerateDeviceExtensionProperties EnumerateDeviceExtensionProperties = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties = nullptr;
    PFN_vkGetPhysicalDeviceProperties2 GetPhysicalDeviceProperties2 = nullptr;  // content: host import alignment
    // present path: synchronization2 support, swapchain usage the surface allows
    PFN_vkGetPhysicalDeviceFeatures2 GetPhysicalDeviceFeatures2 = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR GetPhysicalDeviceSurfaceCapabilitiesKHR = nullptr;

    void fill(VkInstance instance, PFN_vkGetInstanceProcAddr gipa) {
        GetInstanceProcAddr = gipa;
#define O2G_I(name) name = reinterpret_cast<PFN_vk##name>(gipa(instance, "vk" #name))
        O2G_I(DestroyInstance);
        O2G_I(EnumeratePhysicalDevices);
        O2G_I(EnumeratePhysicalDeviceGroups);
        O2G_I(EnumeratePhysicalDeviceGroupsKHR);
        O2G_I(GetPhysicalDeviceProperties);
        O2G_I(GetPhysicalDeviceQueueFamilyProperties);
        O2G_I(EnumerateDeviceExtensionProperties);
        O2G_I(GetPhysicalDeviceMemoryProperties);
        O2G_I(GetPhysicalDeviceProperties2);
        O2G_I(GetPhysicalDeviceFeatures2);
        O2G_I(GetPhysicalDeviceSurfaceCapabilitiesKHR);
#undef O2G_I
        if (!GetPhysicalDeviceFeatures2)
            GetPhysicalDeviceFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
                gipa(instance, "vkGetPhysicalDeviceFeatures2KHR"));
        if (!GetPhysicalDeviceProperties2)
            GetPhysicalDeviceProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
                gipa(instance, "vkGetPhysicalDeviceProperties2KHR"));
    }
};

struct DeviceDispatch {
    PFN_vkGetDeviceProcAddr GetDeviceProcAddr = nullptr;
    PFN_vkDestroyDevice DestroyDevice = nullptr;
    PFN_vkGetDeviceQueue GetDeviceQueue = nullptr;
    PFN_vkGetDeviceQueue2 GetDeviceQueue2 = nullptr;
    PFN_vkQueueSubmit QueueSubmit = nullptr;
    PFN_vkQueueSubmit2 QueueSubmit2 = nullptr;
    PFN_vkQueueSubmit2KHR QueueSubmit2KHR = nullptr;
    PFN_vkCreateSwapchainKHR CreateSwapchainKHR = nullptr;
    PFN_vkDestroySwapchainKHR DestroySwapchainKHR = nullptr;
    PFN_vkGetSwapchainImagesKHR GetSwapchainImagesKHR = nullptr;
    PFN_vkAcquireNextImageKHR AcquireNextImageKHR = nullptr;
    PFN_vkAcquireNextImage2KHR AcquireNextImage2KHR = nullptr;
    PFN_vkQueuePresentKHR QueuePresentKHR = nullptr;
    // used by the routing path (src/submit_plan.h) for the game's device and the twin
    PFN_vkQueueWaitIdle QueueWaitIdle = nullptr;
    PFN_vkDeviceWaitIdle DeviceWaitIdle = nullptr;
    PFN_vkCreateSemaphore CreateSemaphore = nullptr;
    PFN_vkDestroySemaphore DestroySemaphore = nullptr;
    PFN_vkGetSemaphoreCounterValue GetSemaphoreCounterValue = nullptr;
    PFN_vkWaitSemaphores WaitSemaphores = nullptr;
    PFN_vkSignalSemaphore SignalSemaphore = nullptr;  // the host-relay hand-off (src/sem_handoff.h)
    PFN_vkGetSemaphoreFdKHR GetSemaphoreFdKHR = nullptr;
    PFN_vkImportSemaphoreFdKHR ImportSemaphoreFdKHR = nullptr;
    PFN_vkCreateCommandPool CreateCommandPool = nullptr;
    PFN_vkDestroyCommandPool DestroyCommandPool = nullptr;
    PFN_vkResetCommandPool ResetCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers = nullptr;
    PFN_vkFreeCommandBuffers FreeCommandBuffers = nullptr;
    PFN_vkBeginCommandBuffer BeginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer EndCommandBuffer = nullptr;
    PFN_vkResetCommandBuffer ResetCommandBuffer = nullptr;
    // used by the present path for the twin's images
    PFN_vkCreateImage CreateImage = nullptr;
    PFN_vkDestroyImage DestroyImage = nullptr;
    PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements = nullptr;
    PFN_vkAllocateMemory AllocateMemory = nullptr;
    PFN_vkFreeMemory FreeMemory = nullptr;
    PFN_vkBindImageMemory BindImageMemory = nullptr;
    PFN_vkCmdPipelineBarrier2 CmdPipelineBarrier2 = nullptr;  // the twin images' layouts around the link's copy
    // the content slice (src/twin_content.h): recorded again on the twin, and the game's memory maps
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier = nullptr;
    PFN_vkCmdClearColorImage CmdClearColorImage = nullptr;
    PFN_vkCmdCopyImage CmdCopyImage = nullptr;
    PFN_vkMapMemory MapMemory = nullptr;
    // buffers (build-order step 2): twins, their copies, update and fill; shared host memory
    PFN_vkCreateBuffer CreateBuffer = nullptr;
    PFN_vkDestroyBuffer DestroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements = nullptr;
    PFN_vkBindBufferMemory BindBufferMemory = nullptr;
    PFN_vkCmdCopyBuffer CmdCopyBuffer = nullptr;
    PFN_vkCmdCopyBufferToImage CmdCopyBufferToImage = nullptr;
    PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer = nullptr;
    PFN_vkCmdUpdateBuffer CmdUpdateBuffer = nullptr;
    PFN_vkCmdFillBuffer CmdFillBuffer = nullptr;
    PFN_vkGetMemoryHostPointerPropertiesEXT GetMemoryHostPointerPropertiesEXT = nullptr;  // optional: sharing

    // Every command the routing path needs is there (the hand-off's own: canHandOff(), src/sem_handoff.h).
    bool canRoute() const {
        return QueueSubmit && QueueWaitIdle && DeviceWaitIdle && CreateSemaphore && DestroySemaphore &&
               GetSemaphoreCounterValue && WaitSemaphores &&
               CreateCommandPool && DestroyCommandPool && ResetCommandPool && AllocateCommandBuffers &&
               FreeCommandBuffers && BeginCommandBuffer && EndCommandBuffer && ResetCommandBuffer;
    }

    // Every command the present path needs on the twin is there.
    bool canCross() const {
        return CreateImage && DestroyImage && GetImageMemoryRequirements && AllocateMemory && FreeMemory &&
               BindImageMemory && CmdPipelineBarrier2;
    }

    // Every command the content slice needs on this device is there.
    bool canContent() const {
        return canCross() && CmdPipelineBarrier && CmdClearColorImage && CmdCopyImage && MapMemory && CreateBuffer &&
               DestroyBuffer && GetBufferMemoryRequirements && BindBufferMemory && CmdCopyBuffer &&
               CmdCopyBufferToImage && CmdCopyImageToBuffer && CmdUpdateBuffer && CmdFillBuffer;
    }

    void fill(VkDevice device, PFN_vkGetDeviceProcAddr gdpa) {
        GetDeviceProcAddr = gdpa;
#define O2G_D(name) name = reinterpret_cast<PFN_vk##name>(gdpa(device, "vk" #name))
        O2G_D(DestroyDevice);
        O2G_D(GetDeviceQueue);
        O2G_D(GetDeviceQueue2);
        O2G_D(QueueSubmit);
        O2G_D(QueueSubmit2);
        O2G_D(QueueSubmit2KHR);
        O2G_D(CreateSwapchainKHR);
        O2G_D(DestroySwapchainKHR);
        O2G_D(GetSwapchainImagesKHR);
        O2G_D(AcquireNextImageKHR);
        O2G_D(AcquireNextImage2KHR);
        O2G_D(QueuePresentKHR);
        O2G_D(QueueWaitIdle);
        O2G_D(DeviceWaitIdle);
        O2G_D(CreateSemaphore);
        O2G_D(DestroySemaphore);
        O2G_D(GetSemaphoreCounterValue);
        O2G_D(WaitSemaphores);
        O2G_D(SignalSemaphore);
        O2G_D(GetSemaphoreFdKHR);
        O2G_D(ImportSemaphoreFdKHR);
        O2G_D(CreateCommandPool);
        O2G_D(DestroyCommandPool);
        O2G_D(ResetCommandPool);
        O2G_D(AllocateCommandBuffers);
        O2G_D(FreeCommandBuffers);
        O2G_D(BeginCommandBuffer);
        O2G_D(EndCommandBuffer);
        O2G_D(ResetCommandBuffer);
        O2G_D(CreateImage);
        O2G_D(DestroyImage);
        O2G_D(GetImageMemoryRequirements);
        O2G_D(AllocateMemory);
        O2G_D(FreeMemory);
        O2G_D(BindImageMemory);
        O2G_D(CmdPipelineBarrier2);
        O2G_D(CmdPipelineBarrier);
        O2G_D(CmdClearColorImage);
        O2G_D(CmdCopyImage);
        O2G_D(MapMemory);
        O2G_D(CreateBuffer);
        O2G_D(DestroyBuffer);
        O2G_D(GetBufferMemoryRequirements);
        O2G_D(BindBufferMemory);
        O2G_D(CmdCopyBuffer);
        O2G_D(CmdCopyBufferToImage);
        O2G_D(CmdCopyImageToBuffer);
        O2G_D(CmdUpdateBuffer);
        O2G_D(CmdFillBuffer);
        O2G_D(GetMemoryHostPointerPropertiesEXT);
#undef O2G_D
        if (!CmdPipelineBarrier2)
            CmdPipelineBarrier2 = reinterpret_cast<PFN_vkCmdPipelineBarrier2>(gdpa(device, "vkCmdPipelineBarrier2KHR"));
        // 1.2 core names, or the extension's on older drivers
        if (!GetSemaphoreCounterValue)
            GetSemaphoreCounterValue =
                reinterpret_cast<PFN_vkGetSemaphoreCounterValue>(gdpa(device, "vkGetSemaphoreCounterValueKHR"));
        if (!WaitSemaphores)
            WaitSemaphores = reinterpret_cast<PFN_vkWaitSemaphores>(gdpa(device, "vkWaitSemaphoresKHR"));
        if (!SignalSemaphore)
            SignalSemaphore = reinterpret_cast<PFN_vkSignalSemaphore>(gdpa(device, "vkSignalSemaphoreKHR"));
    }
};

}  // namespace o2g::layer
