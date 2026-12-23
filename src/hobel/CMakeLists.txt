# SPDX-License-Identifier: EUPL-1.2
hobel_module(hobel SOURCES connection.cpp connection.h engine.cpp engine.h hbl_store.cpp hbl_store.h host.cpp host.h journal.cpp journal.h
    job.cpp job.h run_host.cpp run_host.h
    DEPENDS Qt6::Core Qt6::Network hobel_doc hobel_io hobel_proto)
set_target_properties(hobel_hobel PROPERTIES AUTOMOC ON)

# Only a host so far. The command line comes with M1-41.
add_executable(hobel main.cpp)
target_link_libraries(hobel PRIVATE hobel_hobel hobel_flags)
target_compile_definitions(hobel PRIVATE HOBEL_VERSION="${PROJECT_VERSION}")
set_target_properties(hobel PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
