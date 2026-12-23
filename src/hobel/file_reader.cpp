// SPDX-License-Identifier: EUPL-1.2
#include "hobel/file_reader.h"

#include "doc/session.h"
#include "hobel/file_error.h"
#include "io/dxf_read.h"
#include "io/svg_read.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>
#include <utility>

namespace hobel::host {
namespace {

using doc::Error;
using doc::Result;

constexpr qint64 kBlock = qint64(4) << 20;

Error aboutFile(const char* code, const QString& message, const QString& hint = {}) {
    return {QString::fromLatin1(code), message, hint, QStringLiteral("file")};
}

Error cannotRead(const QString& why) {
    return aboutFile("cannot_read", QStringLiteral("The file cannot be read: %1").arg(why));
}

Error tooLarge(qint64 measured, qint64 allowed) {
    Error error = aboutFile("limit", QStringLiteral("The file is too large."));
    error.data = {{QStringLiteral("measured"), measured}, {QStringLiteral("allowed"), allowed}};
    return error;
}

Result<QByteArray> contentOf(const doc::CommandContext& context, const QString& path,
                             qint64 allowed) {
    // The host has a directory of its own, which the caller does not know.
    if (!QDir::isAbsolutePath(path))
        return aboutFile("invalid_format", QStringLiteral("The path must be absolute."));
    const QFileInfo info(path);
    if (!info.exists())
        return aboutFile("not_found", QStringLiteral("\"%1\" does not exist.").arg(path));
    if (info.isDir())
        return aboutFile("not_a_file", QStringLiteral("\"%1\" is a folder.").arg(path));
    // Opening a pipe would wait for somebody to write into it.
    if (!info.isFile())
        return aboutFile("not_a_file", QStringLiteral("\"%1\" is not a file.").arg(path));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return cannotRead(file.errorString());
    if (file.size() > allowed)
        return tooLarge(file.size(), allowed);
    QByteArray bytes;
    bytes.reserve(file.size());
    while (!file.atEnd()) {
        if (!context.goesOn(std::nullopt, QStringLiteral("Reading the file")))
            return doc::CommandContext::cancelled();
        bytes += file.read(kBlock);
        if (file.error() != QFileDevice::NoError)
            return cannotRead(file.errorString());
        // It may still be growing.
        if (bytes.size() > allowed)
            return tooLarge(bytes.size(), allowed);
    }
    return bytes;
}

// SVG is XML, compressed or not and in any of its encodings. No DXF file starts like that.
bool looksLikeSvg(QByteArrayView bytes) {
    for (const QByteArrayView start :
         {QByteArrayView("\x1f\x8b"), QByteArrayView("\xff\xfe"), QByteArrayView("\xfe\xff"),
          QByteArrayView("<\0", 2), QByteArrayView("\0<", 2)})
        if (bytes.startsWith(start))
            return true;
    if (bytes.startsWith("\xef\xbb\xbf"))
        bytes = bytes.sliced(3);
    const auto* const first = std::ranges::find_if_not(
        bytes, [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; });
    return first != bytes.end() && *first == '<';
}

// Layer "0" is in every DXF file, whether anybody uses it or not.
void dropUnusedZero(io::Imported& drawing) {
    std::erase_if(drawing.layers, [](const doc::ImportedLayer& layer) {
        return layer.name == u"0" && layer.objects.empty();
    });
}

Error refused(const io::Imported& drawing) {
    Error error = asError(*drawing.error);
    error.argument = QStringLiteral("file");
    if (error.code == u"unknown_units") {
        error.argument = QStringLiteral("units");
        error.hint = QStringLiteral("Pass units, for example mm.");
        const geom::Bounds& bounds = drawing.bounds;
        if (!bounds.empty()) {
            error.data.insert(QStringLiteral("min"), QJsonArray{bounds.min.x, bounds.min.y});
            error.data.insert(QStringLiteral("max"), QJsonArray{bounds.max.x, bounds.max.y});
        }
    }
    return error;
}

} // namespace

Result<doc::ImportedDrawing> readDrawing(const doc::CommandContext& context,
                                         const doc::ImportRequest& request) {
    io::DxfOptions dxf;
    io::SvgOptions svg;
    dxf.millimetresPerUnit = svg.millimetresPerUnit = request.millimetresPerUnit;
    const auto bytes = contentOf(context, request.file, std::max(dxf.mostBytes, svg.mostBytes));
    if (!bytes)
        return bytes.error();
    if (!context.goesOn(std::nullopt, QStringLiteral("Reading the drawing")))
        return doc::CommandContext::cancelled();
    const bool isSvg = looksLikeSvg(bytes.value());
    io::Imported drawing =
        isSvg ? io::readSvg(bytes.value(), svg) : io::readDxf(bytes.value(), dxf);
    if (!drawing.error) {
        if (!isSvg)
            dropUnusedZero(drawing);
        return doc::ImportedDrawing(std::move(drawing));
    }
    // The reader of DXF got everything that is not SVG. A DWG file has its own message.
    if (drawing.error->code == u"not_dxf" && !bytes.value().startsWith("AC10"))
        return aboutFile("unknown_format",
                         QStringLiteral("This is neither an SVG nor a DXF file."));
    return refused(drawing);
}

} // namespace hobel::host
