// SPDX-License-Identifier: EUPL-1.2
#include "hobel/converter.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>

#include <algorithm>

#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/resource.h>
#include <unistd.h>
#endif
#ifdef Q_OS_LINUX
#include <sys/prctl.h>
#endif

namespace hobel::host {
namespace {

using doc::Error;
using doc::Result;

// How long a cancelled command goes on at most.
constexpr int kWaitMs = 50;
constexpr qsizetype kLongestReason = 300;

QStringList givenFolders() {
    QStringList folders =
        qEnvironmentVariable("HOBEL_CONVERTERS").split(QDir::listSeparator(), Qt::SkipEmptyParts);
    // The host has a directory of its own, which nobody means.
    folders.removeIf([](const QString& folder) { return !QDir::isAbsolutePath(folder); });
    return folders;
}

// Programs with a window do not get the PATH of the terminal on macOS.
QStringList usualFolders([[maybe_unused]] const Converter& converter) {
#if defined(Q_OS_WIN)
    QStringList folders;
    for (const char* variable : {"ProgramW6432", "ProgramFiles", "ProgramFiles(x86)"}) {
        const QString programs = qEnvironmentVariable(variable);
        if (programs.isEmpty() || converter.windowsFolder.isEmpty())
            continue;
        const QDir all(programs + u'/' + converter.windowsFolder);
        // One for each version, and the newest one first.
        for (const QFileInfo& one :
             all.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time))
            folders << one.filePath() + u'/' + converter.inside;
    }
    return folders;
#elif defined(Q_OS_MACOS)
    return {QStringLiteral("/opt/homebrew/bin"), QStringLiteral("/usr/local/bin"),
            QStringLiteral("/opt/local/bin"),
            QStringLiteral("/Applications/Inkscape.app/Contents/MacOS")};
#else
    return {QStringLiteral("/usr/local/bin"), QStringLiteral("/usr/bin")};
#endif
}

QProcessEnvironment environmentFor(const ConverterRun& run) {
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    // Ghostscript would take more options from here, also such that let a file do more.
    environment.remove(QStringLiteral("GS_OPTIONS"));
    environment.remove(QStringLiteral("GS_DEVICE"));
    // What it leaves behind goes away with the folder.
    for (const char* name : {"TMPDIR", "TEMP", "TMP"})
        environment.insert(QString::fromLatin1(name), QDir::toNativeSeparators(run.folder));
    environment.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    // Inkscape would take the settings of the user, and write there too.
    environment.insert(QStringLiteral("INKSCAPE_PROFILE_DIR"),
                       QDir::toNativeSeparators(run.folder));
    return environment;
}

#ifdef Q_OS_UNIX
void allowAtMost(decltype(RLIMIT_CPU) what, qint64 most) {
    rlimit limit{};
    if (::getrlimit(what, &limit) != 0)
        return;
    // Somebody may have set less already.
    limit.rlim_cur = std::min(limit.rlim_max, rlim_t(most));
    limit.rlim_max = limit.rlim_cur;
    (void)::setrlimit(what, &limit);
}
#endif

// The limits also hold if this process is killed and nobody waits for the converter any more.
void limit([[maybe_unused]] QProcess& process, [[maybe_unused]] const ConverterLimits& limits) {
#ifdef Q_OS_UNIX
    process.setChildProcessModifier([limits] {
        // A group of its own, so that what it starts can be ended together with it.
        (void)::setpgid(0, 0);
#ifdef Q_OS_LINUX
        // Ctrl+C in a terminal ends this process but, for the reason above, not the converter.
        (void)::prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
        allowAtMost(RLIMIT_CPU, limits.milliseconds / 1000 + 1);
        allowAtMost(RLIMIT_FSIZE, limits.mostWritten);
        allowAtMost(RLIMIT_AS, limits.mostMemory);
        allowAtMost(RLIMIT_CORE, 0);
    });
#endif
}

// The line that says what was wrong, if there is one, or else the first.
QString reasonFrom(const QByteArray& printed) {
    QString first;
    for (const QByteArray& bytes : printed.split('\n')) {
        const QString line = QString::fromUtf8(bytes).simplified();
        if (line.contains(u"error", Qt::CaseInsensitive))
            return line.left(kLongestReason);
        if (first.isEmpty())
            first = line;
    }
    return first.left(kLongestReason);
}

Error cannotWrite(const QString& why) {
    return {QStringLiteral("cannot_write"),
            QStringLiteral("A temporary file cannot be written: %1").arg(why),
            {},
            {},
            {}};
}

} // namespace

Error converterFailed(const Converter& converter, const QString& why) {
    return {QStringLiteral("converter_failed"),
            QStringLiteral("%1 could not convert the file: %2").arg(converter.name, why),
            {},
            QStringLiteral("file")};
}

Result<QString> findConverter(const Converter& converter) {
    const auto lookIn = [&](const QStringList& folders) {
        for (const QString& program : converter.programs)
            if (const QString path = QStandardPaths::findExecutable(program, folders);
                !path.isEmpty())
                return path;
        return QString();
    };
    // Without folders it would look on the PATH, but that comes second.
    const QStringList given = givenFolders();
    QString path = given.isEmpty() ? QString() : lookIn(given);
    if (path.isEmpty())
        path = lookIn({});
    if (path.isEmpty())
        path = lookIn(usualFolders(converter));
    if (!path.isEmpty())
        return path;
    return missingConverter(converter);
}

Error missingConverter(const Converter& converter) {
    Error error{
        QStringLiteral("missing_converter"),
        QStringLiteral("This kind of file needs %1, which was not found.").arg(converter.name),
        QStringLiteral("%1 If it is installed, put its folder into HOBEL_CONVERTERS.")
            .arg(converter.howToInstall),
        QStringLiteral("file")};
    error.data = {{QStringLiteral("programs"), QJsonArray::fromStringList(converter.programs)}};
    return error;
}

Result<QByteArray> runConverter(const doc::CommandContext& context, const Converter& converter,
                                const ConverterRun& run) {
    const QString doing = QStringLiteral("Converting the file with %1").arg(converter.name);
    if (!context.goesOn(std::nullopt, doing))
        return doc::CommandContext::cancelled();
    QProcess process;
    process.setWorkingDirectory(run.folder);
    process.setProcessEnvironment(environmentFor(run));
    process.setStandardInputFile(QProcess::nullDevice());
    if (run.resultTo.isEmpty()) {
        process.setProcessChannelMode(QProcess::MergedChannels);
    } else {
        process.setStandardOutputFile(run.folder + u'/' + run.resultTo);
        process.setReadChannel(QProcess::StandardError);
    }
    limit(process, run.limits);
    process.start(run.program, run.arguments, QIODevice::ReadOnly);

    const auto stop = [&] {
#ifdef Q_OS_UNIX
        // Its number is not given to anybody else before waitForFinished().
        if (process.state() == QProcess::Running)
            (void)::kill(-pid_t(process.processId()), SIGKILL);
#endif
        process.kill();
        process.waitForFinished(-1);
    };
    QElapsedTimer clock;
    clock.start();
    QByteArray printed;
    while (process.state() != QProcess::NotRunning) {
        // Until the next look at the clock, but no longer than until it says something: in that
        // time a fast one can say more than fits in memory.
        const QDeadlineTimer look(kWaitMs);
        do {
            (void)process.waitForReadyRead(int(look.remainingTime()));
            printed += process.readAll();
        } while (process.state() != QProcess::NotRunning && !look.hasExpired() &&
                 printed.size() <= run.limits.mostPrinted);
        if (printed.size() > run.limits.mostPrinted) {
            stop();
            return converterFailed(converter, QStringLiteral("it had too much to say."));
        }
        if (process.state() == QProcess::NotRunning)
            break;
        if (!context.goesOn(std::nullopt, doing)) {
            stop();
            return doc::CommandContext::cancelled();
        }
        if (clock.elapsed() > run.limits.milliseconds) {
            stop();
            return converterFailed(converter, QStringLiteral("it took longer than %1 seconds.")
                                                  .arg(run.limits.milliseconds / 1000));
        }
    }
    if (process.error() == QProcess::FailedToStart)
        return converterFailed(converter, process.errorString());
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        const QString reason = reasonFrom(printed);
        return converterFailed(converter, !reason.isEmpty() ? reason
                                          : process.exitStatus() != QProcess::NormalExit
                                              ? QStringLiteral("it ended too early.")
                                              : QStringLiteral("it gave no reason."));
    }
    return printed;
}

std::optional<Error> ConverterFolder::put(const QString& name, QByteArrayView bytes) const {
    if (!m_folder.isValid())
        return cannotWrite(m_folder.errorString());
    QFile file(m_folder.filePath(name));
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(bytes.data(), bytes.size()) != bytes.size() || !file.flush())
        return cannotWrite(file.errorString());
    return std::nullopt;
}

Result<QByteArray> ConverterFolder::take(const Converter& converter, const QString& name,
                                         qint64 mostBytes) const {
    QFile file(m_folder.filePath(name));
    if (!file.open(QIODevice::ReadOnly))
        return converterFailed(converter, QStringLiteral("it made no file."));
    if (file.size() > mostBytes)
        return converterFailed(converter, QStringLiteral("what it made is too large."));
    QByteArray bytes = file.readAll();
    if (file.error() != QFileDevice::NoError)
        return converterFailed(converter, file.errorString());
    file.close();
    if (!file.remove())
        return cannotWrite(file.errorString());
    return bytes;
}

} // namespace hobel::host
