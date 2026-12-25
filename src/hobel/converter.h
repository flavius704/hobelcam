// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/session.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <optional>

// Programs that make a file we can read of one we cannot (HANDOFF section 9). They are never
// part of HobelCAM: each is a process of its own, started without a shell.
namespace hobel::host {

struct Converter {
    QString name;         // as people know it
    QStringList programs; // names of the file without .exe, the best one first
    // Under the folder for programs on Windows, where installers do not add to the PATH. The
    // programs are in `inside` of each folder in it.
    QString windowsFolder;
    QString inside;
    QString howToInstall;
};

// The path of the program: from the folders in HOBEL_CONVERTERS, then the PATH, then where
// each system usually has programs. Refused with missing_converter, which has the names in
// `programs`.
doc::Result<QString> findConverter(const Converter& converter);

// The same refusal, for when what was found is not it.
doc::Error missingConverter(const Converter& converter);

struct ConverterLimits {
    qint64 milliseconds = 300'000;
    qint64 mostWritten = qint64(1) << 30; // bytes of one file
    qint64 mostPrinted = qint64(8) << 20; // bytes
    qint64 mostMemory = qint64(4) << 30;  // bytes. Not on Windows
};

struct ConverterRun {
    QString program; // from findConverter()
    QStringList arguments;
    QString folder; // where it works and keeps its temporary files
    ConverterLimits limits;
    // A file in the folder for what it prints as its result, if it does not write one itself.
    // Only what it says besides that is then returned.
    QString resultTo = {};
};

// What it printed, once it has ended well. Asks context.goesOn() all the time, and has ended the
// program before it returns, on Unix with all that it started if it was stopped. Refused with
// cancelled, or with converter_failed and what the program said.
doc::Result<QByteArray> runConverter(const doc::CommandContext& context, const Converter& converter,
                                     const ConverterRun& run);

// For what a converter made but we cannot use.
doc::Error converterFailed(const Converter& converter, const QString& why);

// Where a converter works, gone together with all that is in it. The names in it are ours, so
// nothing in them can mean something to the converter.
class ConverterFolder {
public:
    QString path() const { return m_folder.path(); }
    // Refused with cannot_write.
    std::optional<doc::Error> put(const QString& name, QByteArrayView bytes) const;
    // What the converter wrote, which is then removed. Refused with converter_failed if it wrote
    // nothing or more than `mostBytes`.
    doc::Result<QByteArray> take(const Converter& converter, const QString& name,
                                 qint64 mostBytes) const;

private:
    QTemporaryDir m_folder;
};

} // namespace hobel::host
