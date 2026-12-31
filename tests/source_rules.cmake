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

# Comparisons that src/geom/compare.h must make. Two ways to work out the same length differ in the
# last digit, so what compares lengths with < or == answers by chance when both are equal.
# With clang-format an operator has a space on both sides and the < of a template has none.
set(measure "([A-Za-z_]*([dD]istance|[lL]ength|[rR]adius|[wW]idth|[hH]eight|[aA]ngle|[sS]weep|[tT]urn)|abs|hypot)")
function(comparison_problems result file text)
  set(found "")
  # What is compared must be readable without comments, texts and the arguments of calls.
  string(REGEX REPLACE "//[^\n]*" "" text "${text}")
  string(REGEX REPLACE "\"([^\"\\\n]|\\\\.)*\"" "" text "${text}")
  string(REPLACE ";" "," text "${text}")
  string(REPLACE "[" "(" text "${text}")
  string(REPLACE "]" ")" text "${text}")
  string(REPLACE "->" "." text "${text}")
  string(REGEX REPLACE "[ \t\n]+" " " text "${text}")
  string(REGEX REPLACE "([A-Za-z_])<[^<>()]*>" "\\1" text "${text}")

  # A tolerance added to a limit or compared with is a decision of its own what counts as equal.
  string(REGEX MATCHALL "[^ ]* ([<>]=?|[-+]) ([0-9.]+ \\* )?(geom::)?tol::k[A-Za-z]+" own "${text}")
  list(APPEND found ${own})
  string(REGEX MATCHALL "tol::k[A-Za-z]+ [<>]=? [^ ]*" own "${text}")
  list(APPEND found ${own})

  # Nor under another name.
  string(REGEX MATCHALL "double [A-Za-z_0-9]+ = [^,{}]*tol::k" names "${text}")
  foreach(name IN LISTS names)
    string(REGEX REPLACE "^double ([A-Za-z_0-9]+) .*" "\\1" name "${name}")
    string(REGEX MATCHALL "[^ ]* [<>]=? ([^ ]+ [-+] )?${name}([^A-Za-z_0-9.]|$)" own "${text}")
    list(APPEND found ${own})
    string(REGEX MATCHALL "[( ]${name} [<>]=? [^ ]*" own "${text}")
    list(APPEND found ${own})
  endforeach()

  # "Not farther apart than the gap" is a limit. Given as the tolerance it would have none itself.
  string(REGEX MATCHALL
    "is(Same\\([^,{}&|]*,|Nothing\\(|Something\\()[^,{}&|]*, ([a-z_]+\\.)*(m_)?(gap|limit|distance|clearance)\\)"
    own "${text}")
  list(APPEND found ${own})

  # Elsewhere a length is mostly one of bytes.
  if(file MATCHES "^src/(geom|doc|text|shell)/")
    set(before "")
    while(NOT text STREQUAL before)
      set(before "${text}")
      string(REGEX REPLACE "\\([^()<>]*\\)" "~" text "${text}")
    endwhile()
    # Whether something is there at all, or which way it goes, is a question about zero.
    string(REGEX REPLACE " [<>]=? 0\\.0" "" text "${text}")
    string(REGEX MATCHALL "${measure}~* [<>]=? [^ ]*" own "${text}")
    list(APPEND found ${own})
    string(REGEX MATCHALL "[^ ]* [<>]=? [-!(]*([A-Za-z_0-9~]+(\\.|::))*${measure}([^A-Za-z_]|$)" own "${text}")
    list(APPEND found ${own})
  endif()
  list(REMOVE_DUPLICATES found)
  list(TRANSFORM found PREPEND "${file}: use geom/compare.h for ")
  set(${result} ${found} PARENT_SCOPE)
endfunction()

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

  if(NOT file STREQUAL "src/geom/compare.h")
    comparison_problems(own "${file}" "${text}")
    list(APPEND problems ${own})
  endif()

  # Where another file can use it under this name, nobody sees there that it is a tolerance.
  if(file MATCHES "\\.h(h|pp|xx)?$" AND NOT file STREQUAL "src/geom/tolerance.h" AND
     text MATCHES "const(expr)? double [A-Za-z_0-9]+ =[ \n]*[^;,(){}]*tol::k")
    list(APPEND problems "${file}: a tolerance with a name of its own belongs in geom/tolerance.h")
  endif()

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
