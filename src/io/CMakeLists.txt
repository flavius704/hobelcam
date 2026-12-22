# SPDX-License-Identifier: EUPL-1.2
hobel_module(io SOURCES inflate.cpp inflate.h json.cpp json.h zip.cpp zip.h
    DEPENDS Qt6::Core hobel_geom hobel_json)
