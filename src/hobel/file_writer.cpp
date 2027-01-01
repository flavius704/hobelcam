// SPDX-License-Identifier: EUPL-1.2
#include "hobel/file_writer.h"

#include "doc/session.h"
#include "doc/system_path.h"
#include "hobel/file_error.h"
#include "io/dxf_write.h"
#include "io/hbl_write.h"
#include "io/staged_file.h"
#include "io/svg_read.h"
#include "io/svg_write.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>
#include <optional>
#include <utility>

namespace hobel::host {
namespace {

using doc::Error;

Error aboutFile(const char* code, const QString& message, const QString& hint = {}) {
    return {QString::fromLatin1(code), message, hint, QStringLiteral("file")};
}

// Why the file must stay as it is, if it must.
std::optional<Error> checkDestination(const doc::FileRequest& request) {
    // The host has a directory of its own, which the caller does not know.
    if (!doc::isWholePath(request.file))
        return aboutFile("invalid_format", QStringLiteral("The path must be absolute."));
    // Somebody may have that project open, and would lose it.
    if (request.file.endsWith(u".hbl", Qt::CaseInsensitive))
        return aboutFile("not_allowed", QStringLiteral("Files called .hbl are projects."),
                         QStringLiteral("Choose another name, or use project.save-as."));
    const auto isNoFile = [&] {
        return aboutFile(
            "not_a_file",
            QStringLiteral("\"%1\" is a folder, a link or a device.").arg(request.file),
            QStringLiteral("Choose another name."));
    };
#ifdef Q_OS_WIN
    // Separators alone are an absolute path without a name. The system says of "//" that nothing is
    // there.
    if (QFileInfo(request.file).isRoot() ||
        QDir::fromNativeSeparators(request.file).count(u'/') == request.file.size())
        return isNoFile();
    if (!doc::namesOneFile(request.file))
        return aboutFile("invalid_path",
                         QStringLiteral("Windows takes \"%1\" for another file.").arg(request.file),
                         QStringLiteral("Choose a name without a dot or blank at its end, that "
                                        "contains none of <>:\"|?* and is not a device like NUL."));
#endif
    const QFileInfo there(request.file);
    // A link is not followed, since the caller cannot see what it would replace.
    if (there.isDir() || there.isSymLink() || (there.exists() && !there.isFile()))
        return isNoFile();
    if (there.exists() && !request.mayOverwrite)
        return aboutFile(
            "already_exists", QStringLiteral("\"%1\" already exists.").arg(request.file),
            QStringLiteral("Choose another name, or pass overwrite if it may be replaced."));
    return std::nullopt;
}

} // namespace

doc::Result<bool> writeWholeFile(const doc::CommandContext& context, const QByteArray& bytes,
                                 const doc::FileRequest& request) {
    if (auto error = checkDestination(request))
        return std::move(*error);
    bool isCancelled = false;
    const auto stops = [&] {
        isCancelled =
            isCancelled || !context.goesOn(std::nullopt, QStringLiteral("Writing the file"));
        return isCancelled;
    };
    if (stops())
        return doc::CommandContext::cancelled();
    io::StagedFile staged(request.file);
    if (const auto failed = staged.writeBytes(bytes, stops)) {
        if (isCancelled)
            return doc::CommandContext::cancelled();
        Error error = asError(*failed);
        error.argument = QStringLiteral("file");
        return error;
    }
    // Writing takes time, and another program can have made that file meanwhile.
    if (auto error = checkDestination(request))
        return std::move(*error);
    std::optional<Error> changed;
    const auto mayStill = [&] {
        changed = checkDestination(request);
        return !changed;
    };
    if (const auto failed = staged.replace(mayStill)) {
        if (changed)
            return std::move(*changed);
        Error error = asError(*failed);
        error.argument = QStringLiteral("file");
        return error;
    }
    return true;
}

doc::Result<std::vector<doc::ImportNote>> writeDrawing(const doc::CommandContext& context,
                                                       const doc::Sheet& sheet,
                                                       const doc::ExportRequest& request) {
    const doc::FileRequest to{request.file, request.mayOverwrite};
    // Before the work, too.
    if (auto error = checkDestination(to))
        return std::move(*error);
    if (!context.goesOn(std::nullopt, QStringLiteral("Writing the drawing")))
        return doc::CommandContext::cancelled();
    io::Exported made = request.format == u"svg" ? io::writeSvg(sheet) : io::writeDxf(sheet);
    if (const auto written = writeWholeFile(context, made.bytes, to); !written)
        return written.error();
    return std::move(made.notes);
}

doc::Result<QByteArray> writeClip(const doc::Sheet& sheet) {
    io::ClipSvg made = io::clipSvg(sheet);
    if (made.error)
        return asError(*made.error);
    // What nothing could paste again must not be cut.
    if (const qint64 most = io::SvgOptions{}.mostBytes; made.bytes.size() > most)
        return doc::Error{QStringLiteral("limit"),
                          QStringLiteral("The SVG would have %1 MiB. Up to %2 MiB can be pasted.")
                              .arg((made.bytes.size() + (1 << 20) - 1) >> 20)
                              .arg(most >> 20),
                          QStringLiteral("Take fewer objects at a time."),
                          {}};
    return std::move(made.bytes);
}

} // namespace hobel::host
