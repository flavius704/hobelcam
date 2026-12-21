# SPDX-License-Identifier: EUPL-1.2
# Shows that source_rules.cmake accepts good files and finds each kind of violation.
set(spdx "// SPDX-License-Identifier: EUPL-1.2\n")

function(check name path content expected)
  file(REMOVE_RECURSE "${WORK}")
  file(WRITE "${WORK}/${path}" "${content}")
  execute_process(COMMAND ${CMAKE_COMMAND} -DROOT=${WORK} -P ${CMAKE_CURRENT_LIST_DIR}/source_rules.cmake
    RESULT_VARIABLE result ERROR_VARIABLE error OUTPUT_QUIET)
  string(REGEX REPLACE "[ \n]+" " " error "${error}")
  if(expected STREQUAL "ok")
    if(NOT result EQUAL 0)
      message(SEND_ERROR "${name}: should pass, but: ${error}")
    endif()
  elseif(result EQUAL 0 OR NOT error MATCHES "${expected}")
    message(SEND_ERROR "${name}: expected '${expected}', got: ${error}")
  endif()
endfunction()

check(good src/doc/a.cpp "${spdx}#include \"geom/number.h\"\n#include <QString>\n" ok)
check(no_licence src/doc/a.cpp "int x;\n" "SPDX")
check(qt_in_geom src/geom/a.cpp "${spdx}#include <QString>\n" "geom may not use Qt")
check(qtcore_in_geom src/geom/a.h "${spdx}#include <QtCore/qglobal.h>\n" "geom may not use Qt")
check(widgets_in_io src/io/a.cpp "${spdx}#include <QtWidgets/QLabel>\n" "only shell may use QtWidgets")
check(upward src/geom/a.cpp "${spdx}#include \"doc/document.h\"\n" "geom may not depend on doc")
check(shell_io src/shell/a.cpp "${spdx}#include \"io/dxf.h\"\n" "shell may not depend on io")
check(locale src/io/a.cpp "${spdx}double d = std::stod(s);\n" "depends on the locale")
check(link src/io/CMakeLists.txt "target_link_libraries(x Qt6::Widgets)\n" "only shell may link")
file(REMOVE_RECURSE "${WORK}")
