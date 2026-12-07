# Open2GPU implicit Vulkan layer (P5). SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20)
project(open2gpu_afr_layer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# Headers only: a layer must not link the Vulkan loader.
find_path(VULKAN_HEADERS_DIR vulkan/vk_layer.h REQUIRED)

# core/link's FrameLink moves GPU1's frames to GPU0 (present path). Built in,
# without core (O2G_LINK_NO_CORE): every Vulkan call goes through the
# pointers the layer hands it, nothing is linked to a loader.
set(O2G_CORE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../core)
find_package(Threads REQUIRED)
set(O2G_LAYER_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/afr_layer.cpp
  ${O2G_CORE_DIR}/link/frame_link.cpp ${O2G_CORE_DIR}/link/link_device.cpp
  ${O2G_CORE_DIR}/vk/check.cpp ${O2G_CORE_DIR}/metrics/submit_trace.cpp ${O2G_CORE_DIR}/platform/clock.cpp
  ${O2G_CORE_DIR}/platform/host_memory.cpp)
# The source commit (src/source_commit.h): generated at every build into
# gen/o2g_source_commit.h, rewritten only when it changes. The layer puts it in
# its dump, the probe in its JSON; both keep it as a marker string in the file.
set(O2G_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/gen)
add_custom_target(o2g_source_commit
  COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/.. -DOUT=${O2G_GEN_DIR}/o2g_source_commit.h
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/source_commit.cmake
  BYPRODUCTS ${O2G_GEN_DIR}/o2g_source_commit.h
  COMMENT "source commit")

add_library(VkLayer_open2gpu_afr SHARED ${O2G_LAYER_SOURCES})
target_include_directories(VkLayer_open2gpu_afr PRIVATE src ${O2G_CORE_DIR} ${VULKAN_HEADERS_DIR} ${O2G_GEN_DIR})
add_dependencies(VkLayer_open2gpu_afr o2g_source_commit)
target_compile_definitions(VkLayer_open2gpu_afr PRIVATE O2G_LINK_NO_CORE)
target_link_libraries(VkLayer_open2gpu_afr PRIVATE Threads::Threads)
set_target_properties(VkLayer_open2gpu_afr PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON)
target_compile_options(VkLayer_open2gpu_afr PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
if(NOT WIN32)
  # Every symbol resolved at link time, except under a Clang sanitizer: Clang
  # leaves the sanitizer runtime out of shared libraries (the program that
  # loads the layer brings it).
  if(NOT (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND "${CMAKE_CXX_FLAGS} ${CMAKE_SHARED_LINKER_FLAGS}" MATCHES "-fsanitize="))
    target_link_options(VkLayer_open2gpu_afr PRIVATE -Wl,--no-undefined)
  endif()
  target_link_options(VkLayer_open2gpu_afr PRIVATE -Wl,--as-needed
    -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/exports.map)
  set_property(TARGET VkLayer_open2gpu_afr APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/exports.map)
endif()

# Manifest next to the library. The build copy names the library with "./",
# which the loader reads as relative to the manifest; the source copy is the
# install form (library found through the normal library search path).
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/VkLayer_open2gpu_afr.json O2G_MANIFEST)
string(REPLACE "\"libVkLayer_open2gpu_afr.so\"" "\"./libVkLayer_open2gpu_afr.so\"" O2G_MANIFEST "${O2G_MANIFEST}")
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/manifest/VkLayer_open2gpu_afr.json "${O2G_MANIFEST}")
add_custom_command(TARGET VkLayer_open2gpu_afr POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:VkLayer_open2gpu_afr> ${CMAKE_CURRENT_BINARY_DIR}/manifest/)

include(CTest)
if(BUILD_TESTING)
  # The test is the loader and the driver: no Vulkan loader, no GPU driver.
  add_executable(layer_unit tests/layer_unit.cpp)
  target_include_directories(layer_unit PRIVATE src ${VULKAN_HEADERS_DIR})
  target_compile_definitions(layer_unit PRIVATE O2G_LAYER_PATH="$<TARGET_FILE:VkLayer_open2gpu_afr>")
  target_link_libraries(layer_unit PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
  target_compile_options(layer_unit PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  add_dependencies(layer_unit VkLayer_open2gpu_afr)
  add_test(NAME layer_unit COMMAND layer_unit)

  # Steps toward the AFR path, on a fake loader + driver with a call log.
  add_executable(layer_steps_test tests/layer_steps_test.cpp)
  target_include_directories(layer_steps_test PRIVATE src tests ${VULKAN_HEADERS_DIR})
  target_compile_definitions(layer_steps_test PRIVATE O2G_LAYER_PATH="$<TARGET_FILE:VkLayer_open2gpu_afr>")
  target_compile_options(layer_steps_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  target_link_libraries(layer_steps_test PRIVATE ${CMAKE_DL_LIBS})
  add_dependencies(layer_steps_test VkLayer_open2gpu_afr)
  add_test(NAME layer_steps COMMAND layer_steps_test)

  # Test only: the layer built with O2G_LAYER_ALLOW_REAL_TWIN, for the run-time
  # switches of real_twin_gate.h on the fake loader and driver. No manifest,
  # not installed, not a layer name the loader looks for.
  add_library(o2g_layer_realtwin_test SHARED ${O2G_LAYER_SOURCES})
  target_include_directories(o2g_layer_realtwin_test PRIVATE src ${O2G_CORE_DIR} ${VULKAN_HEADERS_DIR} ${O2G_GEN_DIR})
  add_dependencies(o2g_layer_realtwin_test o2g_source_commit)
  target_compile_definitions(o2g_layer_realtwin_test PRIVATE O2G_LINK_NO_CORE O2G_LAYER_ALLOW_REAL_TWIN)
  target_link_libraries(o2g_layer_realtwin_test PRIVATE Threads::Threads)
  set_target_properties(o2g_layer_realtwin_test PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
  target_compile_options(o2g_layer_realtwin_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  add_executable(layer_steps_realtwin_test tests/layer_steps_test.cpp)
  target_include_directories(layer_steps_realtwin_test PRIVATE src tests ${VULKAN_HEADERS_DIR})
  target_compile_definitions(layer_steps_realtwin_test PRIVATE O2G_STEPS_REAL_TWIN
    O2G_LAYER_PATH="$<TARGET_FILE:o2g_layer_realtwin_test>")
  target_compile_options(layer_steps_realtwin_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  target_link_libraries(layer_steps_realtwin_test PRIVATE ${CMAKE_DL_LIBS})
  add_dependencies(layer_steps_realtwin_test o2g_layer_realtwin_test)
  add_test(NAME layer_steps_realtwin COMMAND layer_steps_realtwin_test)

  # Pure logic (gate, routing, swapchain book, twin plan): no Vulkan at all.
  add_executable(layer_logic_test tests/layer_logic_test.cpp)
  target_include_directories(layer_logic_test PRIVATE src ${VULKAN_HEADERS_DIR})
  target_compile_options(layer_logic_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  add_test(NAME layer_logic COMMAND layer_logic_test)

  # The submit plan on two simulated GPUs, random completion orders (no Vulkan).
  add_executable(submit_plan_test tests/submit_plan_test.cpp)
  target_include_directories(submit_plan_test PRIVATE src tests)
  target_compile_options(submit_plan_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  add_test(NAME submit_plan COMMAND submit_plan_test)

  # Neither the layer nor the test may depend on the Vulkan loader or a GPU
  # driver, and the layer exports nothing but its two entry points.
  add_test(NAME layer_deps
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_deps.sh
            $<TARGET_FILE:VkLayer_open2gpu_afr> $<TARGET_FILE:layer_unit>
            $<TARGET_FILE:loader_load_test> $<TARGET_FILE:o2g_fake_icd> $<TARGET_FILE:layer_logic_test>
            $<TARGET_FILE:layer_steps_test> $<TARGET_FILE:submit_plan_test> $<TARGET_FILE:o2g_layer_probe>
            $<TARGET_FILE:probe_logic_test> $<TARGET_FILE:layer_probe_test>
            $<TARGET_FILE:o2g_layer_realtwin_test> $<TARGET_FILE:layer_steps_realtwin_test>)

  # The system Vulkan loader with a fake driver and this layer only, in a
  # sandbox without GPU device nodes (tests/run_loader_test.sh).
  add_library(o2g_fake_icd SHARED tests/fake_icd.cpp)
  target_include_directories(o2g_fake_icd PRIVATE ${VULKAN_HEADERS_DIR})
  set_target_properties(o2g_fake_icd PROPERTIES CXX_VISIBILITY_PRESET hidden)
  target_compile_options(o2g_fake_icd PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/fake_icd/o2g_fake_icd.json CONTENT
"{ \"file_format_version\": \"1.0.1\",
  \"ICD\": { \"library_path\": \"$<TARGET_FILE:o2g_fake_icd>\", \"api_version\": \"1.3.0\" } }
")
  add_executable(loader_load_test tests/loader_load_test.cpp)
  target_include_directories(loader_load_test PRIVATE src ${VULKAN_HEADERS_DIR})
  target_compile_definitions(loader_load_test PRIVATE
    O2G_FAKE_ICD_JSON="${CMAKE_CURRENT_BINARY_DIR}/fake_icd/o2g_fake_icd.json"
    O2G_LAYER_MANIFEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/manifest")
  target_link_libraries(loader_load_test PRIVATE ${CMAKE_DL_LIBS})
  target_compile_options(loader_load_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  add_dependencies(loader_load_test VkLayer_open2gpu_afr o2g_fake_icd)
  add_test(NAME layer_loader_load
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_loader_test.sh $<TARGET_FILE:loader_load_test>)
  set_tests_properties(layer_loader_load PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
endif()

# The bring-up probe (tools/layerprobe): a small Vulkan program that turns the
# layer's AFR path on; its tests run it on the fake driver above.
include(${CMAKE_CURRENT_SOURCE_DIR}/../tools/layerprobe/CMakeLists.txt)
