# SPDX-License-Identifier: EUPL-1.2
hobel_module(hobel
    SOURCES
    command_line.cpp command_line.h connection.cpp connection.h converter.cpp converter.h cdr.cpp cdr.h dwg.cpp dwg.h engine.cpp engine.h file_error.cpp
    file_error.h file_reader.cpp file_reader.h file_writer.cpp file_writer.h ghostscript.cpp ghostscript.h hbl_store.cpp
    hbl_store.h host.cpp host.h host_call.cpp host_call.h job.cpp job.h journal.cpp journal.h
    run_host.cpp run_host.h typed_call.cpp typed_call.h unsaved.cpp unsaved.h
    DEPENDS Qt6::Core Qt6::Network hobel_doc hobel_io hobel_json hobel_proto)
if(HOBEL_MCP)
  target_sources(hobel_hobel PRIVATE
      mcp_message.cpp mcp_message.h mcp_project.cpp mcp_project.h mcp_roots.cpp mcp_roots.h
      mcp_server.cpp mcp_server.h mcp_tools.cpp mcp_tools.h run_mcp.cpp run_mcp.h)
  target_compile_definitions(hobel_hobel PUBLIC HOBEL_MCP)
  # moc does not notice that only the list of sources changed. With the folder of the other build it
  # would leave these out, or keep them, when the option is switched in the same build folder.
  set_target_properties(hobel_hobel PROPERTIES
      AUTOGEN_BUILD_DIR "${CMAKE_CURRENT_BINARY_DIR}/hobel_mcp_autogen")
endif()
target_compile_definitions(hobel_hobel PRIVATE HOBEL_VERSION="${PROJECT_VERSION}")
set_target_properties(hobel_hobel PROPERTIES AUTOMOC ON)

add_executable(hobel main.cpp)
target_link_libraries(hobel PRIVATE hobel_hobel hobel_render hobel_text hobel_program_flags)
target_compile_definitions(hobel PRIVATE HOBEL_VERSION="${PROJECT_VERSION}")
set_target_properties(hobel PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
if(NOT WIN32 AND NOT (APPLE AND HOBEL_QT6)) # there it goes into the bundle of the window
  include(GNUInstallDirs)
  install(TARGETS hobel RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
