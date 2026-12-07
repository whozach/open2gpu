// Open2GPU layer: every vkCmd* in the Vulkan headers the layer is built with,
// as an X-macro (O2G_VK_CMDS(X)). The build generates o2g_vk_cmds.h from
// vulkan_core.h (layer/CMakeLists.txt); a file compiled alone (the include
// check) gets a short stand-in list, and O2G_VK_CMDS_GENERATED is not set.
// SPDX-License-Identifier: MIT
#pragma once

#if defined(__has_include)
#if __has_include("o2g_vk_cmds.h")
#include "o2g_vk_cmds.h"
#endif
#endif
#ifndef O2G_VK_CMDS
#define O2G_VK_CMDS(X)                                                                                  \
    X(vkCmdPipelineBarrier) X(vkCmdClearColorImage) X(vkCmdCopyImage) X(vkCmdCopyImageToBuffer) \
        X(vkCmdCopyBufferToImage) X(vkCmdDraw)
#endif
