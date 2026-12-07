# Open2GPU P0 link test: the fake-driver test of the host -> GPU1 copy-in
# (tools/linktest/src/copyin.h). Included from layer/CMakeLists.txt, where the
# test driver and the GPU-free sandbox are; the link test itself is built from
# tools/linktest/CMakeLists.txt (it links the real Vulkan loader).
# SPDX-License-Identifier: MIT
if(BUILD_TESTING AND NOT WIN32)
  add_executable(linktest_copyin_test ${CMAKE_CURRENT_LIST_DIR}/copyin_test.cpp)
  target_include_directories(linktest_copyin_test PRIVATE ${CMAKE_CURRENT_LIST_DIR} ${VULKAN_HEADERS_DIR})
  target_compile_definitions(linktest_copyin_test PRIVATE
    O2G_FAKE_ICD_JSON="${CMAKE_CURRENT_BINARY_DIR}/fake_icd/o2g_fake_icd.json"
    O2G_FAKE_ICD_LIB="$<TARGET_FILE:o2g_fake_icd>")
  target_link_libraries(linktest_copyin_test PRIVATE ${CMAKE_DL_LIBS})
  target_compile_options(linktest_copyin_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
  add_dependencies(linktest_copyin_test o2g_fake_icd)
  add_test(NAME linktest_copyin
    COMMAND sh ${CMAKE_CURRENT_LIST_DIR}/../../layer/tests/run_loader_test.sh $<TARGET_FILE:linktest_copyin_test>)
  set_tests_properties(linktest_copyin PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  # It loads the Vulkan loader itself (dlopen): no Vulkan or GPU library linked.
  add_test(NAME linktest_copyin_deps
    COMMAND sh ${CMAKE_CURRENT_LIST_DIR}/../../layer/tests/check_deps.sh $<TARGET_FILE:VkLayer_open2gpu_afr>
            $<TARGET_FILE:linktest_copyin_test>)

  # The guarded run script (run-copyin.sh) with stand-ins: no GPU, no Vulkan.
  add_test(NAME linktest_run_copyin
    COMMAND bash ${CMAKE_CURRENT_LIST_DIR}/run_copyin_test.sh ${CMAKE_CURRENT_LIST_DIR}/run-copyin.sh)
  set_tests_properties(linktest_run_copyin PROPERTIES TIMEOUT 120)
endif()

# An analysis tool outside this tree reads the test's output (copyin.json,
# copyin.csv): only when its path is given (-DO2G_COPYIN_ANALYZER=<file>).
if(BUILD_TESTING AND NOT WIN32 AND O2G_COPYIN_ANALYZER)
  add_test(NAME linktest_copyin_analysis
    COMMAND sh ${CMAKE_CURRENT_LIST_DIR}/copyin_analysis_check.sh $<TARGET_FILE:linktest_copyin_test>
            ${CMAKE_CURRENT_LIST_DIR}/../../layer/tests/run_loader_test.sh ${O2G_COPYIN_ANALYZER})
  set_tests_properties(linktest_copyin_analysis PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
endif()
