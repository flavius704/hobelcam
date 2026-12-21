# SPDX-License-Identifier: EUPL-1.2
include(HobelModules)

add_library(hobel_flags INTERFACE)
target_compile_options(hobel_flags INTERFACE
  -Wall -Wextra -Wpedantic -Werror
  -Wshadow -Wconversion -Wsign-conversion -Wold-style-cast
  -Wnon-virtual-dtor -Woverloaded-virtual
  # Fused multiply-add would give other last digits on ARM than on x86.
  -ffp-contract=off)
target_compile_definitions(hobel_flags INTERFACE QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII)
if(HOBEL_SANITIZE)
  target_compile_options(hobel_flags INTERFACE
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  target_link_options(hobel_flags INTERFACE -fsanitize=address,undefined)
endif()

# hobel_module(<name> SOURCES <files> [DEPENDS <targets>])
# Creates the library hobel_<name>. Headers are included as "<name>/file.h".
function(hobel_module name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;DEPENDS")
  hobel_dependency_problems(problems ${name} ${arg_DEPENDS})
  if(problems)
    message(FATAL_ERROR "hobel_module(${name}): ${problems}")
  endif()
  add_library(hobel_${name} STATIC ${arg_SOURCES})
  target_include_directories(hobel_${name} PUBLIC "${PROJECT_SOURCE_DIR}/src")
  target_link_libraries(hobel_${name} PUBLIC ${arg_DEPENDS} PRIVATE hobel_flags)
endfunction()

# hobel_test(<name> SOURCES <files> [DEPENDS <targets>])
# Every test runs once under C and once under Lithuanian, which uses a decimal comma.
function(hobel_test name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;DEPENDS")
  add_executable(${name} ${arg_SOURCES})
  set_target_properties(${name} PROPERTIES AUTOMOC ON)
  target_include_directories(${name} PRIVATE "${PROJECT_SOURCE_DIR}/tests")
  target_link_libraries(${name} PRIVATE ${arg_DEPENDS} Qt6::Test hobel_flags)
  foreach(locale IN ITEMS C lt_LT.UTF-8)
    add_test(NAME ${name}.${locale} COMMAND ${name})
    set_tests_properties(${name}.${locale} PROPERTIES
      ENVIRONMENT "LC_ALL=${locale};HOBEL_TEST_LOCALE=${locale}" TIMEOUT 120)
  endforeach()
endfunction()
