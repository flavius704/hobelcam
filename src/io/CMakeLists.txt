# SPDX-License-Identifier: EUPL-1.2
hobel_module(io SOURCES code_pages.cpp code_pages.h dxf_groups.cpp dxf_groups.h dxf_read.cpp dxf_read.h dxf_shapes.cpp dxf_shapes.h
    hbl_format.cpp hbl_format.h hbl_read.cpp hbl_read.h hbl_write.cpp hbl_write.h import_builder.cpp import_builder.h imported.h inflate.cpp inflate.h json.cpp json.h
    xml.cpp xml.h zip.cpp zip.h
    DEPENDS Qt6::Core hobel_doc hobel_geom hobel_json)
