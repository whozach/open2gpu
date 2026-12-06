# Open2GPU core/link: GPU1 -> GPU0 frame link, paired allocations, GPU monitor.
# SPDX-License-Identifier: MIT
# Built as part of core (core/CMakeLists.txt adds this directory): link o2g::link.
find_package(Threads REQUIRED)

add_library(o2g_link STATIC
  frame_link.cpp
  gpu_monitor.cpp
  keep_alive.cpp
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
  add_executable(o2g_link_test tests/link_test.cpp tests/paired_test.cpp ${LT_INCS})
  target_include_directories(o2g_link_test PRIVATE ${LT_SHADERS})
  target_link_libraries(o2g_link_test PRIVATE o2g::link)
  target_compile_options(o2g_link_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
endif()
