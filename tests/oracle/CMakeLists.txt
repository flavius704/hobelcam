# SPDX-License-Identifier: EUPL-1.2
add_executable(tst_oracle oracle.cpp selftest.cpp)
add_executable(tst_oracle_corners corners.cpp corners_selftest.cpp)
# The only one here that uses the geometry library: it is what gets judged.
add_executable(tst_offset_oracle corners.cpp oracle.cpp corners_driver.cpp)
target_link_libraries(tst_oracle PRIVATE hobel_flags)
target_link_libraries(tst_oracle_corners PRIVATE hobel_flags)
target_link_libraries(tst_offset_oracle PRIVATE hobel_geom hobel_flags)
# The whole set takes half a minute, but more than 20 with the sanitizers. There a few random
# shapes go through the same code.
set(share)
set(limit 120)
if(HOBEL_SANITIZE)
  set(share 24 1 random)
  set(limit 360)
endif()
foreach(locale IN ITEMS C lt_LT.UTF-8)
  add_test(NAME tst_oracle.${locale} COMMAND tst_oracle)
  add_test(NAME tst_oracle_corners.${locale} COMMAND tst_oracle_corners)
  add_test(NAME tst_offset_oracle.${locale} COMMAND tst_offset_oracle ${share})
  foreach(name IN ITEMS tst_oracle tst_oracle_corners tst_offset_oracle)
    set_tests_properties(${name}.${locale} PROPERTIES ENVIRONMENT "LC_ALL=${locale}" TIMEOUT ${limit})
  endforeach()
endforeach()
