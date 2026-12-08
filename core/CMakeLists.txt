# Open2GPU core: Vulkan device helpers, AFR router/pacer, frame metrics.
# SPDX-License-Identifier: MIT
#
# Standalone:   cmake -S core -B build/core -G Ninja && cmake --build build/core && ctest --test-dir build/core
# From a tool:  add_subdirectory(<path>/core core) then link o2g::core
cmake_minimum_required(VERSION 3.20)
project(o2g_core CXX)

if(NOT CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 17)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Vulkan REQUIRED)
find_package(Threads REQUIRED)

add_library(o2g_core STATIC
  vk/check.cpp
  vk/instance.cpp
  vk/device.cpp
  vk/resources.cpp
  afr/pacer.cpp
  afr/show_pacer.cpp
  afr/tick_pacer.cpp
  afr/latest_ready.cpp
  afr/split.cpp
  afr/cpu_transport.cpp
  afr/logical_owners.cpp
  metrics/dist.cpp
  metrics/frame_log.cpp
  metrics/frame_ring.cpp
  metrics/submit_trace.cpp
  platform/clock.cpp
  platform/dynlib.cpp
  platform/file_map.cpp
  platform/host_memory.cpp
  profile/title_profile.cpp)
add_library(o2g::core ALIAS o2g_core)
target_include_directories(o2g_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(o2g_core PUBLIC Vulkan::Vulkan Threads::Threads ${CMAKE_DL_LIBS})
target_compile_features(o2g_core PUBLIC cxx_std_17)
target_compile_options(o2g_core PRIVATE -Wall -Wextra -Wno-missing-field-initializers)

# GPU-free unit tests (pacer, router, frame stats).
option(O2G_CORE_TESTS "Build o2g core unit tests" ON)
if(O2G_CORE_TESTS)
  enable_testing()
  add_executable(o2g_core_tests tests/core_tests.cpp)
  target_link_libraries(o2g_core_tests PRIVATE o2g_core)
  target_compile_options(o2g_core_tests PRIVATE -Wall -Wextra)
  add_test(NAME o2g_core_tests COMMAND o2g_core_tests)
  add_executable(o2g_edge_tests tests/edge_tests.cpp)
  target_link_libraries(o2g_edge_tests PRIVATE o2g_core)
  target_compile_options(o2g_edge_tests PRIVATE -Wall -Wextra)
  add_test(NAME o2g_edge_tests COMMAND o2g_edge_tests)
  add_executable(o2g_soak tests/soak.cpp)
  target_link_libraries(o2g_soak PRIVATE o2g_core)
  target_compile_options(o2g_soak PRIVATE -Wall -Wextra)
  add_test(NAME o2g_soak COMMAND o2g_soak --minutes 10)
  add_executable(o2g_frame_ring_tests tests/frame_ring_tests.cpp)
  target_link_libraries(o2g_frame_ring_tests PRIVATE o2g_core)
  target_compile_options(o2g_frame_ring_tests PRIVATE -Wall -Wextra)
  add_test(NAME o2g_frame_ring_tests COMMAND o2g_frame_ring_tests)
  add_executable(o2g_submit_trace_tests tests/submit_trace_tests.cpp)
  target_link_libraries(o2g_submit_trace_tests PRIVATE o2g_core)
  target_compile_options(o2g_submit_trace_tests PRIVATE -Wall -Wextra)
  add_test(NAME o2g_submit_trace_tests COMMAND o2g_submit_trace_tests)
  add_executable(o2g_split_property_tests tests/split_property_tests.cpp)
  target_link_libraries(o2g_split_property_tests PRIVATE o2g_core)
  target_compile_options(o2g_split_property_tests PRIVATE -Wall -Wextra)
  add_test(NAME o2g_split_property_tests COMMAND o2g_split_property_tests)
  add_executable(o2g_platform_tests tests/platform_tests.cpp)
  target_link_libraries(o2g_platform_tests PRIVATE o2g_core)
  target_compile_options(o2g_platform_tests PRIVATE -Wall -Wextra)
  add_test(NAME o2g_platform_tests COMMAND o2g_platform_tests)
  # Wake-up jitter of the pacer's wait on this machine (not a test; prints a table): docs/portability.md
  add_executable(o2g_wait_jitter tests/wait_jitter.cpp)
  target_link_libraries(o2g_wait_jitter PRIVATE o2g_core)
  target_compile_options(o2g_wait_jitter PRIVATE -Wall -Wextra)
  # writes rings for the Python reader's test (tools/framefeed)
  add_executable(o2g_frame_ring_tool tests/frame_ring_tool.cpp)
  target_link_libraries(o2g_frame_ring_tool PRIVATE o2g_core)
  target_compile_options(o2g_frame_ring_tool PRIVATE -Wall -Wextra)
  # CPU study of pacing with simulated GPUs (not a test; prints tables): docs/tick-pacing.md
  add_executable(o2g_tick_study tests/tick_study.cpp)
  target_link_libraries(o2g_tick_study PRIVATE o2g_core)
  target_compile_options(o2g_tick_study PRIVATE -Wall -Wextra)
  # Per-title profiles (docs/title-profiles.md): the tool, the loader's tests (with the shared
  # case files the app's importer reads too), the tool's tests and the mutation check.
  add_executable(o2g_profile profile/o2g_profile.cpp)
  target_link_libraries(o2g_profile PRIVATE o2g_core)
  target_compile_options(o2g_profile PRIVATE -Wall -Wextra)
  add_executable(o2g_profile_tests tests/profile_tests.cpp)
  target_link_libraries(o2g_profile_tests PRIVATE o2g_core)
  target_compile_options(o2g_profile_tests PRIVATE -Wall -Wextra)
  add_test(NAME o2g_profile_tests COMMAND o2g_profile_tests ${CMAKE_CURRENT_SOURCE_DIR}/profile/cases)
  add_test(NAME o2g_profile_cli COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_profile_cli.py $<TARGET_FILE:o2g_profile>)
  # Mutation check (label mutants): skipped unless O2G_MUTANTS=1 (tools/ci/if-mutants.sh, docs/testing.md).
  add_test(NAME o2g_profile_mutants COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/../tools/ci/if-mutants.sh
    python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/profile_mutants.py ${CMAKE_CXX_COMPILER})
  set_tests_properties(o2g_profile_mutants PROPERTIES LABELS mutants SKIP_RETURN_CODE 77 TIMEOUT 900)
  # Logical owner mode (docs/logical-owner-mode.md): owners, the stale-read rule against a
  # two-GPU content model, logical = AFR bookkeeping, lines read back by the profile reader.
  add_executable(o2g_logical_owner_tests tests/logical_owner_tests.cpp)
  target_link_libraries(o2g_logical_owner_tests PRIVATE o2g_core)
  target_compile_options(o2g_logical_owner_tests PRIVATE -Wall -Wextra)
  add_test(NAME o2g_logical_owner_tests COMMAND o2g_logical_owner_tests)
  add_test(NAME o2g_logical_owner_mutants COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/../tools/ci/if-mutants.sh
    python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/logical_owner_mutants.py ${CMAKE_CXX_COMPILER})
  set_tests_properties(o2g_logical_owner_mutants PROPERTIES LABELS mutants SKIP_RETURN_CODE 77 TIMEOUT 900)
  add_test(NAME o2g_pacer_firewall COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/pacer_firewall.sh ${CMAKE_CURRENT_SOURCE_DIR}/..)
endif()

# Cross-GPU link (frame transfer, paired allocations, GPU monitor): core/link.
add_subdirectory(link)
