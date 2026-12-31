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
# The program itself may not ask whether two decimal numbers are equal with == or !=, because two
# ways to work out the same length differ in the last digit. src/geom/compare.h is there for that.
# Tests may: they often ask for exactly the number that was put in.
# Only GCC is asked, which Linux and Windows build with. Clang also objects to every operator==
# that is "= default", where nobody wrote a comparison.
add_library(hobel_program_flags INTERFACE)
target_link_libraries(hobel_program_flags INTERFACE hobel_flags)
target_compile_options(hobel_program_flags INTERFACE $<$<CXX_COMPILER_ID:GNU>:-Wfloat-equal>)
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
  target_link_libraries(hobel_${name} PUBLIC ${arg_DEPENDS} PRIVATE hobel_program_flags)
endfunction()

# hobel_test(<name> SOURCES <files> [DEPENDS <targets>] [CASES <functions>] [PARTS <n>])
# Every test runs once under C and once under Lithuanian, which uses a decimal comma.
# With CASES, function or function:row, each runs as a test of its own, for those that would
# take too long one after the other. One left out of the list is not run at all.
# With PARTS the functions are dealt out to that many tests, all of them. The program needs the main
# function of HOBEL_PARTS_TEST_MAIN or HOBEL_WIDGET_TEST_MAIN: another runs everything in each part.
function(hobel_test name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "PARTS" "SOURCES;DEPENDS;CASES")
  add_executable(${name} ${arg_SOURCES})
  set_target_properties(${name} PROPERTIES AUTOMOC ON)
  target_include_directories(${name} PRIVATE "${PROJECT_SOURCE_DIR}/tests")
  target_link_libraries(${name} PRIVATE ${arg_DEPENDS} Qt6::Test hobel_flags)
  # Only there to end a test that hangs. The sanitizers make the same work several times slower.
  set(limit 120)
  if(HOBEL_SANITIZE)
    set(limit 360)
  endif()
  math(EXPR limit "${limit} * ${HOBEL_TEST_TIME}")
  foreach(locale IN ITEMS C lt_LT.UTF-8)
    set(tests ${name}.${locale})
    if(arg_PARTS)
      set(tests)
      foreach(part RANGE 1 ${arg_PARTS})
        list(APPEND tests ${name}.${part}of${arg_PARTS}.${locale})
        add_test(NAME ${name}.${part}of${arg_PARTS}.${locale} COMMAND ${name})
      endforeach()
    elseif(NOT arg_CASES)
      add_test(NAME ${name}.${locale} COMMAND ${name})
    else()
      list(TRANSFORM arg_CASES REPLACE "(.+)" "${name}.\\1.${locale}" OUTPUT_VARIABLE tests)
      foreach(case IN LISTS arg_CASES)
        add_test(NAME ${name}.${case}.${locale} COMMAND ${name} ${case})
      endforeach()
    endif()
    set_tests_properties(${tests} PROPERTIES
      ENVIRONMENT "LC_ALL=${locale};HOBEL_TEST_LOCALE=${locale};HOBEL_TEST_FOLDERS=1"
      TIMEOUT ${limit})
    if(APPLE)
      # The folder of macOS is reached through a link and so long that sockets do not fit into it.
      # The tests that are about links and long names make their own.
      set_property(TEST ${tests} APPEND PROPERTY ENVIRONMENT "TMPDIR=/private/tmp")
    endif()
    if(HOBEL_SANITIZE)
      set_property(TEST ${tests} APPEND PROPERTY ENVIRONMENT
        "LSAN_OPTIONS=suppressions=${PROJECT_SOURCE_DIR}/tests/known_leaks.txt:print_suppressions=0"
        # Qt would end a single test function after five minutes, whatever the limit here is.
        "QTEST_FUNCTION_TIMEOUT=${limit}000")
    endif()
    if(arg_PARTS)
      foreach(part RANGE 1 ${arg_PARTS})
        set_property(TEST ${name}.${part}of${arg_PARTS}.${locale} APPEND PROPERTY
          ENVIRONMENT "HOBEL_TEST_PART=${part}/${arg_PARTS}")
      endforeach()
    endif()
  endforeach()
endfunction()
