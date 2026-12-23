# SPDX-License-Identifier: EUPL-1.2
cmake_minimum_required(VERSION 3.25)
project(pdf_paths LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Qt6 6.8 REQUIRED COMPONENTS Core)
add_executable(pdf_paths main.cpp pdf_file.cpp pdf_file.h page_paths.cpp page_paths.h
                         ../../src/io/inflate.cpp)
target_include_directories(pdf_paths PRIVATE ../../src)
target_compile_definitions(pdf_paths PRIVATE QT_NO_CAST_FROM_ASCII)
target_compile_options(pdf_paths PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(pdf_paths PRIVATE Qt6::Core)
