# SPDX-License-Identifier: EUPL-1.2
add_test(NAME source_rules
  COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/source_rules.cmake)
add_test(NAME source_rules_selftest
  COMMAND ${CMAKE_COMMAND} -DWORK=${CMAKE_CURRENT_BINARY_DIR}/source_rules_selftest
          -P ${CMAKE_CURRENT_SOURCE_DIR}/source_rules_selftest.cmake)

hobel_test(tst_number SOURCES unit/tst_number.cpp DEPENDS hobel_geom)
