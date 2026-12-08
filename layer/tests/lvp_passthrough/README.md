# lvp_passthrough: CPU-only "no change when off" check for the AFR layer

SPDX-License-Identifier: MIT

No GPU is touched. The check runs inside `bwrap --unshare-all` with a fresh `/dev` (no GPU or
VFIO device nodes), the system Vulkan driver and layer directories hidden, and the driver pinned
to lavapipe (`VK_DRIVER_FILES`). Needs `bwrap`, a lavapipe driver (`libvulkan_lvp.so`), `g++` and
the Vulkan loader and headers. When `bwrap` or lavapipe is missing the script exits 77 and
ctest reports the test as skipped.

```
layer/tests/lvp_passthrough/run.sh check      # pointer identity (also run by ctest as layer_lvp_passthrough)
layer/tests/lvp_passthrough/run.sh bench 20   # loader cost, 20 rounds (not part of ctest)
```

## check: the hot path goes straight to the driver
`ptrcheck ptrs` creates a device through the loader and, separately, directly on the lavapipe
driver (`dlopen` + `vk_icdGetInstanceProcAddr`). For every `vk*` name in `vulkan_core.h` it compares
the loader's `vkGetDeviceProcAddr` pointer with the driver's own: `eq`, `ne` or `none`. The device
is created at API 1.3 with `VK_KHR_surface` / `VK_KHR_swapchain` enabled so the submit-2 and
present entry points are covered (no surface is created).

| Arm | Environment | Expected |
|---|---|---|
| A | nothing (no layer) | baseline |
| B | manifest path + `OPEN2GPU_AFR=1` (gate off: no test switch) | list identical to A |
| C | B + `OPEN2GPU_AFR_TEST_HOOKS=1` | differs from A (positive control) |
| D | B + `OPEN2GPU_LOG=1` (log lines, `layer/README.md` "Log lines") | list identical to A |
| E | B + `OPEN2GPU_LOG=2` (log lines and present timing) | identical to A except `vkQueuePresentKHR` |

Pass = A, B and D identical, C differs, and E differs from A at no entry point but
`vkQueuePresentKHR` (the line says whether that one differs; it is allowed, not required). Guards:
`VK_LOADER_DEBUG=layer` must show `Insert instance layer "VK_LAYER_OPEN2GPU_afr"` in B to E and not
in A; D and E must write an `O2G: start` and an `O2G: end` line to stderr, and A to C no `O2G:`
line. Without the guards, a manifest whose library does not load (or a build without the log
lines) would make A equal B or D for the wrong reason; the control (C) catches the same mistake
from the other side.

On the development machine the gate-off list was identical to the no-layer list, and the
test-hooks arm differed at `vkQueueSubmit`, `vkQueueSubmit2`, `vkQueuePresentKHR`,
`vkAcquireNextImageKHR`, `vkAcquireNextImage2KHR`, `vkGetSwapchainImagesKHR` and
`vkDestroySwapchainKHR`; the `OPEN2GPU_LOG=2` arm differed at `vkQueuePresentKHR` only, the
`OPEN2GPU_LOG=1` arm nowhere. The few `ne` entries in A are loader-owned wrappers
(`vkAllocateCommandBuffers`, `vkDestroyDevice`, `vkGetDeviceProcAddr`, `vkGetDeviceQueue`,
`vkGetDeviceQueue2`) and `vkCreateSwapchainKHR` and `vkGetDeviceGroupSurfacePresentModesKHR`.

## What the check cannot see
Pointer equality shows the layer does not wrap a call; it does not by itself prove the dispatch
cost is zero (see `bench`). Not covered:
- A wrap of one of the loader-owned entry points (`vkGetDeviceQueue`, `vkGetDeviceQueue2`,
  `vkAllocateCommandBuffers`, `vkDestroyDevice`, `vkCreateSwapchainKHR`, ...): the loader answers
  these itself, so they read `ne` in both arms A and B and a change in them is invisible here.
- Creation-time behaviour: `vkCreateDevice` changing queues or extensions with the gate off. Only
  the dispatch table is compared, not what the device was created with.
- What the log arms cost: `OPEN2GPU_LOG` reads the GPU list and properties at `vkCreateDevice`
  and writes lines at create and destroy; the check sees that no call is wrapped (and with `=2`
  only the present), not the time those steps take or what the lines say.
- Extension commands that are not enabled on the device: they read `none` in every arm.
- Instance-level trampolines, entry points lavapipe does not expose, a real GPU driver and a real
  window system.

## Wiring (ctest)
`layer/CMakeLists.txt` adds `layer_lvp_passthrough` inside the `BUILD_TESTING` block with
`SKIP_RETURN_CODE 77`, so a missing `bwrap` or lavapipe shows as a skip, not a failure. The test
needs only `cmake --build` first: the generated `build/manifest/` is copied into the sandbox.
`run.sh` compiles `ptrcheck` itself (`g++ ... -lvulkan -ldl`, needs the Vulkan loader dev package).

| Variable | Meaning |
|---|---|
| `LAYER_BUILD_DIR` | an existing layer build holding `manifest/` (ctest sets it); otherwise the layer is built out of tree from `LAYER_SRC` |
| `LAYER_SRC` | layer source folder (default: this repo's layer folder) |
| `WORK` | scratch folder (default: a new temp dir) |
| `LVP_SO` | lavapipe driver library (default `/usr/lib/libvulkan_lvp.so`) |
| `VULKAN_CORE_H` | the header whose `vk*` names are compared (ctest passes the Vulkan-Headers copy) |

Exit codes: 0 pass, 1 fail (also a layer that did not load, and a `LAYER_BUILD_DIR` without
`manifest/`, which stops at the copy), 77 skip. Checked by hand: with a manifest whose library does
not load it exits 1 (guard: layer not inserted), with no manifest it exits 1, with
`LVP_SO=/nonexistent` it exits 77. Mutations of the layer, each caught by this check: log level 1
also timing presents (A!=D), level 2 also wrapping `vkQueueSubmit` (E changes more than the
present), no log lines at all (guard).

## bench: loader cost
Arms in the order `N0 M L L M N0` per round, one process per sample: `N0` no manifest, `M` manifest
found but the layer not enabled, `L` layer loaded with the gate off. `ptrcheck create` times
instance creation, enumeration, device creation and the destroys; `ptrcheck calls` times an empty
`vkQueueSubmit` and `vkCmdSetScissor` through the loader and through the `vkGetDeviceProcAddr`
pointer. The output is the median and IQR per arm. Lavapipe starts threads when it creates an
instance or device, so creation times are noisy; only a difference larger than the IQR means
anything. The per-call numbers use the lavapipe stub and bound dispatch overhead only.
