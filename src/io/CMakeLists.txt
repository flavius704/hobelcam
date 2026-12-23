# SPDX-License-Identifier: EUPL-1.2
hobel_module(io SOURCES hbl_format.cpp hbl_format.h hbl_read.cpp hbl_read.h hbl_write.cpp hbl_write.h inflate.cpp inflate.h json.cpp json.h staged_file.cpp staged_file.h xml.cpp xml.h zip.cpp zip.h
    DEPENDS Qt6::Core hobel_doc hobel_geom hobel_json)
