# SPDX-License-Identifier: EUPL-1.2
# Shows that source_rules.cmake accepts good files and finds each kind of violation.
set(spdx "// SPDX-License-Identifier: EUPL-1.2\n")

function(check name path content expected)
  file(REMOVE_RECURSE "${WORK}")
  file(WRITE "${WORK}/${path}" "${content}")
  execute_process(COMMAND ${CMAKE_COMMAND} -DROOT=${WORK} -DWIDGET_HEADERS=${WIDGET_HEADERS}
      -P ${CMAKE_CURRENT_LIST_DIR}/source_rules.cmake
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
check(shell_render src/shell/a.cpp "${spdx}#include \"render/render.h\"\n" "shell may not depend on render")
check(shell_text src/shell/a.cpp "${spdx}#include \"text/outline.h\"\n" ok)
check(locale src/io/a.cpp "${spdx}double d = std::stod(s);\n" "depends on the locale")
check(letters src/text/a.cpp "${spdx}std::setlocale(LC_CTYPE, \"C\");\n" ok)
check(numbers src/text/a.cpp "${spdx}std::setlocale(LC_CTYPE, \"C\");\nstd::setlocale(LC_ALL, \"\");\n"
  "depends on the locale")
check(link src/io/CMakeLists.txt "target_link_libraries(x Qt6::Widgets)\n" "only shell may use QtWidgets")
# Found by B in review.
check(short_widget src/io/a.cpp "${spdx}#include <QLabel>\n" "only shell may use QtWidgets")
check(lower_widget src/io/a.cpp "${spdx}#include <qlabel.h>\n" "only shell may use QtWidgets")
check(relative src/geom/a.cpp "${spdx}#include \"../doc/document.h\"\n" "geom may not depend on doc")
check(relative_deep src/geom/x/a.cpp "${spdx}#include \"./../../doc/a.h\"\n" "geom may not depend on doc")
check(relative_good src/doc/a.cpp "${spdx}#include \"../geom/a.h\"\n#include \"./b.h\"\n" ok)
check(link_up src/geom/CMakeLists.txt "hobel_module(geom SOURCES a.cpp DEPENDS hobel_doc)\n"
      "geom may not depend on doc")
check(link_good src/doc/CMakeLists.txt "hobel_module(doc SOURCES a.cpp DEPENDS hobel_geom Qt6::Core)\n" ok)
check(other_extension src/geom/a.hpp "${spdx}#include <QString>\n" "geom may not use Qt")
check(gui_is_fine src/render/a.cpp "${spdx}#include <QImage>\n#include <QTextLayout>\n" ok)
file(REMOVE_RECURSE "${WORK}")
