# SPDX-License-Identifier: EUPL-1.2
hobel_module(text SOURCES anchors.cpp anchors.h font_table.h glyf.cpp glyf.h outline.cpp outline.h
    DEPENDS hobel_geom hobel_doc Qt6::Gui)
