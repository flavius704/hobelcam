# SPDX-License-Identifier: EUPL-1.2
hobel_module(hobel SOURCES command_line.cpp command_line.h connection.cpp connection.h engine.cpp engine.h file_error.cpp file_error.h file_reader.cpp file_reader.h file_writer.cpp file_writer.h hbl_store.cpp hbl_store.h host.cpp host.h host_call.cpp host_call.h job.cpp job.h journal.cpp journal.h run_host.cpp run_host.h typed_call.cpp typed_call.h
    DEPENDS Qt6::Core Qt6::Network hobel_doc hobel_io hobel_json hobel_proto)
target_compile_definitions(hobel_hobel PRIVATE HOBEL_VERSION="${PROJECT_VERSION}")
set_target_properties(hobel_hobel PROPERTIES AUTOMOC ON)

add_executable(hobel main.cpp)
target_link_libraries(hobel PRIVATE hobel_hobel hobel_text hobel_flags)
target_compile_definitions(hobel PRIVATE HOBEL_VERSION="${PROJECT_VERSION}")
set_target_properties(hobel PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
