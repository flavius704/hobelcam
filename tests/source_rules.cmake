# SPDX-License-Identifier: EUPL-1.2
# Checks rules of this project that a compiler does not: which module may
# include which, licence headers, and functions that depend on the locale.
# ROOT is the project folder. WIDGET_HEADERS is the QtWidgets include folder,
# searched for if not given.
cmake_minimum_required(VERSION 3.25)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/HobelModules.cmake")

if(NOT WIDGET_HEADERS)
  unset(WIDGET_HEADERS CACHE)
  find_path(WIDGET_HEADERS NAMES QLabel
    PATHS /usr/include/qt6 /usr/include/x86_64-linux-gnu/qt6 PATH_SUFFIXES QtWidgets)
endif()
file(GLOB widget_names RELATIVE "${WIDGET_HEADERS}" "${WIDGET_HEADERS}/*")
if(NOT "QLabel" IN_LIST widget_names)
  message(FATAL_ERROR "QtWidgets headers not found, so the check would miss some. Set WIDGET_HEADERS.")
endif()

set(problems "")
set(patterns "")
foreach(folder IN ITEMS src tests)
  foreach(extension IN ITEMS h hh hpp hxx inl ipp c cc cpp cxx mm)
    list(APPEND patterns "${ROOT}/${folder}/*.${extension}")
  endforeach()
endforeach()
file(GLOB_RECURSE files RELATIVE "${ROOT}" ${patterns})
foreach(file IN LISTS files)
  file(READ "${ROOT}/${file}" text)
  if(NOT text MATCHES "^// SPDX-License-Identifier: EUPL-1\\.2\n")
    list(APPEND problems "${file}: first line must be the SPDX licence line")
  endif()
  if(NOT file MATCHES "^src/([a-z]+)/")
    continue()
  endif()
  set(module "${CMAKE_MATCH_1}")
  cmake_path(GET file PARENT_PATH folder)

  string(REGEX MATCHALL "#[ \t]*include[ \t]*[<\"][^>\"\n]+" includes "${text}")
  foreach(include IN LISTS includes)
    string(REGEX REPLACE "^#[ \t]*include[ \t]*[<\"]" "" header "${include}")
    if(module STREQUAL "geom" AND header MATCHES "^(Q[A-Z]|Qt|q[a-z0-9_]+\\.h)")
      list(APPEND problems "${file}: geom may not use Qt (${header})")
    endif()
    if(NOT module STREQUAL "shell" AND
       (header MATCHES "^QtWidgets(/|$)" OR header IN_LIST widget_names))
      list(APPEND problems "${file}: only shell may use QtWidgets (${header})")
    endif()

    # "doc/a.h" is relative to src, "../doc/a.h" to the including file.
    set(target "src/${header}")
    if(header MATCHES "(^|/)\\.\\.?/")
      set(target "${folder}/${header}")
      cmake_path(NORMAL_PATH target)
    endif()
    if(target MATCHES "^src/([a-z]+)/" AND CMAKE_MATCH_1 IN_LIST HOBEL_MODULES)
      set(other "${CMAKE_MATCH_1}")
      if(NOT other STREQUAL module AND NOT other IN_LIST HOBEL_ALLOWED_${module})
        list(APPEND problems "${file}: ${module} may not depend on ${other} (${header})")
      endif()
    endif()
  endforeach()

  # Which language the letters are in says nothing about numbers.
  string(REGEX REPLACE "setlocale[ \t]*\\([ \t]*LC_CTYPE[ \t]*," "" text "${text}")
  if(text MATCHES "[^A-Za-z_](strtod|strtof|atof|stod|stof|setlocale)[ \t]*\\(")
    list(APPEND problems "${file}: ${CMAKE_MATCH_1} depends on the locale, use geom/number.h")
  endif()
endforeach()

# hobel_module() checks its own arguments. This also sees targets linked in any
# other way.
file(GLOB_RECURSE lists RELATIVE "${ROOT}" "${ROOT}/src/CMakeLists.txt" "${ROOT}/src/*.cmake"
  "${ROOT}/src/*/CMakeLists.txt")
foreach(file IN LISTS lists)
  if(NOT file MATCHES "^src/([a-z]+)/")
    continue()
  endif()
  set(module "${CMAKE_MATCH_1}")
  file(READ "${ROOT}/${file}" text)
  string(REGEX MATCHALL "(Qt[0-9]*::[A-Za-z]+|hobel_[a-z]+)" targets "${text}")
  hobel_dependency_problems(found ${module} ${targets})
  foreach(problem IN LISTS found)
    list(APPEND problems "${file}: ${problem}")
  endforeach()
endforeach()

if(problems)
  list(REMOVE_DUPLICATES problems)
  list(JOIN problems "\n  " problems)
  message(FATAL_ERROR "Source rules broken:\n  ${problems}")
endif()
