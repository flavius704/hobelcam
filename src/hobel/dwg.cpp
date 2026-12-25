// SPDX-License-Identifier: EUPL-1.2
#include "hobel/dwg.h"

#include "io/dxf_read.h"

#include <QMap>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <utility>

namespace hobel::host {
namespace {

using doc::Error;
using doc::Result;

const char* const kIn = "in.dwg";
const char* const kOut = "out.dxf";

const Converter& libreDwg() {
    static const Converter converter{
        QStringLiteral("LibreDWG"),
        {QStringLiteral("dwg2dxf")},
        {},
        {},
#if defined(Q_OS_WIN)
        QStringLiteral("Unpack it from github.com/LibreDWG/libredwg/releases."),
#elif defined(Q_OS_MACOS)
        QStringLiteral("Install it with \"brew install libredwg\"."),
#else
        QStringLiteral("Install the package libredwg, on some systems libredwg-tools."),
#endif
    };
    return converter;
}

// libdxfrw has a dwg2dxf too, with other options.
Result<QString> findLibreDwg(const doc::CommandContext& context, const ConverterFolder& folder,
                             const ConverterLimits& limits) {
    auto program = findConverter(libreDwg());
    if (!program)
        return program;
    const auto help = runConverter(
        context, libreDwg(), {program.value(), {QStringLiteral("--help")}, folder.path(), limits});
    if (!help && help.error().code == u"cancelled")
        return help.error();
    if (help && help.value().contains("LibreDWG"))
        return program;
    Error error = missingConverter(libreDwg());
    error.message =
        QStringLiteral("DWG files need LibreDWG. \"%1\" is not its dwg2dxf.").arg(program.value());
    return error;
}

// It ends well whatever it leaves out, and says so only among much else. There is no list of
// these lines in its manual: tst_dwg has them as version 0.14 writes them.
std::vector<doc::ImportNote> notesFrom(const QByteArray& printed) {
    // It may name an object once for each time it looks at it, with the same number.
    static const QRegularExpression leftOut(QStringLiteral(
        "^Warning: (?:Unhandled|Unstable) Class entity \\d+ (\\S{1,80}) \\(0x[0-9a-f]+\\) "
        "(\\d+)/"));
    QMap<QString, QSet<QString>> objects;
    QString firstError;
    qint64 errors = 0;
    for (const QByteArray& bytes : printed.split('\n')) {
        const QString line = QString::fromUtf8(bytes).simplified();
        if (const auto match = leftOut.match(line); match.hasMatch()) {
            objects[match.captured(1)].insert(match.captured(2));
        } else if (line.startsWith(u"ERROR: ")) {
            // The first is about the small picture for file dialogs. The other comes with every
            // file of version 2007, also with sound ones.
            if (line.contains(u"Preview") || line == u"ERROR: Invalid num_pages 0, skip")
                continue;
            if (++errors == 1)
                firstError = line.sliced(7).left(200);
        }
    }
    std::vector<doc::ImportNote> notes;
    for (const auto& [kind, numbers] : objects.asKeyValueRange())
        notes.push_back(
            {QStringLiteral("not_converted"), kind, numbers.size(),
             (numbers.size() == 1
                  ? QStringLiteral(
                        "1 %1 object was left out, because LibreDWG does not convert it.")
                        .arg(kind)
                  : QStringLiteral(
                        "%2 %1 objects were left out, because LibreDWG does not convert them.")
                        .arg(kind)
                        .arg(numbers.size()))});
    if (errors > 0)
        notes.push_back({QStringLiteral("converter_errors"),
                         {},
                         errors,
                         QStringLiteral("LibreDWG could not read all of the file, so something may "
                                        "be missing or wrong. It said first: %1")
                             .arg(firstError)});
    return notes;
}

} // namespace

bool looksLikeDwg(QByteArrayView file) {
    // Such as AC1032 or AC2.10, and then a zero, which no text has.
    return file.size() > 6 && file.startsWith("AC") && file[2] >= '0' && file[2] <= '9' &&
           file[6] == '\0';
}

Result<ConvertedDwg> dxfFromDwg(const doc::CommandContext& context, QByteArrayView file,
                                const ConverterLimits& limits) {
    const ConverterFolder folder;
    const auto program = findLibreDwg(context, folder, limits);
    if (!program)
        return program.error();
    if (auto error = folder.put(QLatin1String(kIn), file))
        return std::move(*error);
    const auto printed = runConverter(
        context, libreDwg(),
        {program.value(),
         {QStringLiteral("-y"), QStringLiteral("-o"), QLatin1String(kOut), QLatin1String(kIn)},
         folder.path(),
         limits});
    if (!printed)
        return printed.error();
    auto dxf = folder.take(libreDwg(), QLatin1String(kOut),
                           std::min(limits.mostWritten, io::DxfOptions{}.mostBytes));
    if (!dxf)
        return dxf.error();
    return ConvertedDwg{std::move(dxf.value()), notesFrom(printed.value())};
}

} // namespace hobel::host
