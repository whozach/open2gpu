# Open2GPU P1 synthetic AFR test. SPDX-License-Identifier: MIT
#
# Build:  cmake -S tools/afrtest -B build/afrtest -G Ninja && cmake --build build/afrtest
# Run:    build/afrtest/afrtest --list
cmake_minimum_required(VERSION 3.20)
project(o2g_afrtest CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Vulkan REQUIRED)
find_program(GLSLC glslc REQUIRED)

if(NOT TARGET o2g_core)
  add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../core ${CMAKE_CURRENT_BINARY_DIR}/core)
endif()

set(SHADER_OUT ${CMAKE_CURRENT_BINARY_DIR}/shaders)
set(SHADER_INCS)
foreach(s fullscreen.vert scene.frag)
  set(out ${SHADER_OUT}/${s}.inc)
  add_custom_command(
    OUTPUT ${out}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_OUT}
    COMMAND ${GLSLC} --target-env=vulkan1.3 -O -mfmt=num -o ${out} ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${s}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${s}
    COMMENT "glslc ${s}")
  list(APPEND SHADER_INCS ${out})
endforeach()

add_executable(afrtest src/main.cpp src/args.cpp src/scene.cpp ${SHADER_INCS})
target_include_directories(afrtest PRIVATE ${SHADER_OUT})
target_link_libraries(afrtest PRIVATE o2g::core o2g::link)
target_compile_options(afrtest PRIVATE -Wall -Wextra -Wno-missing-field-initializers)

# o2g_simrun: afrtest's run files from SIMULATED GPU timings (CPU only; docs/rehearsal.md).
add_executable(o2g_simrun src/simrun.cpp src/args.cpp)
target_link_libraries(o2g_simrun PRIVATE o2g::core)
target_compile_options(o2g_simrun PRIVATE -Wall -Wextra -Wno-missing-field-initializers)

# CPU-only command-line tests (afrtest exits after parsing; no Vulkan instance).
enable_testing()
add_test(NAME afrtest_pacer_cli COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_pacer_cli.sh $<TARGET_FILE:afrtest>)
add_test(NAME afrtest_runners COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_runners.py)
# Mutation check of run_p1b_common.sh's two-GPU gate (label mutants, skipped unless O2G_MUTANTS=1).
add_test(NAME afrtest_runners_mutants COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/../ci/if-mutants.sh
  python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_runners.py --mutants-only)
set_tests_properties(afrtest_runners_mutants PROPERTIES LABELS mutants SKIP_RETURN_CODE 77 TIMEOUT 3600)
add_test(NAME afrtest_claim_pins COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_claim_pins.py)
add_test(NAME d3d11smoke_gpu1_vm COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/../d3d11smoke/test_gpu1_vm.py)
add_test(NAME d3d10smoke_static COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/../d3d11smoke/test_d3d10smoke.py)
add_test(NAME d3d12smoke_static COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/../d3d11smoke/test_d3d12smoke.py)
add_test(NAME layer_registry_win COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/../../layer/tests/test_layer_registry.py)
add_test(NAME dxvk_titles_win_run COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/../dxvk-titles/test_win_run.py)
set_tests_properties(afrtest_claim_pins PROPERTIES TIMEOUT 900)
add_test(NAME afrtest_single_runner_pins COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_single_runner_pins.py)
add_test(NAME afrtest_args_fuzz COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_args_fuzz.py $<TARGET_FILE:afrtest>)
add_test(NAME afrtest_report COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_report.py)
# Mutation check of p1b_report.py (label mutants, see the single-GPU ones below).
add_test(NAME afrtest_report_mutants COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/../ci/if-mutants.sh
  python3 ${CMAKE_CURRENT_SOURCE_DIR}/report_mutants.py)
set_tests_properties(afrtest_report_mutants PROPERTIES LABELS mutants SKIP_RETURN_CODE 77 TIMEOUT 1800)
# D3D12 runs: VKD3D_CONFIG=no_descriptor_heap in both arms and the descriptor path each arm used (tools/d3d12run).
add_test(NAME d3d12run_vkd3d_info COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/../d3d12run/test_vkd3d_info.py)
add_test(NAME d3d12run_vkd3d_info_mutants COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/../ci/if-mutants.sh
  python3 ${CMAKE_CURRENT_SOURCE_DIR}/../d3d12run/test_vkd3d_info.py --mutants-only)
set_tests_properties(d3d12run_vkd3d_info_mutants PROPERTIES LABELS mutants SKIP_RETURN_CODE 77 TIMEOUT 600)
add_test(NAME afrtest_docs COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_docs.py $<TARGET_FILE:afrtest>)
add_test(NAME afrtest_frame_columns COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_frame_columns.py)
add_test(NAME afrtest_reader_fuzz COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_reader_fuzz.py --cases 120)
add_test(NAME afrtest_submit_trace COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_submit_trace.py $<TARGET_FILE:o2g_submit_trace_tests>)
add_test(NAME framefeed_ring_py COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/../framefeed/test_frame_ring.py $<TARGET_FILE:o2g_frame_ring_tool>)
add_test(NAME framefeed_ring_py_in_place COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/../framefeed/test_frame_ring.py $<TARGET_FILE:o2g_frame_ring_tool> --in-place)
# The end-to-end rehearsal on simulated timings: real runners, bench, reports, app readers (docs/rehearsal.md).
add_test(NAME afrtest_rehearsal COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_rehearsal.py $<TARGET_FILE:o2g_simrun>)
set_tests_properties(afrtest_rehearsal PROPERTIES TIMEOUT 600)
# The single-GPU overhead report (exact [d(2), d(9)] interval) on a simulated series, and the G3/C0'/G5 runner with
# fake testing-folder tools and o2g_simrun: the fast tests are in the default run (the regression gate).
add_test(NAME afrtest_single_report COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_single_report.py $<TARGET_FILE:o2g_simrun>)
set_tests_properties(afrtest_single_report PROPERTIES TIMEOUT 600)
add_test(NAME afrtest_single_runner COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_single_runner.py $<TARGET_FILE:o2g_simrun>)
set_tests_properties(afrtest_single_runner PROPERTIES TIMEOUT 600)
# Their mutation checks (minutes each): LABELS mutants, skipped (77) by tools/ci/if-mutants.sh unless O2G_MUTANTS=1,
# so the default run and CI stay short. Run them with: O2G_MUTANTS=1 ctest --test-dir build/afrtest -L mutants
add_test(NAME afrtest_single_report_mutants COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/../ci/if-mutants.sh
  python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_single_report.py $<TARGET_FILE:o2g_simrun> --mutants-only)
add_test(NAME afrtest_single_runner_mutants COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/../ci/if-mutants.sh
  python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_single_runner.py $<TARGET_FILE:o2g_simrun> --mutants-only)
set_tests_properties(afrtest_single_report_mutants afrtest_single_runner_mutants PROPERTIES
  LABELS mutants SKIP_RETURN_CODE 77 TIMEOUT 3600)
set_tests_properties(afrtest_pacer_cli afrtest_args_fuzz afrtest_docs afrtest_rehearsal afrtest_single_report
  afrtest_single_report_mutants PROPERTIES
  ENVIRONMENT "VK_DRIVER_FILES=/nonexistent/o2g-none.json;VK_ICD_FILENAMES=/nonexistent/o2g-none.json;VK_LOADER_LAYERS_DISABLE=~all~")
