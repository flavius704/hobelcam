# SPDX-License-Identifier: EUPL-1.2
hobel_module(shell SOURCES camera.cpp camera.h canvas.cpp canvas.h clipboard.cpp clipboard.h frame_maker.cpp frame_maker.h
    corner_picker.cpp corner_picker.h draw_panel.cpp draw_panel.h draw_tool.cpp draw_tool.h import_dialog.cpp import_dialog.h
    check_panel.cpp check_panel.h main_window.cpp main_window.h named_list.cpp named_list.h
    new_project_dialog.cpp new_project_dialog.h
    file_inbox.cpp file_inbox.h file_type.cpp file_type.h hand.h handles.cpp handles.h node_editor.cpp node_editor.h node_editors.cpp node_editors.h
    node_hand.cpp node_hand.h node_panel.cpp node_panel.h
    letter_maker.cpp letter_maker.h lettering_box.cpp lettering_box.h
    number_line.cpp number_line.h number_text.cpp number_text.h project_client.cpp project_client.h project_tab.cpp project_tab.h
    scissors.cpp scissors.h sheet_index.cpp sheet_index.h snap_mark.cpp snap_mark.h sheet_painter.cpp sheet_painter.h
    shape_numbers.cpp shape_numbers.h shape_panel.cpp shape_panel.h
    shape_typing.cpp shape_typing.h
    path_panel.cpp path_panel.h path_tools.cpp path_tools.h program_icon.cpp program_icon.h side_panel.cpp side_panel.h
    text_refusal.cpp text_refusal.h tool.h tool_icon.cpp tool_icon.h transform_panel.cpp transform_panel.h
    transformer.cpp transformer.h unsaved_dialog.cpp unsaved_dialog.h working_copy.cpp working_copy.h
    DEPENDS Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network hobel_geom hobel_doc hobel_proto hobel_text)
set_target_properties(hobel_shell PROPERTIES AUTOMOC ON)
set(icons "${PROJECT_SOURCE_DIR}/icons")
file(GLOB window_icons "${icons}/linux/hicolor/*/apps/hobelcam.png")
qt_add_resources(hobel_shell window_icons PREFIX /icons BASE "${icons}/linux/hicolor" FILES ${window_icons})

add_executable(hobelcam WIN32 main.cpp)
target_link_libraries(hobelcam PRIVATE hobel_shell hobel_program_flags)
target_compile_definitions(hobelcam PRIVATE HOBEL_VERSION="${PROJECT_VERSION}")
# The window looks for hobel next to itself.
set_target_properties(hobelcam PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
add_dependencies(hobelcam hobel)

if(WIN32)
  enable_language(RC)
  # Apart from the program, whose compiler options windres does not know.
  add_library(hobelcam_icons OBJECT desktop/hobelcam.rc)
  target_include_directories(hobelcam_icons PRIVATE "${icons}")
  set_source_files_properties(desktop/hobelcam.rc PROPERTIES
    OBJECT_DEPENDS "${icons}/hobelcam.ico;${icons}/hobelcam-project.ico")
  target_sources(hobelcam PRIVATE $<TARGET_OBJECTS:hobelcam_icons>)
elseif(APPLE)
  set(bundle_icons "${icons}/hobelcam.icns" "${icons}/hobelcam-project.icns")
  target_sources(hobelcam PRIVATE ${bundle_icons})
  set_source_files_properties(${bundle_icons} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
  set_target_properties(hobelcam PROPERTIES MACOSX_BUNDLE ON
    MACOSX_BUNDLE_GUI_IDENTIFIER io.github.flavius704.hobelcam
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/desktop/Info.plist.in")
  # The window looks for hobel next to itself, which is inside the bundle.
  set_target_properties(hobel PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin/hobelcam.app/Contents/MacOS")
else()
  include(GNUInstallDirs)
  install(TARGETS hobelcam RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
  install(DIRECTORY "${icons}/linux/hicolor" DESTINATION "${CMAKE_INSTALL_DATADIR}/icons")
  install(FILES desktop/hobelcam.desktop DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
  install(FILES desktop/hobelcam.xml DESTINATION "${CMAKE_INSTALL_DATADIR}/mime/packages")
endif()
