# SPDX-License-Identifier: EUPL-1.2
# The tests that need src/shell. CMakeLists.txt includes this if it is built.
hobel_test(tst_file_type SOURCES unit/tst_file_type.cpp support/widget_test_main.h
    DEPENDS hobel_shell)
target_compile_definitions(tst_file_type PRIVATE HOBEL_ICONS="${PROJECT_SOURCE_DIR}/icons")
if(UNIX AND NOT APPLE)
  add_test(NAME installed_files COMMAND ${CMAKE_COMMAND} "-DBUILD=${PROJECT_BINARY_DIR}"
      "-DFOLDER=${CMAKE_CURRENT_BINARY_DIR}/installed" -P "${CMAKE_CURRENT_SOURCE_DIR}/installed_files.cmake")
endif()
hobel_test(tst_file_inbox SOURCES unit/tst_file_inbox.cpp support/widget_test_main.h
    DEPENDS hobel_shell)
target_compile_definitions(tst_file_inbox PRIVATE HOBEL_WINDOW="$<TARGET_FILE:hobelcam>")
add_dependencies(tst_file_inbox hobelcam)
hobel_test(review_open_window SOURCES unit/review_open_window.cpp support/widget_test_main.h
    DEPENDS hobel_shell)
target_compile_definitions(review_open_window PRIVATE HOBEL_WINDOW="$<TARGET_FILE:hobelcam>"
    HOBEL_PROGRAM="$<TARGET_FILE:hobel>")
add_dependencies(review_open_window hobelcam hobel)
hobel_test(tst_sheet_index SOURCES unit/tst_sheet_index.cpp DEPENDS hobel_shell)
hobel_test(review_snap SOURCES unit/review_snap.cpp DEPENDS hobel_shell)
hobel_test(tst_corner_picker SOURCES unit/tst_corner_picker.cpp DEPENDS hobel_shell)
hobel_test(tst_handles SOURCES unit/tst_handles.cpp DEPENDS hobel_shell)
hobel_test(tst_transformer SOURCES unit/tst_transformer.cpp DEPENDS hobel_shell)
hobel_test(tst_shown_numbers SOURCES unit/tst_shown_numbers.cpp DEPENDS hobel_shell)
hobel_test(tst_node_editor SOURCES unit/tst_node_editor.cpp unit/doc_samples.h DEPENDS hobel_shell)
hobel_test(tst_canvas SOURCES unit/tst_canvas.cpp support/widget_test_main.h DEPENDS hobel_shell)
hobel_test(tst_path_tools SOURCES unit/tst_path_tools.cpp support/peer.h support/widget_test_main.h
    DEPENDS hobel_shell)
hobel_test(tst_draw_tool SOURCES unit/tst_draw_tool.cpp support/peer.h support/widget_test_main.h
    DEPENDS hobel_shell)
hobel_test(tst_side_panel SOURCES unit/tst_side_panel.cpp support/peer.h support/widget_test_main.h
    DEPENDS hobel_shell)
hobel_test(tst_window SOURCES unit/tst_window.cpp support/peer.h support/small_pdf.h
    support/widget_test_main.h unit/doc_samples.h
    DEPENDS hobel_shell hobel_io PARTS 48)
target_compile_definitions(tst_window PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>"
    HOBEL_SLOW_HOST="$<TARGET_FILE:slow_host>")
add_dependencies(tst_window hobel slow_host)
# Reviewer's checks of unsaved work: closing while it comes back, and hosts that die in a save.
hobel_test(review_window_saving SOURCES unit/review_window_saving.cpp support/peer.h
    support/widget_test_main.h DEPENDS hobel_shell PARTS 3)
target_compile_definitions(review_window_saving PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>")
add_dependencies(review_window_saving hobel)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_compile_definitions(review_window_saving
      PRIVATE HOBEL_DYING_HOST="$<TARGET_FILE:dying_host>")
  add_dependencies(review_window_saving dying_host)
endif()
# Reviewer's checks of Reopen after a host has died at the end of a save-as.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  hobel_test(review_moved_projects SOURCES unit/review_moved_projects.cpp support/peer.h
      support/widget_test_main.h DEPENDS hobel_shell hobel_hobel PARTS 7)
  target_compile_definitions(review_moved_projects PRIVATE
      HOBEL_PROGRAM="$<TARGET_FILE:hobel>" HOBEL_DYING_HOST="$<TARGET_FILE:dying_host>")
  add_dependencies(review_moved_projects hobel dying_host)
endif()
# Kills hosts through their registry entry. HOBEL_UNSAVED_DELAYS makes it longer.
hobel_test(tst_unsaved_work SOURCES unit/tst_unsaved_work.cpp support/peer.h
    support/widget_test_main.h DEPENDS hobel_shell PARTS 8)
target_compile_definitions(tst_unsaved_work PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>")
add_dependencies(tst_unsaved_work hobel)
hobel_test(review_window_older SOURCES unit/review_window_older.cpp support/peer.h
    support/widget_test_main.h
    DEPENDS hobel_shell PARTS 8)
target_compile_definitions(review_window_older PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>")
add_dependencies(review_window_older hobel)
if(UNIX) # hosts are stopped with signals
  hobel_test(review_layers_by SOURCES unit/review_layers_by.cpp support/small_pdf.h
      support/widget_test_main.h unit/doc_samples.h
      DEPENDS hobel_shell hobel_hobel)
  target_compile_definitions(review_layers_by PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>"
      HOBEL_STUB_CDR="$<TARGET_FILE:stub_cdr>" HOBEL_STUB_DWG2DXF="$<TARGET_FILE:stub_dwg2dxf>")
  add_dependencies(review_layers_by hobel stub_cdr stub_dwg2dxf)
  hobel_test(review_shape_tools SOURCES unit/review_shape_tools.cpp support/peer.h
      support/widget_test_main.h
      DEPENDS hobel_shell)
  target_compile_definitions(review_shape_tools PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>")
  add_dependencies(review_shape_tools hobel)
  hobel_test(review_copies SOURCES unit/review_copies.cpp support/peer.h
      support/widget_test_main.h
      DEPENDS hobel_shell)
  add_executable(many_copies_host support/many_copies_host.cpp)
  target_link_libraries(many_copies_host PRIVATE hobel_hobel hobel_flags)
  target_compile_definitions(review_copies PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>"
      HOBEL_MANY_COPIES_HOST="$<TARGET_FILE:many_copies_host>")
  add_dependencies(review_copies hobel many_copies_host)
  # Each function by itself: two long ones in one part come close to the time limit.
  hobel_test(review_transforms_at_once SOURCES unit/review_transforms_at_once.cpp
      support/peer.h support/widget_test_main.h
      DEPENDS hobel_shell PARTS 47)
  add_executable(late_views_host support/late_views_host.cpp)
  target_link_libraries(late_views_host PRIVATE hobel_hobel hobel_render hobel_text hobel_flags)
  target_compile_definitions(review_transforms_at_once PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>"
      HOBEL_LATE_VIEWS_HOST="$<TARGET_FILE:late_views_host>")
  add_dependencies(review_transforms_at_once hobel late_views_host)
endif()
