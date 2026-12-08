// Open2GPU layer: the smallest Vulkan program for the loader-wording test
// (tests/run_loader_wording_test.sh). It creates an instance and a device on
// the first physical device and destroys them; the loader's VK_LOADER_DEBUG=layer
// output is what the test reads. Run only through run_loader_wording_test.sh (a sandbox
// with no GPU device nodes) with the fake driver.
// SPDX-License-Identifier: MIT
#include <vulkan/vulkan.h>

#include <dlfcn.h>

#include <cstdint>
#include <cstdio>

int main() {
    void* vk = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!vk) { std::printf("PROBE no loader\n"); return 77; }
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(vk, "vkGetInstanceProcAddr"));
    auto createInstance = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "o2g-wording", 1, "o2g", 1, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app, 0, nullptr, 0, nullptr};
    VkInstance inst = VK_NULL_HANDLE;
    VkResult r = createInstance(&ci, nullptr, &inst);
    std::printf("PROBE vkCreateInstance %d\n", r);
    if (r != VK_SUCCESS) return 1;
#define GET(name) auto name = reinterpret_cast<PFN_##name>(gipa(inst, #name))
    GET(vkEnumeratePhysicalDevices); GET(vkCreateDevice); GET(vkDestroyDevice); GET(vkDestroyInstance);
    uint32_t n = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    r = vkEnumeratePhysicalDevices(inst, &n, &pd);
    std::printf("PROBE devices %u (%d)\n", n, r);
    int rc = 1;
    if ((r == VK_SUCCESS || r == VK_INCOMPLETE) && n) {
        float prio = 1.0f;
        VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &prio};
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &q, 0, nullptr, 0, nullptr, nullptr};
        VkDevice dev = VK_NULL_HANDLE;
        r = vkCreateDevice(pd, &dci, nullptr, &dev);
        std::printf("PROBE vkCreateDevice %d\n", r);
        if (r == VK_SUCCESS) { vkDestroyDevice(dev, nullptr); rc = 0; }
    }
    vkDestroyInstance(inst, nullptr);
    return rc;
}
