# Open2GPU layer probe (tools/layerprobe): the smallest program that turns the
# layer's alternate-frame path on, for the first real-GPU run. Built from
# layer/CMakeLists.txt (it needs the layer and, for its tests, the fake
# driver). SPDX-License-Identifier: MIT
#
# The probe loads the Vulkan loader itself (dlopen), after its safety checks:
# it links no Vulkan or GPU library.
add_executable(o2g_layer_probe ${CMAKE_CURRENT_LIST_DIR}/layer_probe.cpp)
target_include_directories(o2g_layer_probe PRIVATE ${CMAKE_CURRENT_LIST_DIR} ${CMAKE_CURRENT_LIST_DIR}/../../layer/src
  ${VULKAN_HEADERS_DIR} ${O2G_GEN_DIR})
add_dependencies(o2g_layer_probe o2g_source_commit)  # the commit in its JSON (layer/src/source_commit.h)
target_link_libraries(o2g_layer_probe PRIVATE ${CMAKE_DL_LIBS})
target_compile_options(o2g_layer_probe PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
# --surface=xcb (only inside a headless gamescope)
find_library(O2G_PROBE_XCB_LIB xcb)
find_path(O2G_PROBE_XCB_INC xcb/xcb.h)
if(O2G_PROBE_XCB_LIB AND O2G_PROBE_XCB_INC)
  target_compile_definitions(o2g_layer_probe PRIVATE O2G_HAVE_XCB=1)
  target_include_directories(o2g_layer_probe PRIVATE ${O2G_PROBE_XCB_INC})
  target_link_libraries(o2g_layer_probe PRIVATE ${O2G_PROBE_XCB_LIB})
endif()

if(BUILD_TESTING)
  # Arguments, the safety decision, colours, outputs: no Vulkan.
  add_executable(probe_logic_test ${CMAKE_CURRENT_LIST_DIR}/probe_logic_test.cpp)
  target_include_directories(probe_logic_test PRIVATE ${CMAKE_CURRENT_LIST_DIR})
  target_compile_options(probe_logic_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  add_test(NAME layer_probe_logic COMMAND probe_logic_test)

  # The probe itself on the system loader with only the fake driver and the
  # layer, in the GPU-free sandbox (layer/tests/run_loader_test.sh).
  add_executable(layer_probe_test ${CMAKE_CURRENT_LIST_DIR}/layer_probe_test.cpp)
  target_include_directories(layer_probe_test PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../layer/src ${O2G_GEN_DIR})
  add_dependencies(layer_probe_test o2g_source_commit)
  target_compile_definitions(layer_probe_test PRIVATE
    O2G_PROBE_BIN="$<TARGET_FILE:o2g_layer_probe>"
    O2G_FAKE_ICD_JSON="${CMAKE_CURRENT_BINARY_DIR}/fake_icd/o2g_fake_icd.json"
    O2G_LAYER_MANIFEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/manifest"
    O2G_LAYER_LIB="${CMAKE_CURRENT_BINARY_DIR}/manifest/$<TARGET_FILE_NAME:VkLayer_open2gpu_afr>")
  target_link_libraries(layer_probe_test PRIVATE ${CMAKE_DL_LIBS})
  target_compile_options(layer_probe_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  add_dependencies(layer_probe_test o2g_layer_probe VkLayer_open2gpu_afr o2g_fake_icd)
  add_test(NAME layer_probe
    COMMAND sh ${CMAKE_CURRENT_LIST_DIR}/../../layer/tests/run_loader_test.sh $<TARGET_FILE:layer_probe_test>)
  set_tests_properties(layer_probe PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)

  # The bring-up stage script (gamescope + probe) with stand-ins: no GPU, no
  # gamescope, no Vulkan.
  add_test(NAME layer_run_stage
    COMMAND bash ${CMAKE_CURRENT_LIST_DIR}/run_stage_test.sh ${CMAKE_CURRENT_LIST_DIR}/run-stage.sh)
  set_tests_properties(layer_run_stage PROPERTIES TIMEOUT 120)
endif()
