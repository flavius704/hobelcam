// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"
#include "doc/document.h"
#include "doc/imported.h"
#include "geom/contour.h"

#include <functional>
#include <optional>
#include <vector>

namespace hobel::doc {

// Each adds a group of commands (HANDOFF section 8). Refused if one of them does not
// pass declarationProblems() or its name is taken.

// project.info, history, undo, redo and batch; sheet.* and layer.*.
Result<bool> addStructureCommands(Registry& registry);
// project.open, new, save, save-as and close, which only a host can run.
Result<bool> addFileCommands(Registry& registry);
// What project.new makes: one sheet with one layer. `size` is newProjectSize().
Project newProject(QString name, Size size);
Size newProjectSize(const Arguments& arguments);
// draw.* except draw.text, which needs fonts and comes from addTextCommands().
Result<bool> addDrawCommands(Registry& registry);
// query.*, the reads that take a selector, and project.check.
Result<bool> addQueryCommands(Registry& registry);
// selection.*: what is selected in the window. Refused with no_gui without one.
Result<bool> addSelectionCommands(Registry& registry);
// transform.*: move, rotate, scale, mirror, skew, array, align, distribute.
Result<bool> addTransformCommands(Registry& registry);
// arrange.*: copy, delete, group, ungroup, convert-to-path.
Result<bool> addArrangeCommands(Registry& registry);
// boolean.*, path.offset and corner.*: what makes new outlines from old ones.
Result<bool> addShapeCommands(Registry& registry);

// Makes the contours of a text from its parameters, ignoring x and y: the first
// baseline lies on y = 0, align puts each line by x = 0, y points up, and every next line
// is lineSpacing * em lower. docs/hbl-format.md, "Text", has the exact meaning.
// The contours must not overlap or cross, each with the inside on its left. Refusals,
// such as a missing font or letter, reach the caller unchanged.
// Fonts need QtGui, which src/doc does not use, so the program passes this in.
using TextOutliner = std::function<Result<std::vector<geom::Contour>>(const TextShape&)>;

// draw.text, which makes its outlines with this.
Result<bool> addTextCommands(Registry& registry, TextOutliner outliner);

struct ImportRequest {
    QString file; // an absolute path
    // Counts before what the file says about its units.
    std::optional<double> millimetresPerUnit;
};
// Reads a drawing, and stops with cancelled() soon after context.goesOn() says so. Refusals
// reach the caller unchanged. src/doc does not know files, so the program passes this in.
using DrawingReader =
    std::function<Result<ImportedDrawing>(const CommandContext& context, const ImportRequest&)>;
// project.import, which reads files with this.
Result<bool> addImportCommand(Registry& registry, DrawingReader reader);

struct ExportRequest {
    QString file;   // an absolute path
    QString format; // "svg" or "dxf"
    bool mayOverwrite = false;
};
// Writes a sheet and gives back what the file holds in another way. It stops with cancelled()
// like a reader, and then or if refused has left the file as it was.
using DrawingWriter = std::function<Result<std::vector<ImportNote>>(
    const CommandContext& context, const Sheet& sheet, const ExportRequest&)>;
// project.export, which writes files with this.
Result<bool> addExportCommand(Registry& registry, DrawingWriter writer);

// All of these, which are the commands of the program.
Result<bool> addProgramCommands(Registry& registry, TextOutliner outliner, DrawingReader reader,
                                DrawingWriter writer);

} // namespace hobel::doc
