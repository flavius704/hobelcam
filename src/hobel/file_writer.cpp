// SPDX-License-Identifier: EUPL-1.2
#include "hobel/file_writer.h"

#include "doc/session.h"
#include "hobel/file_error.h"
#include "io/dxf_write.h"
#include "io/staged_file.h"
#include "io/svg_write.h"

#include <QDir>
#include <QFileInfo>

#include <optional>
#include <utility>

namespace hobel::host {
namespace {

using doc::Error;

Error aboutFile(const char* code, const QString& message, const QString& hint = {}) {
    return {QString::fromLatin1(code), message, hint, QStringLiteral("file")};
}

// Why the file must stay as it is, if it must.
std::optional<Error> checkDestination(const doc::ExportRequest& request) {
    const QFileInfo there(request.file);
    // A link is not followed, since the caller cannot see what it would replace.
    if (there.isDir() || there.isSymLink() || (there.exists() && !there.isFile()))
        return aboutFile(
            "not_a_file",
            QStringLiteral("\"%1\" is a folder, a link or a device.").arg(request.file),
            QStringLiteral("Choose another name."));
    if (there.exists() && !request.mayOverwrite)
        return aboutFile(
            "already_exists", QStringLiteral("\"%1\" already exists.").arg(request.file),
            QStringLiteral("Choose another name, or pass overwrite if it may be replaced."));
    return std::nullopt;
}

} // namespace

doc::Result<std::vector<doc::ImportNote>> writeDrawing(const doc::CommandContext& context,
                                                       const doc::Sheet& sheet,
                                                       const doc::ExportRequest& request) {
    // The host has a directory of its own, which the caller does not know.
    if (!QDir::isAbsolutePath(request.file))
        return aboutFile("invalid_format", QStringLiteral("The path must be absolute."));
    // Somebody may have that project open, and would lose it.
    if (request.file.endsWith(u".hbl", Qt::CaseInsensitive))
        return aboutFile("not_allowed", QStringLiteral("Files called .hbl are projects."),
                         QStringLiteral("Choose another name, or use project.save-as."));
    if (auto error = checkDestination(request))
        return std::move(*error);
    if (!context.goesOn(std::nullopt, QStringLiteral("Writing the drawing")))
        return doc::CommandContext::cancelled();
    io::Exported made = request.format == u"svg" ? io::writeSvg(sheet) : io::writeDxf(sheet);

    bool isCancelled = false;
    const auto stops = [&] {
        isCancelled =
            isCancelled || !context.goesOn(std::nullopt, QStringLiteral("Writing the file"));
        return isCancelled;
    };
    if (stops())
        return doc::CommandContext::cancelled();
    io::StagedFile staged(request.file);
    if (const auto failed = staged.writeBytes(made.bytes, stops)) {
        if (isCancelled)
            return doc::CommandContext::cancelled();
        Error error = asError(*failed);
        error.argument = QStringLiteral("file");
        return error;
    }
    // Writing takes time, and another program can have made that file meanwhile.
    if (auto error = checkDestination(request))
        return std::move(*error);
    if (const auto failed = staged.replace()) {
        Error error = asError(*failed);
        error.argument = QStringLiteral("file");
        return error;
    }
    return std::move(made.notes);
}

} // namespace hobel::host
