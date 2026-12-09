# Open2GPU core/link: GPU1 -> GPU0 frame link, paired allocations, GPU monitor.
# SPDX-License-Identifier: MIT
# Built as part of core (core/CMakeLists.txt adds this directory): link o2g::link.
find_package(Threads REQUIRED)

add_library(o2g_link STATIC
  frame_link.cpp
  host_relay.cpp
  gpu_monitor.cpp
  keep_alive.cpp
  link_health.cpp
  link_device.cpp
  teardown.cpp
  present.cpp
  paired_alloc.cpp)
add_library(o2g::link ALIAS o2g_link)
target_include_directories(o2g_link PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(o2g_link PUBLIC o2g::core Threads::Threads ${CMAKE_DL_LIBS})
target_compile_options(o2g_link PRIVATE -Wall -Wextra -Wno-missing-field-initializers)

# GPU tests (need two GPUs; not part of ctest): build/core/link/o2g_link_test
option(O2G_LINK_TESTS "Build the two-GPU link test program" ON)
find_program(O2G_GLSLC glslc)
if(O2G_LINK_TESTS AND O2G_GLSLC)
  set(LT_SHADERS ${CMAKE_CURRENT_BINARY_DIR}/shaders)
  set(LT_INCS)
  foreach(s pattern burn)
    add_custom_command(
      OUTPUT ${LT_SHADERS}/${s}.comp.inc
      COMMAND ${CMAKE_COMMAND} -E make_directory ${LT_SHADERS}
      COMMAND ${O2G_GLSLC} --target-env=vulkan1.3 -O -mfmt=num -o ${LT_SHADERS}/${s}.comp.inc ${CMAKE_CURRENT_SOURCE_DIR}/tests/${s}.comp
      DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/${s}.comp)
    list(APPEND LT_INCS ${LT_SHADERS}/${s}.comp.inc)
  endforeach()
  add_executable(o2g_link_test tests/link_test.cpp tests/paired_test.cpp tests/external_test.cpp tests/present_test.cpp tests/soak_test.cpp ${LT_INCS})
  target_include_directories(o2g_link_test PRIVATE ${LT_SHADERS})
  target_link_libraries(o2g_link_test PRIVATE o2g::link)
  # present-ext --surface=xcb (only inside a headless gamescope)
  find_library(O2G_XCB_LIB xcb)
  find_path(O2G_XCB_INC xcb/xcb.h)
  if(O2G_XCB_LIB AND O2G_XCB_INC)
    target_compile_definitions(o2g_link_test PRIVATE O2G_HAVE_XCB=1)
    target_include_directories(o2g_link_test PRIVATE ${O2G_XCB_INC})
    target_link_libraries(o2g_link_test PRIVATE ${O2G_XCB_LIB})
  endif()
  target_compile_options(o2g_link_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
endif()

# GPU-free unit test of the teardown order (fake Vulkan driver, O2G_LINK_NO_CORE,
# not linked to libvulkan, so it cannot reach a GPU): ctest -R o2g_link_unit
option(O2G_LINK_UNIT "Build the GPU-free link unit test" ON)
if(O2G_LINK_UNIT)
  enable_testing()
  add_executable(o2g_link_unit tests/teardown_unit.cpp frame_link.cpp host_relay.cpp link_device.cpp keep_alive.cpp teardown.cpp ../vk/check.cpp ../metrics/submit_trace.cpp ../platform/clock.cpp ../platform/host_memory.cpp)
  target_compile_definitions(o2g_link_unit PRIVATE O2G_LINK_NO_CORE)
  target_include_directories(o2g_link_unit PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/.. ${Vulkan_INCLUDE_DIRS})
  target_link_libraries(o2g_link_unit PRIVATE Threads::Threads)
  target_compile_options(o2g_link_unit PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  add_test(NAME o2g_link_unit COMMAND o2g_link_unit)

  # The host relay (link/host_relay.h) against a thread-safe fake timeline.
  add_executable(o2g_link_host_relay tests/host_relay_test.cpp host_relay.cpp)
  target_include_directories(o2g_link_host_relay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/.. ${Vulkan_INCLUDE_DIRS})
  target_link_libraries(o2g_link_host_relay PRIVATE Threads::Threads)
  target_compile_options(o2g_link_host_relay PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  add_test(NAME o2g_link_host_relay COMMAND o2g_link_host_relay)

  # Link health sources, the NVML loader and the GPU monitor against a fake
  # NVML library and a fake sysfs tree. Not linked to libvulkan or NVML; the
  # test loads only the fake (never the system's NVML).
  add_library(o2g_fake_nvml SHARED tests/fake_nvml.cpp)
  set_target_properties(o2g_fake_nvml PROPERTIES CXX_VISIBILITY_PRESET hidden)
  target_compile_options(o2g_fake_nvml PRIVATE -Wall -Wextra)
  add_executable(o2g_link_health_unit tests/health_unit.cpp link_health.cpp gpu_monitor.cpp
    ../platform/dynlib.cpp ../platform/clock.cpp)
  target_include_directories(o2g_link_health_unit PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
  target_link_libraries(o2g_link_health_unit PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
  target_compile_options(o2g_link_health_unit PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  add_dependencies(o2g_link_health_unit o2g_fake_nvml)
  add_test(NAME o2g_link_health_unit COMMAND o2g_link_health_unit $<TARGET_FILE:o2g_fake_nvml>)
endif()
