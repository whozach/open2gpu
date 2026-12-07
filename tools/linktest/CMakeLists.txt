# Open2GPU P0 link test. SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20)
project(o2g_linktest CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Vulkan REQUIRED)
find_package(Threads REQUIRED)
find_program(GLSLC glslc REQUIRED)

set(CORE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../core)
set(SHADER_OUT ${CMAKE_CURRENT_BINARY_DIR}/shaders)

set(SHADER_INCS)
foreach(s pattern burn bda_read)
  set(out ${SHADER_OUT}/${s}.comp.inc)
  add_custom_command(
    OUTPUT ${out}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_OUT}
    COMMAND ${GLSLC} --target-env=vulkan1.3 -O -mfmt=num -o ${out} ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${s}.comp
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${s}.comp
    COMMENT "glslc ${s}.comp")
  list(APPEND SHADER_INCS ${out})
endforeach()

add_executable(linktest
  src/main.cpp src/import.cpp src/bw.cpp src/sync.cpp src/copyin.cpp
  src/p0/link_vk.cpp src/p0/host_shared.cpp ${CORE_DIR}/link/gpu_monitor.cpp ${CORE_DIR}/platform/dynlib.cpp ${CORE_DIR}/platform/clock.cpp
  ${SHADER_INCS})
target_include_directories(linktest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CORE_DIR} ${SHADER_OUT})
target_link_libraries(linktest PRIVATE Vulkan::Vulkan Threads::Threads ${CMAKE_DL_LIBS})
target_compile_options(linktest PRIVATE -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter)
