# SPDX-License-Identifier: EUPL-1.2
hobel_module(hobel SOURCES connection.cpp connection.h engine.cpp engine.h hbl_store.cpp hbl_store.h host.cpp host.h journal.cpp journal.h
    job.cpp job.h run_host.cpp run_host.h
    DEPENDS Qt6::Core Qt6::Network hobel_doc hobel_io hobel_proto)
set_target_properties(hobel_hobel PROPERTIES AUTOMOC ON)
