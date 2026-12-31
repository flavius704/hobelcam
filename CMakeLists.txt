# SPDX-License-Identifier: EUPL-1.2
cmake_minimum_required(VERSION 3.25)
project(HobelCAM VERSION 0.1.0 LANGUAGES CXX)

option(HOBEL_GEOM_ONLY "Build only src/geom, which needs no Qt" OFF)
option(HOBEL_SANITIZE "Build with AddressSanitizer and UBSan" OFF)
set(HOBEL_TEST_TIME 1 CACHE STRING "Times the usual limit that a test may take on a slower computer")
# By LD_PRELOAD, so on Linux only, and the sanitizers want to be loaded first themselves.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT HOBEL_SANITIZE)
  set(HOBEL_LAST_DIGITS 1 2 3 CACHE STRING
    "Ways to change the last digits, in which the tests of calculations run again. Can be empty")
else()
  # Empty and not unset, or a value from before in the cache would show.
  set(HOBEL_LAST_DIGITS "")
endif()

# What is in the program. Drawing, files, geometry and the command line always are.
include(CMakeDependentOption)
option(HOBEL_QT6 "The window, src/shell, which needs QtWidgets" ON)
option(HOBEL_TTAT "Reserved for another interface" OFF)
option(HOBEL_MCP "The MCP server for agents, hobel mcp" ON)
option(HOBEL_CAM "Toolpaths. There are none yet, so the options for them change nothing" ON)
cmake_dependent_option(HOBEL_CAM_2D "Toolpaths for milling and cutting in 2D" ON HOBEL_CAM OFF)
cmake_dependent_option(HOBEL_CAM_LASER "Toolpaths for lasers" ON HOBEL_CAM OFF)
option(HOBEL_CAM_3D "Reserved for toolpaths in 3D" OFF)
foreach(reserved HOBEL_TTAT HOBEL_CAM_3D)
  if(${reserved})
    message(FATAL_ERROR "${reserved} is only a reserved name. There is nothing to build for it yet.")
  endif()
endforeach()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(HobelTargets)

if(NOT HOBEL_GEOM_ONLY)
  find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Network Test)
  if(HOBEL_QT6)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Widgets)
  endif()
endif()

add_subdirectory(src/geom)

if(NOT HOBEL_GEOM_ONLY)
  add_subdirectory(src/doc)
  add_subdirectory(src/json)
  add_subdirectory(src/io)
  add_subdirectory(src/proto)
  add_subdirectory(src/text)
  add_subdirectory(src/render)
  add_subdirectory(src/hobel)
  if(HOBEL_QT6)
    add_subdirectory(src/shell)
  endif()
  enable_testing()
  add_subdirectory(tests)
endif()
