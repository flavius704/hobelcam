# SPDX-License-Identifier: EUPL-1.2
hobel_module(doc
    SOURCES command.cpp command.h document.cpp document.h result.h session.cpp session.h
    DEPENDS hobel_geom Qt6::Core)
