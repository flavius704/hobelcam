# SPDX-License-Identifier: EUPL-1.2
hobel_module(io
    SOURCES
    ai_read.cpp ai_read.h code_pages.cpp code_pages.h disk.cpp disk.h doc_bytes.cpp doc_bytes.h dxf_colours.cpp
    dxf_colours.h dxf_groups.cpp dxf_groups.h dxf_read.cpp dxf_read.h dxf_shapes.cpp dxf_shapes.h
    dxf_write.cpp dxf_write.h export_shapes.cpp export_shapes.h exported.h hbl_format.cpp
    hbl_format.h hbl_read.cpp hbl_read.h hbl_write.cpp hbl_write.h import_builder.cpp
    import_builder.h imported.h inflate.cpp inflate.h json.cpp json.h layer_sorter.cpp
    layer_sorter.h pdf_colour.cpp pdf_colour.h
    pdf_content.cpp pdf_content.h pdf_file.cpp pdf_file.h pdf_filters.cpp pdf_filters.h
    pdf_groups.cpp pdf_groups.h pdf_objects.cpp pdf_objects.h pdf_read.cpp pdf_read.h
    clip_svg.cpp clip_svg.h record_file.cpp record_file.h staged_file.cpp staged_file.h svg_path.cpp svg_path.h svg_read.cpp
    svg_read.h svg_style.cpp svg_style.h svg_tree.cpp svg_tree.h svg_values.cpp svg_values.h
    svg_write.cpp svg_write.h xml.cpp xml.h wmf_read.cpp wmf_read.h zip.cpp zip.h
    DEPENDS Qt6::Core hobel_doc hobel_geom hobel_json)
