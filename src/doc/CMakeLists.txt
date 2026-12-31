# SPDX-License-Identifier: EUPL-1.2
hobel_module(doc
    SOURCES
    command.cpp command.h command_schema.cpp command_words.h commands.h commands_arrange.cpp commands_boolean.cpp commands_check.cpp
    commands_chop.cpp
    commands_common.cpp commands_common.h commands_corner.cpp commands_doubled.cpp commands_draw.cpp
    commands_export.cpp commands_file.cpp commands_import.cpp commands_layer.cpp
    commands_leftover.cpp commands_node.cpp
    commands_path.cpp commands_project.cpp commands_query.cpp commands_selection.cpp
    commands_shape.cpp commands_sheet.cpp
    commands_text.cpp commands_transform.cpp commands_view.cpp document.cpp document.h imported.h pasted.h commands_clipboard.cpp
    item_changes.cpp item_changes.h references.cpp references.h result.h selector.cpp selector.h
    session.cpp session.h system_path.h
    DEPENDS hobel_geom Qt6::Core)
