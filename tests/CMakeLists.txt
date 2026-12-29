# SPDX-License-Identifier: EUPL-1.2
find_path(HOBEL_WIDGET_HEADERS NAMES QLabel HINTS ${Qt6Core_INCLUDE_DIRS}
  PATH_SUFFIXES QtWidgets ../QtWidgets REQUIRED)
add_test(NAME source_rules
  COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR}
    -DWIDGET_HEADERS=${HOBEL_WIDGET_HEADERS} -P ${CMAKE_CURRENT_SOURCE_DIR}/source_rules.cmake)
add_test(NAME source_rules_selftest
  COMMAND ${CMAKE_COMMAND} -DWORK=${CMAKE_CURRENT_BINARY_DIR}/source_rules_selftest
    -DWIDGET_HEADERS=${HOBEL_WIDGET_HEADERS} -P ${CMAKE_CURRENT_SOURCE_DIR}/source_rules_selftest.cmake)

add_subdirectory(oracle)

hobel_test(tst_number SOURCES unit/tst_number.cpp DEPENDS hobel_geom)
hobel_test(tst_geom SOURCES unit/tst_geom.cpp DEPENDS hobel_geom)
hobel_test(tst_polynomial SOURCES unit/tst_polynomial.cpp DEPENDS hobel_geom)
hobel_test(tst_fit SOURCES unit/tst_fit.cpp DEPENDS hobel_geom)
hobel_test(tst_check SOURCES unit/tst_check.cpp DEPENDS hobel_geom)
hobel_test(review_check SOURCES unit/review_check.cpp DEPENDS hobel_geom)
hobel_test(tst_doubled SOURCES unit/tst_doubled.cpp DEPENDS hobel_geom)
hobel_test(tst_chop SOURCES unit/tst_chop.cpp DEPENDS hobel_geom PARTS 8)
hobel_test(tst_leftover SOURCES unit/tst_leftover.cpp DEPENDS hobel_geom)
hobel_test(tst_shapes SOURCES unit/tst_shapes.cpp DEPENDS hobel_geom)
hobel_test(review_kept_pieces SOURCES unit/review_kept_pieces.cpp DEPENDS hobel_geom)
hobel_test(tst_bspline SOURCES unit/tst_bspline.cpp DEPENDS hobel_geom)
hobel_test(tst_fillet SOURCES unit/tst_fillet.cpp DEPENDS hobel_geom)
hobel_test(tst_intersect SOURCES unit/tst_intersect.cpp DEPENDS hobel_geom)
hobel_test(tst_nodes SOURCES unit/tst_nodes.cpp DEPENDS hobel_geom)
hobel_test(review_nodes SOURCES unit/review_nodes.cpp DEPENDS hobel_geom)
hobel_test(tst_track SOURCES unit/tst_track.cpp DEPENDS hobel_geom)
hobel_test(tst_path SOURCES unit/tst_path.cpp DEPENDS hobel_geom)
hobel_test(review_path SOURCES unit/review_path.cpp DEPENDS hobel_geom)
hobel_test(review_join SOURCES unit/review_join.cpp DEPENDS hobel_geom)
hobel_test(tst_boolean SOURCES unit/tst_boolean.cpp oracle/oracle.cpp DEPENDS hobel_geom)
# Unoptimized, with sanitizers, the oracle's sampling took most of tst_boolean's
# time limit (M1-21). It stays sanitized; tst_oracle, in its own directory, keeps
# the build type's optimization.
if(HOBEL_SANITIZE)
  set_property(SOURCE oracle/oracle.cpp APPEND PROPERTY COMPILE_OPTIONS -O2)
endif()
hobel_test(tst_corner SOURCES unit/tst_corner.cpp DEPENDS hobel_geom)
hobel_test(tst_offset SOURCES unit/tst_offset.cpp DEPENDS hobel_geom PARTS 4)
hobel_test(tst_parallel SOURCES unit/tst_parallel.cpp DEPENDS hobel_geom PARTS 14)
hobel_test(tst_goes_on SOURCES unit/tst_goes_on.cpp DEPENDS hobel_geom PARTS 8)
hobel_test(tst_command SOURCES unit/tst_command.cpp DEPENDS hobel_doc)
hobel_test(review_move_reorder SOURCES unit/review_move_reorder.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_document SOURCES unit/tst_document.cpp unit/doc_samples.h DEPENDS hobel_doc)
hobel_test(tst_many_objects SOURCES unit/tst_many_objects.cpp unit/doc_samples.h DEPENDS hobel_doc)
hobel_test(review_many_steps SOURCES unit/review_many_steps.cpp unit/doc_samples.h DEPENDS hobel_doc)
hobel_test(tst_session SOURCES unit/tst_session.cpp unit/doc_samples.h DEPENDS hobel_doc)
hobel_test(tst_selection_commands SOURCES unit/tst_selection_commands.cpp unit/doc_samples.h DEPENDS hobel_doc)
hobel_test(tst_preconditions SOURCES unit/tst_preconditions.cpp unit/doc_samples.h DEPENDS hobel_doc)
hobel_test(tst_references SOURCES unit/tst_references.cpp unit/doc_samples.h DEPENDS hobel_doc)
hobel_test(tst_structure_commands SOURCES unit/tst_structure_commands.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_draw_commands SOURCES unit/tst_draw_commands.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_selector SOURCES unit/tst_selector.cpp unit/doc_samples.h DEPENDS hobel_doc)
hobel_test(tst_query_commands SOURCES unit/tst_query_commands.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_doc_arrange SOURCES unit/tst_doc_arrange.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_path_commands SOURCES unit/tst_path_commands.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(review_shape_commands SOURCES unit/review_shape_commands.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(review_offset_hints SOURCES unit/review_offset_hints.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(review_older_repairs SOURCES unit/review_older_repairs.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(review_older_commands SOURCES unit/review_older_commands.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(review_stopping_paths SOURCES unit/review_stopping_paths.cpp unit/doc_samples.h
    DEPENDS hobel_doc PARTS 3)
hobel_test(review_node_commands SOURCES unit/review_node_commands.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
target_compile_options(review_node_commands PRIVATE -UQT_NO_CAST_FROM_ASCII)
hobel_test(review_remove_segments SOURCES unit/review_remove_segments.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_node_commands SOURCES unit/tst_node_commands.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_doubled_commands SOURCES unit/tst_doubled_commands.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_chop_commands SOURCES unit/tst_chop_commands.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_leftover_commands SOURCES unit/tst_leftover_commands.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(review_chop SOURCES unit/review_chop.cpp unit/doc_samples.h
    DEPENDS hobel_doc PARTS 17)
hobel_test(review_leftover SOURCES unit/review_leftover.cpp unit/doc_samples.h
    DEPENDS hobel_doc PARTS 3)
hobel_test(tst_shape_commands SOURCES unit/tst_shape_commands.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_shape_numbers SOURCES unit/tst_shape_numbers.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_doc_text SOURCES unit/tst_doc_text.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_doc_import SOURCES unit/tst_doc_import.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_file_reader SOURCES unit/tst_file_reader.cpp unit/doc_samples.h
    DEPENDS hobel_hobel)
# Without hobel_flags: AddressSanitizer cannot start under a limit on memory.
add_executable(stub_converter support/stub_converter.cpp)
target_compile_options(stub_converter PRIVATE -Wall -Wextra -Wpedantic -Werror)
hobel_test(tst_converter SOURCES unit/tst_converter.cpp unit/doc_samples.h
    DEPENDS hobel_hobel)
target_compile_definitions(tst_converter
    PRIVATE HOBEL_STUB_CONVERTER="$<TARGET_FILE:stub_converter>")
add_dependencies(tst_converter stub_converter)
add_executable(stub_cdr support/stub_cdr.cpp)
target_compile_options(stub_cdr PRIVATE -Wall -Wextra -Wpedantic -Werror)
hobel_test(tst_cdr SOURCES unit/tst_cdr.cpp unit/doc_samples.h
    DEPENDS hobel_hobel)
target_compile_definitions(tst_cdr PRIVATE HOBEL_STUB_CDR="$<TARGET_FILE:stub_cdr>")
add_dependencies(tst_cdr stub_cdr)
add_executable(stub_dwg2dxf support/stub_dwg2dxf.cpp)
target_compile_options(stub_dwg2dxf PRIVATE -Wall -Wextra -Wpedantic -Werror)
hobel_test(tst_dwg SOURCES unit/tst_dwg.cpp unit/doc_samples.h
    DEPENDS hobel_hobel)
target_compile_definitions(tst_dwg PRIVATE HOBEL_STUB_DWG2DXF="$<TARGET_FILE:stub_dwg2dxf>")
add_dependencies(tst_dwg stub_dwg2dxf)
hobel_test(tst_ghostscript SOURCES unit/tst_ghostscript.cpp unit/doc_samples.h
    DEPENDS hobel_hobel)
hobel_test(review_import_programs SOURCES unit/review_import_programs.cpp unit/doc_samples.h
    DEPENDS hobel_hobel)
hobel_test(tst_doc_check SOURCES unit/tst_doc_check.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_doc_export SOURCES unit/tst_doc_export.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_doc_view SOURCES unit/tst_doc_view.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_picture SOURCES unit/tst_picture.cpp unit/doc_samples.h
    DEPENDS hobel_doc hobel_render)
hobel_test(tst_file_writer SOURCES unit/tst_file_writer.cpp unit/doc_samples.h
    DEPENDS hobel_hobel)
hobel_test(tst_doc_transform SOURCES unit/tst_doc_transform.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(tst_text SOURCES unit/tst_text.cpp unit/doc_samples.h DEPENDS hobel_text PARTS 5)
hobel_test(review_long_lines SOURCES unit/review_long_lines.cpp DEPENDS hobel_text)
hobel_test(review_font_names SOURCES unit/review_font_names.cpp DEPENDS hobel_text)
hobel_test(review_unnamed_weight SOURCES unit/review_unnamed_weight.cpp DEPENDS hobel_text)
hobel_test(tst_curve_text SOURCES unit/tst_curve_text.cpp unit/doc_samples.h
    DEPENDS hobel_text hobel_io)
# The rules of the format for a text along a curve, worked out again without the program (6 s).
hobel_test(review_curve_text SOURCES unit/review_curve_text.cpp unit/doc_samples.h
    DEPENDS hobel_text)
# Damaged files, odd fonts, refusals, giving up (40 s).
hobel_test(review_curve_breaks SOURCES unit/review_curve_breaks.cpp unit/doc_samples.h
    DEPENDS hobel_text hobel_io PARTS 4)
# Every kind of command that adds, at both limits of a project (12 s).
hobel_test(review_limits SOURCES unit/review_limits.cpp unit/doc_samples.h DEPENDS hobel_doc
    PARTS 11)
hobel_test(tst_inflate SOURCES unit/tst_inflate.cpp DEPENDS hobel_io)
hobel_test(tst_json SOURCES unit/tst_json.cpp DEPENDS hobel_io)
hobel_test(tst_proto SOURCES unit/tst_proto.cpp DEPENDS hobel_proto)
hobel_test(tst_registry SOURCES unit/tst_registry.cpp DEPENDS hobel_proto)
# A process of its own, since locks end with a process and races need several.
add_executable(stub_host support/stub_host.cpp)
target_link_libraries(stub_host PRIVATE hobel_proto hobel_flags)
hobel_test(tst_host_finder SOURCES unit/tst_host_finder.cpp DEPENDS hobel_proto)
target_compile_definitions(tst_host_finder PRIVATE HOBEL_STUB_HOST="$<TARGET_FILE:stub_host>")
add_dependencies(tst_host_finder stub_host)
add_executable(slow_host support/slow_host.cpp)
target_include_directories(slow_host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(slow_host PRIVATE hobel_hobel hobel_flags)
hobel_test(tst_host SOURCES unit/tst_host.cpp support/peer.h DEPENDS hobel_proto PARTS 2)
target_compile_definitions(tst_host PRIVATE HOBEL_SLOW_HOST="$<TARGET_FILE:slow_host>")
add_dependencies(tst_host slow_host)
hobel_test(tst_host_files SOURCES unit/tst_host_files.cpp support/peer.h
    DEPENDS hobel_io hobel_proto)
target_compile_definitions(tst_host_files PRIVATE HOBEL_SLOW_HOST="$<TARGET_FILE:slow_host>")
add_dependencies(tst_host_files slow_host)
if(UNIX) # hosts are stopped with signals
  hobel_test(tst_command_line SOURCES unit/tst_command_line.cpp support/peer.h
      DEPENDS hobel_hobel PARTS 3)
  target_compile_definitions(tst_command_line PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>"
      HOBEL_SLOW_HOST="$<TARGET_FILE:slow_host>" HOBEL_DOCS="${PROJECT_SOURCE_DIR}/docs")
  add_dependencies(tst_command_line hobel slow_host)
  # Needs a shell, for names that are not UTF-8.
  hobel_test(review_cli_ends SOURCES unit/review_cli_ends.cpp DEPENDS hobel_doc)
  target_compile_definitions(review_cli_ends PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>")
  add_dependencies(review_cli_ends hobel)
  hobel_test(review_moved_recovery SOURCES unit/review_moved_recovery.cpp support/peer.h
      DEPENDS hobel_hobel)
  target_compile_definitions(review_moved_recovery PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>")
  add_dependencies(review_moved_recovery hobel)
  hobel_test(tst_text_languages SOURCES unit/tst_text_languages.cpp DEPENDS Qt6::Gui)
  target_compile_definitions(tst_text_languages PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>")
  add_dependencies(tst_text_languages hobel)
  hobel_test(tst_mcp SOURCES unit/tst_mcp.cpp support/peer.h DEPENDS hobel_hobel)
  target_compile_definitions(tst_mcp PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>"
      HOBEL_SLOW_HOST="$<TARGET_FILE:slow_host>" HOBEL_STUB_HOST="$<TARGET_FILE:stub_host>")
  add_dependencies(tst_mcp hobel slow_host stub_host)
  # The protocol's acceptance tests with several clients. They speak it themselves, so without
  # hobel_proto.
  hobel_test(accept_clients SOURCES unit/accept_clients.cpp DEPENDS Qt6::Network PARTS 6)
  target_compile_definitions(accept_clients PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>")
  add_dependencies(accept_clients hobel)
endif()
hobel_test(tst_staged_file SOURCES unit/tst_staged_file.cpp DEPENDS hobel_io)
hobel_test(review_host SOURCES unit/review_host.cpp DEPENDS hobel_proto)
target_compile_definitions(review_host PRIVATE HOBEL_SLOW_HOST="$<TARGET_FILE:slow_host>")
add_dependencies(review_host slow_host)
hobel_test(review_host_files SOURCES unit/review_host_files.cpp support/peer.h
    DEPENDS hobel_io hobel_proto PARTS 4)
target_compile_definitions(review_host_files PRIVATE HOBEL_SLOW_HOST="$<TARGET_FILE:slow_host>")
add_dependencies(review_host_files slow_host)
hobel_test(review_registry SOURCES unit/review_registry.cpp DEPENDS hobel_proto)
target_compile_definitions(review_registry PRIVATE HOBEL_STUB_HOST="$<TARGET_FILE:stub_host>")
add_dependencies(review_registry stub_host)
hobel_test(review_case SOURCES unit/review_case.cpp DEPENDS hobel_proto)
hobel_test(tst_view SOURCES unit/tst_view.cpp DEPENDS hobel_proto)
hobel_test(tst_proto_large SOURCES unit/tst_proto_large.cpp DEPENDS hobel_proto
    CASES largestMessages:numbers largestMessages:arrays largestMessages:strings manyMembers)
hobel_test(tst_zip SOURCES unit/tst_zip.cpp DEPENDS hobel_io)
target_compile_definitions(tst_zip PRIVATE
  HOBEL_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
hobel_test(tst_xml SOURCES unit/tst_xml.cpp DEPENDS hobel_io)
hobel_test(tst_dxf SOURCES unit/tst_dxf.cpp support/imported_text.h DEPENDS hobel_io)
hobel_test(tst_svg SOURCES unit/tst_svg.cpp support/imported_text.h DEPENDS hobel_io)
hobel_test(tst_ai SOURCES unit/tst_ai.cpp support/imported_text.h DEPENDS hobel_io)
hobel_test(tst_wmf SOURCES unit/tst_wmf.cpp support/imported_text.h DEPENDS hobel_io)
hobel_test(review_import_readers
    SOURCES unit/review_import_readers.cpp support/imported_text.h DEPENDS hobel_io)
# Reviewer's checks for the pieces an import leaves out because they are too short.
hobel_test(review_tiny_pieces SOURCES unit/review_tiny_pieces.cpp DEPENDS hobel_io)
hobel_test(review_m2_readers
    SOURCES unit/review_m2_readers.cpp support/imported_text.h DEPENDS hobel_io
    PARTS 2)
hobel_test(review_m2_repairs SOURCES unit/review_m2_repairs.cpp DEPENDS hobel_io PARTS 7)
hobel_test(tst_svg_write SOURCES unit/tst_svg_write.cpp support/imported_text.h DEPENDS hobel_io)
hobel_test(tst_dxf_write SOURCES unit/tst_dxf_write.cpp support/imported_text.h DEPENDS hobel_io)
hobel_test(review_writers SOURCES unit/review_writers.cpp unit/doc_samples.h DEPENDS hobel_io)
hobel_test(tst_pdf SOURCES unit/tst_pdf.cpp support/imported_text.h DEPENDS hobel_io)
hobel_test(tst_pdf_parts SOURCES unit/tst_pdf_parts.cpp DEPENDS hobel_io)
hobel_test(tst_hbl_read SOURCES unit/tst_hbl_read.cpp unit/doc_samples.h DEPENDS hobel_io)
target_compile_definitions(tst_hbl_read PRIVATE
  HOBEL_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
hobel_test(review_hbl_read SOURCES unit/review_hbl_read.cpp DEPENDS hobel_io)
hobel_test(tst_hbl_write SOURCES unit/tst_hbl_write.cpp DEPENDS hobel_io)
target_compile_definitions(tst_hbl_write PRIVATE
  HOBEL_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
hobel_test(review_hbl_write SOURCES unit/review_hbl_write.cpp unit/doc_samples.h
    DEPENDS hobel_io)
hobel_test(review_text_align SOURCES unit/review_text_align.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(review_proto SOURCES unit/review_proto.cpp DEPENDS hobel_proto)
hobel_test(review_references SOURCES unit/review_references.cpp unit/doc_samples.h
    DEPENDS hobel_doc)
hobel_test(review_view SOURCES unit/review_view.cpp DEPENDS hobel_proto)

# Written by the reviewer of a task, without QtTest.
add_executable(review_geom unit/review_geom.cpp)
target_link_libraries(review_geom PRIVATE hobel_flags hobel_geom)
add_test(NAME review_geom COMMAND review_geom)
add_executable(review_batch unit/review_batch.cpp)
target_link_libraries(review_batch PRIVATE hobel_flags hobel_doc)
add_test(NAME review_batch COMMAND review_batch)
add_executable(review_meetings unit/review_meetings.cpp)
target_link_libraries(review_meetings PRIVATE hobel_flags hobel_geom)
add_test(NAME review_meetings COMMAND review_meetings)
add_executable(review_cubic_visits unit/review_cubic_visits.cpp)
target_link_libraries(review_cubic_visits PRIVATE hobel_flags hobel_geom)
add_test(NAME review_cubic_visits COMMAND review_cubic_visits)
add_executable(review_fillet unit/review_fillet.cpp)
target_include_directories(review_fillet PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(review_fillet PRIVATE hobel_flags hobel_geom)
add_test(NAME review_fillet COMMAND review_fillet)
# Full of command names and arguments, so with plain string literals.
add_executable(review_transform_outlines unit/review_transform_outlines.cpp)
target_link_libraries(review_transform_outlines PRIVATE hobel_flags hobel_doc)
target_compile_options(review_transform_outlines PRIVATE -UQT_NO_CAST_FROM_ASCII)
add_test(NAME review_transform_outlines COMMAND review_transform_outlines)
add_executable(review_transform_sequences unit/review_transform_sequences.cpp)
target_link_libraries(review_transform_sequences PRIVATE hobel_flags hobel_doc)
target_compile_options(review_transform_sequences PRIVATE -UQT_NO_CAST_FROM_ASCII)
add_test(NAME review_transform_sequences COMMAND review_transform_sequences)
add_executable(review_transform_round unit/review_transform_round.cpp)
target_link_libraries(review_transform_round PRIVATE hobel_flags hobel_doc)
target_compile_options(review_transform_round PRIVATE -UQT_NO_CAST_FROM_ASCII)
add_test(NAME review_transform_round COMMAND review_transform_round)
# Full of ids and selectors, so with plain string literals.
add_executable(review_selector_names unit/review_selector_names.cpp)
target_link_libraries(review_selector_names PRIVATE hobel_flags hobel_doc)
target_compile_options(review_selector_names PRIVATE -UQT_NO_CAST_FROM_ASCII)
add_test(NAME review_selector_names COMMAND review_selector_names)
add_executable(review_halvings unit/review_halvings.cpp)
target_link_libraries(review_halvings PRIVATE hobel_flags hobel_geom)
add_test(NAME review_halvings COMMAND review_halvings)
add_executable(review_round_cubics unit/review_round_cubics.cpp)
target_link_libraries(review_round_cubics PRIVATE hobel_flags hobel_geom)
add_test(NAME review_round_cubics COMMAND review_round_cubics)
# Full of command names and arguments, so with plain string literals.
add_executable(review_members unit/review_members.cpp)
target_link_libraries(review_members PRIVATE hobel_flags hobel_doc)
target_compile_options(review_members PRIVATE -UQT_NO_CAST_FROM_ASCII)
add_test(NAME review_members COMMAND review_members)
add_executable(review_offset unit/review_offset.cpp)
target_link_libraries(review_offset PRIVATE hobel_flags hobel_geom)
add_test(NAME review_offset COMMAND review_offset)
# Reviewer's checks for offsets beside a cubic with a very short handle.
add_executable(review_offset_handles unit/review_offset_handles.cpp)
target_link_libraries(review_offset_handles PRIVATE hobel_flags hobel_geom)
add_test(NAME review_offset_handles COMMAND review_offset_handles)
# Reviewer's checks for sharp corners at thin tips with a short side and at small fillets.
add_executable(review_offset_tips unit/review_offset_tips.cpp)
target_link_libraries(review_offset_tips PRIVATE hobel_flags hobel_geom)
add_test(NAME review_offset_tips COMMAND review_offset_tips)
# Reviewer's checks for curves that bend tightly on purpose.
add_executable(review_offset_thin_ends unit/review_offset_thin_ends.cpp)
target_link_libraries(review_offset_thin_ends PRIVATE hobel_flags hobel_geom)
add_test(NAME review_offset_thin_ends COMMAND review_offset_thin_ends)
# Reviewer's checks for sharp and bevelled corners beside curves that bend tightly.
add_executable(review_offset_tight_bends unit/review_offset_tight_bends.cpp)
target_link_libraries(review_offset_tight_bends PRIVATE hobel_flags hobel_geom)
add_test(NAME review_offset_tight_bends COMMAND review_offset_tight_bends)
# Reviewer's checks for lines beside open contours, and for the command that makes them.
add_executable(review_parallel unit/review_parallel.cpp)
target_link_libraries(review_parallel PRIVATE hobel_flags hobel_geom)
add_test(NAME review_parallel COMMAND review_parallel)
add_executable(review_open_offsets unit/review_open_offsets.cpp)
target_link_libraries(review_open_offsets PRIVATE hobel_flags hobel_doc)
target_compile_options(review_open_offsets PRIVATE -UQT_NO_CAST_FROM_ASCII)
add_test(NAME review_open_offsets COMMAND review_open_offsets)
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
if(UNIX) # hosts are stopped with signals
  hobel_test(tst_window SOURCES unit/tst_window.cpp support/peer.h support/small_pdf.h
      support/widget_test_main.h unit/doc_samples.h
      DEPENDS hobel_shell hobel_io PARTS 16)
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
  if(UNIX)
    hobel_test(tst_unsaved_work SOURCES unit/tst_unsaved_work.cpp support/peer.h
        support/widget_test_main.h DEPENDS hobel_shell PARTS 8)
    target_compile_definitions(tst_unsaved_work PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>")
    add_dependencies(tst_unsaved_work hobel)
  endif()
  hobel_test(review_layers_by SOURCES unit/review_layers_by.cpp support/small_pdf.h
      support/widget_test_main.h unit/doc_samples.h
      DEPENDS hobel_shell hobel_hobel)
  target_compile_definitions(review_layers_by PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>"
      HOBEL_STUB_CDR="$<TARGET_FILE:stub_cdr>" HOBEL_STUB_DWG2DXF="$<TARGET_FILE:stub_dwg2dxf>")
  add_dependencies(review_layers_by hobel stub_cdr stub_dwg2dxf)
  hobel_test(review_window_older SOURCES unit/review_window_older.cpp support/peer.h
      support/widget_test_main.h
      DEPENDS hobel_shell PARTS 6)
  target_compile_definitions(review_window_older PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>")
  add_dependencies(review_window_older hobel)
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
  hobel_test(review_transforms_at_once SOURCES unit/review_transforms_at_once.cpp
      support/peer.h support/widget_test_main.h
      DEPENDS hobel_shell PARTS 4)
  target_compile_definitions(review_transforms_at_once PRIVATE HOBEL_PROGRAM="$<TARGET_FILE:hobel>")
  add_dependencies(review_transforms_at_once hobel)
endif()
# Full of command names and arguments, so with plain string literals.
hobel_test(review_preconditions SOURCES unit/review_preconditions.cpp unit/doc_samples.h DEPENDS hobel_doc)
target_compile_options(review_preconditions PRIVATE -UQT_NO_CAST_FROM_ASCII)
hobel_test(tst_journal SOURCES unit/tst_journal.cpp unit/doc_samples.h
    DEPENDS hobel_doc hobel_io hobel_proto hobel_hobel PARTS 4)
hobel_test(tst_recovery SOURCES unit/tst_recovery.cpp support/peer.h
    DEPENDS hobel_io hobel_proto hobel_hobel)
target_compile_definitions(tst_recovery PRIVATE HOBEL_SLOW_HOST="$<TARGET_FILE:slow_host>")
add_dependencies(tst_recovery slow_host)
hobel_test(review_old_journals SOURCES unit/review_old_journals.cpp support/peer.h
    DEPENDS hobel_io hobel_proto hobel_hobel)
target_compile_definitions(review_old_journals PRIVATE HOBEL_SLOW_HOST="$<TARGET_FILE:slow_host>")
add_dependencies(review_old_journals slow_host)
# Stands in front of functions of the C library, as dying_host does.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    hobel_test(review_older_format SOURCES unit/review_older_format.cpp unit/doc_samples.h
        DEPENDS hobel_doc hobel_io hobel_proto hobel_hobel)
    set_target_properties(review_older_format PROPERTIES ENABLE_EXPORTS ON)
    hobel_test(review_left_overs SOURCES unit/review_left_overs.cpp unit/doc_samples.h
        DEPENDS hobel_doc hobel_io hobel_proto hobel_hobel)
    set_target_properties(review_left_overs PROPERTIES ENABLE_EXPORTS ON)
endif()
# Kills hosts at random moments. HOBEL_KILLING_PROJECTS makes it longer.
hobel_test(killing_recovery
    SOURCES unit/killing_recovery.cpp support/peer.h support/project_model.h
    DEPENDS hobel_io hobel_proto)
target_compile_definitions(killing_recovery PRIVATE HOBEL_SLOW_HOST="$<TARGET_FILE:slow_host>")
add_dependencies(killing_recovery slow_host)
# Kills itself at a given write, which needs functions in front of those of the C library.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(dying_host support/slow_host.cpp support/dying_calls.cpp)
    set_target_properties(dying_host PROPERTIES ENABLE_EXPORTS ON)
    target_include_directories(dying_host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(dying_host PRIVATE hobel_hobel hobel_flags)
    target_compile_definitions(killing_recovery
        PRIVATE HOBEL_DYING_HOST="$<TARGET_FILE:dying_host>")
    add_dependencies(killing_recovery dying_host)
endif()

# Reviewer's checks for fillets at corners with a cubic, against a disc rolled by sampling.
add_executable(review_round_curves unit/review_round_curves.cpp)
target_link_libraries(review_round_curves PRIVATE hobel_flags hobel_geom)
add_test(NAME review_round_curves COMMAND review_round_curves)
# Reviewer's checks for corners at a curve with a short handle, and for tight openings.
add_executable(review_round_handles unit/review_round_handles.cpp)
target_link_libraries(review_round_handles PRIVATE hobel_flags hobel_geom)
add_test(NAME review_round_handles COMMAND review_round_handles)
# Reviewer's checks for the side of a corner at a curve, for outlines whose side is known.
add_executable(review_round_sides unit/review_round_sides.cpp)
target_link_libraries(review_round_sides PRIVATE hobel_flags hobel_geom)
add_test(NAME review_round_sides COMMAND review_round_sides)
# Reviewer's checks for tips whose directions at the corner say little.
add_executable(review_corner_tips unit/review_corner_tips.cpp)
target_link_libraries(review_corner_tips PRIVATE hobel_flags hobel_geom)
add_test(NAME review_corner_tips COMMAND review_corner_tips)

# Checks of earlier reviewers, small programs that return 0 if all is well. TIMEOUT as in hobel_test().
# All need less than a second but review_corners (13 s, 9 of them to measure 48 reliefs at corners
# without the code under test), review_winding (5 s, every cell of 64 crossing drawings) and
# review_letters (5 s, a row of 4096 letters made one region).
foreach(check IN ITEMS carriers corners double_visits intersection_fixtures regions signs turns winding)
  add_executable(review_${check} unit/review_${check}.cpp)
  target_include_directories(review_${check} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(review_${check} PRIVATE hobel_flags hobel_geom)
  list(APPEND review_checks review_${check})
endforeach()
target_sources(review_corners PRIVATE oracle/oracle.cpp)
# Full of command names and arguments, so with plain string literals.
foreach(check IN ITEMS draw groups import_matrix live queries recovery structure text_placement)
  add_executable(review_${check} unit/review_${check}.cpp)
  target_link_libraries(review_${check} PRIVATE hobel_flags hobel_doc)
  target_compile_options(review_${check} PRIVATE -UQT_NO_CAST_FROM_ASCII)
  list(APPEND review_checks review_${check})
endforeach()
foreach(check IN ITEMS letters text)
  add_executable(review_${check} unit/review_${check}.cpp)
  target_link_libraries(review_${check} PRIVATE hobel_flags hobel_text)
  list(APPEND review_checks review_${check})
endforeach()
math(EXPR review_limit "120 * ${HOBEL_TEST_TIME}")
if(HOBEL_SANITIZE)
  math(EXPR review_limit "3 * ${review_limit}")
endif()
foreach(check IN LISTS review_checks)
  add_test(NAME ${check} COMMAND ${check})
endforeach()
set_tests_properties(${review_checks} PROPERTIES TIMEOUT ${review_limit})
if(NOT WIN32) # there it would find no fonts
  set_tests_properties(review_letters review_text PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

# A file that is in no test checks nothing, and nobody notices. Some are only built where there are
# signals, so this is only looked at there.
if(UNIX)
  get_property(targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
  set(tested)
  get_property(tests DIRECTORY PROPERTY TESTS)
  foreach(target IN LISTS targets)
    # In both languages a test has the name of its program and an ending.
    if(tests MATCHES "(^|;)${target}(\\.|;|$)")
      get_target_property(sources ${target} SOURCES)
      list(APPEND tested ${sources})
    endif()
  endforeach()
  file(GLOB files RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} CONFIGURE_DEPENDS unit/*.cpp)
  # Compares two versions of a class and needs both, see there.
  list(REMOVE_ITEM files unit/review_converter.cpp ${tested})
  if(files)
    message(FATAL_ERROR "In no test of tests/CMakeLists.txt: ${files}")
  endif()
endif()
