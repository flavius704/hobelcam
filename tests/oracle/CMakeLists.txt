# SPDX-License-Identifier: EUPL-1.2
add_executable(tst_oracle oracle.cpp selftest.cpp)
target_link_libraries(tst_oracle PRIVATE hobel_flags)
foreach(locale IN ITEMS C lt_LT.UTF-8)
  add_test(NAME tst_oracle.${locale} COMMAND tst_oracle)
  set_tests_properties(tst_oracle.${locale} PROPERTIES ENVIRONMENT "LC_ALL=${locale}" TIMEOUT 120)
endforeach()
