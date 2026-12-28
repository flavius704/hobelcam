# SPDX-License-Identifier: EUPL-1.2
# Which folder of src/ may use which others. hobel_module() refuses anything
# else when targets are created, and tests/source_rules.cmake checks the includes.
set(HOBEL_MODULES geom json doc io text render proto hobel shell)
set(HOBEL_ALLOWED_geom "")
set(HOBEL_ALLOWED_json geom)
set(HOBEL_ALLOWED_doc geom)
set(HOBEL_ALLOWED_io geom json doc)
set(HOBEL_ALLOWED_text geom doc)
set(HOBEL_ALLOWED_render geom doc text)
set(HOBEL_ALLOWED_proto geom json doc)
set(HOBEL_ALLOWED_hobel geom json doc io text render proto)
# text is for the preview of the text tool. Files are read and pictures made by hosts only.
set(HOBEL_ALLOWED_shell geom doc text proto)

# Sets `out` to a list of problems with linking `targets` into module `name`.
function(hobel_dependency_problems out name)
  set(problems "")
  foreach(target IN LISTS ARGN)
    if(target MATCHES "^hobel_([a-z]+)$" AND CMAKE_MATCH_1 IN_LIST HOBEL_MODULES)
      set(other "${CMAKE_MATCH_1}")
      if(NOT other STREQUAL name AND NOT other IN_LIST HOBEL_ALLOWED_${name})
        list(APPEND problems "${name} may not depend on ${other}")
      endif()
    elseif(target MATCHES "^Qt[0-9]*::" AND name STREQUAL "geom")
      list(APPEND problems "geom may not use Qt (${target})")
    elseif(target MATCHES "^Qt[0-9]*::Widgets" AND NOT name STREQUAL "shell")
      list(APPEND problems "only shell may use QtWidgets (${target})")
    endif()
  endforeach()
  set(${out} "${problems}" PARENT_SCOPE)
endfunction()
