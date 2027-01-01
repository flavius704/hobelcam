// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"
#include "doc/document.h"
#include "doc/imported.h"
#include "doc/pasted.h"
#include "geom/contour.h"

#include <functional>
#include <optional>
#include <vector>

namespace hobel::doc {

// Each adds a group of commands. Refused if one of them does not pass
// declarationProblems() or its name is taken.

// project.info, history, undo, redo and batch; sheet.* and layer.*.
Result<bool> addStructureCommands(Registry& registry);
// project.open, new, save, save-as and close, which only a host can run.
Result<bool> addFileCommands(Registry& registry);
// What project.new makes: one sheet with one layer. `size` is newProjectSize().
Project newProject(QString name, Size size);
Size newProjectSize(const Arguments& arguments);
// draw.* except draw.text and draw.curvetext, which need fonts and come from addTextCommands() and
// addCurveTextCommands().
Result<bool> addDrawCommands(Registry& registry);
// query.*, the reads that take a selector, and project.check.
Result<bool> addQueryCommands(Registry& registry);
// selection.*: what is selected in the window. Refused with no_gui without one.
Result<bool> addSelectionCommands(Registry& registry);
// transform.*: move, rotate, scale, mirror, skew, array, align, distribute.
Result<bool> addTransformCommands(Registry& registry);
// arrange.*: copy, delete, group, ungroup, convert-to-path.
Result<bool> addArrangeCommands(Registry& registry);
// boolean.*, path.*, corner.* and node.*, which make new outlines from old ones, and shape.* except
// shape.text and shape.curvetext, which change the numbers of a shape.
Result<bool> addShapeCommands(Registry& registry);

// Makes the contours of a text from its parameters, ignoring x and y: the first
// baseline lies on y = 0, align puts each line by x = 0, y points up, and every next line
// is lineSpacing * em lower. docs/hbl-format.md, "Text", has the exact meaning.
// The contours must not overlap or cross, each with the inside on its left. Refusals,
// such as a missing font or letter, reach the caller unchanged.
// Letters on top of each other can take minutes: it asks `goesOn` again and again, and once that
// returns false it stops, whatever it gives back then.
// Fonts need QtGui, which src/doc does not use, so the program passes this in.
using TextOutliner = std::function<Result<std::vector<geom::Contour>>(
    const TextShape&, const std::function<bool()>& goesOn)>;

// draw.text and shape.text, which make their outlines with this.
Result<bool> addTextCommands(Registry& registry, TextOutliner outliner);

// The same for a text along a curve, in the coordinates of its curve. docs/hbl-format.md, "Text
// along a curve", says where every letter stands and when the text does not fit.
using CurveTextOutliner = std::function<Result<std::vector<geom::Contour>>(
    const CurveTextShape&, const std::function<bool()>& goesOn)>;
// draw.curvetext and shape.curvetext.
Result<bool> addCurveTextCommands(Registry& registry, CurveTextOutliner outliner);

struct ImportRequest {
    QString file; // an absolute path
    // Counts before what the file says about its units.
    std::optional<double> millimetresPerUnit;
    // Readers refuse these two for files that have no pages or cannot be sorted by colour.
    std::optional<qint64> page;  // from 1. Without it the first
    bool layersByColour = false; // and not by the layers of the file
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

struct PictureRequest {
    geom::Bounds area;      // of the sheet, neither side zero
    int longSide = 1024;    // in pixels
    bool hasLabels = false; // the ids of top-level objects
    bool hasGrid = false;
    int mostMs = 30000; // refused with "limit" if drawing takes longer
};
struct SheetPicture {
    QByteArray png;
    int width = 0;
    int height = 0;
    geom::Bounds shown; // the places at the corners of the picture
    std::int64_t labelsLeftOut = 0;
};
// Draws a sheet, and stops with cancelled() like a reader. src/doc has no QtGui.
using SheetPainter = std::function<Result<SheetPicture>(const CommandContext& context,
                                                        const Sheet& sheet, const PictureRequest&)>;
struct FileRequest {
    QString file; // an absolute path
    bool mayOverwrite = false;
};
// Writes a whole file, with refusals like those of a DrawingWriter.
using FileWriter = std::function<Result<bool>(const CommandContext& context,
                                              const QByteArray& bytes, const FileRequest&)>;
// view.render, which works with these.
Result<bool> addViewCommands(Registry& registry, SheetPainter painter, FileWriter files);

// The SVG for the clipboard, see io::clipSvg().
using ClipWriter = std::function<Result<QByteArray>(const Sheet& sheet)>;
// What was copied: the text itself, or a file with it where the text is too large for a message.
struct ClipRequest {
    QByteArray svg;
    QString file; // an absolute path, or empty
};
using ClipReader = std::function<Result<Pasted>(const CommandContext& context, const ClipRequest&)>;
// What svg.copy, svg.cut and svg.paste work with.
struct ClipParts {
    ClipWriter write;
    ClipReader read;
    FileWriter files;
    TextOutliner outliner;
    CurveTextOutliner curveOutliner;
};
Result<bool> addClipboardCommands(Registry& registry, ClipParts parts);

// What the commands need of the program beyond src/doc.
struct ProgramParts {
    TextOutliner outliner;
    CurveTextOutliner curveOutliner;
    DrawingReader reader;
    DrawingWriter writer;
    SheetPainter painter;
    FileWriter files;
    ClipWriter clipWriter = {};
    ClipReader clipReader = {};
};
// All of these, which are the commands of the program.
Result<bool> addProgramCommands(Registry& registry, ProgramParts parts);

} // namespace hobel::doc
