# SPDX-License-Identifier: EUPL-1.2
cmake_minimum_required(VERSION 3.25)
project(text_outlines LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Qt6 6.8 REQUIRED COMPONENTS Gui)
add_executable(text_outlines main.cpp)
target_compile_options(text_outlines PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(text_outlines PRIVATE Qt6::Gui)

# Optional review fixture. A missing test family is a failed prerequisite.
add_executable(review_text EXCLUDE_FROM_ALL review_text.cpp)
target_compile_options(review_text PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(review_text PRIVATE Qt6::Gui)
