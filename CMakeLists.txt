# SPDX-License-Identifier: EUPL-1.2
cmake_minimum_required(VERSION 3.25)
project(HobelCAM VERSION 0.1.0 LANGUAGES CXX)

option(HOBEL_GEOM_ONLY "Build only src/geom, which needs no Qt" OFF)
option(HOBEL_SANITIZE "Build with AddressSanitizer and UBSan" OFF)
set(HOBEL_TEST_TIME 1 CACHE STRING "Times the usual limit that a test may take on a slower computer")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(HobelTargets)

if(NOT HOBEL_GEOM_ONLY)
  find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Network Test Widgets)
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
  add_subdirectory(src/shell)
  enable_testing()
  add_subdirectory(tests)
endif()
