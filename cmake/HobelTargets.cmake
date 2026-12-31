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
# Tests of what is worked out run again as NAME.digits1 and so on, with the label last-digits:
# with other last digits, see tests/support/last_digits.cpp. Whatever a new module is called, its
# tests are among them. Only those about the window, the host and the protocol are not.
# With CASES, function or function:row, each runs as a test of its own, for those that would
# take too long one after the other. One left out of the list is not run at all.
# With PARTS the functions are dealt out to that many tests, all of them. The program needs the main
# function of HOBEL_PARTS_TEST_MAIN or HOBEL_WIDGET_TEST_MAIN: another runs everything in each part.
if(HOBEL_LAST_DIGITS)
  add_library(last_digits MODULE "${PROJECT_SOURCE_DIR}/tests/support/last_digits.cpp")
  # Or the compiler would put one function in terms of another.
  target_compile_options(last_digits PRIVATE -fno-builtin)
  target_link_libraries(last_digits PRIVATE hobel_flags ${CMAKE_DL_LIBS})
endif()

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
  # What needs the protocol, the host or the window waits for other programs most of the time. Some of
  # them work something out too, as the view does. The geometry behind that has tests of its own.
  set(shaken ${HOBEL_LAST_DIGITS})
  foreach(other IN ITEMS hobel_proto hobel_hobel hobel_shell Qt6::Core Qt6::Gui Qt6::Network)
    if(other IN_LIST arg_DEPENDS)
      set(shaken)
    endif()
  endforeach()
  list(TRANSFORM shaken PREPEND digits)
  foreach(run IN ITEMS C lt_LT.UTF-8 LISTS shaken)
    set(locale ${run})
    if(run MATCHES "^digits")
      set(locale C)
    endif()
    set(tests ${name}.${run})
    if(arg_PARTS)
      set(tests)
      foreach(part RANGE 1 ${arg_PARTS})
        list(APPEND tests ${name}.${part}of${arg_PARTS}.${run})
        add_test(NAME ${name}.${part}of${arg_PARTS}.${run} COMMAND ${name})
      endforeach()
    elseif(NOT arg_CASES)
      add_test(NAME ${name}.${run} COMMAND ${name})
    else()
      list(TRANSFORM arg_CASES REPLACE "(.+)" "${name}.\\1.${run}" OUTPUT_VARIABLE tests)
      foreach(case IN LISTS arg_CASES)
        add_test(NAME ${name}.${case}.${run} COMMAND ${name} ${case})
      endforeach()
    endif()
    set_tests_properties(${tests} PROPERTIES
      ENVIRONMENT "LC_ALL=${locale};HOBEL_TEST_LOCALE=${locale};HOBEL_TEST_FOLDERS=1"
      TIMEOUT ${limit})
    if(run MATCHES "^digits(.+)")
      set_property(TEST ${tests} APPEND PROPERTY ENVIRONMENT
        "HOBEL_LAST_DIGITS=${CMAKE_MATCH_1}" "LD_PRELOAD=$<TARGET_FILE:last_digits>")
      set_property(TEST ${tests} APPEND PROPERTY LABELS last-digits)
    endif()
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
        set_property(TEST ${name}.${part}of${arg_PARTS}.${run} APPEND PROPERTY
          ENVIRONMENT "HOBEL_TEST_PART=${part}/${arg_PARTS}")
      endforeach()
    endif()
  endforeach()
endfunction()

# hobel_check(<program> [TIMEOUT <seconds>])
# Runs a small program that returns 0 if all is well, and like hobel_test() again with other last
# digits. Only for programs about what is worked out.
function(hobel_check name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "TIMEOUT" "")
  add_test(NAME ${name} COMMAND ${name})
  set(tests ${name})
  foreach(digits IN LISTS HOBEL_LAST_DIGITS)
    add_test(NAME ${name}.digits${digits} COMMAND ${name})
    set_tests_properties(${name}.digits${digits} PROPERTIES LABELS last-digits
      # Text is worked out with Qt, which would look for a screen.
      ENVIRONMENT
      "HOBEL_LAST_DIGITS=${digits};LD_PRELOAD=$<TARGET_FILE:last_digits>;QT_QPA_PLATFORM=offscreen")
    list(APPEND tests ${name}.digits${digits})
  endforeach()
  if(arg_TIMEOUT)
    set_tests_properties(${tests} PROPERTIES TIMEOUT ${arg_TIMEOUT})
  endif()
endfunction()
