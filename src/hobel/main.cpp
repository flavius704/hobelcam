// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "hobel/command_line.h"
#include "hobel/file_reader.h"
#include "hobel/file_writer.h"
#include "hobel/hbl_store.h"
#include "hobel/run_host.h"
#include "hobel/run_mcp.h"
#include "hobel/unsaved.h"
#include "proto/frame.h"
#include "render/picture.h"
#include "text/outline.h"

#include <QFile>
#include <QGuiApplication>

#include <algorithm>
#include <cstdio>
#include <memory>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#endif

namespace {

using namespace hobel;

doc::Result<QByteArray> readInput() {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly))
        return doc::Error{
            QStringLiteral("cannot_read"), QStringLiteral("The input cannot be read."), {}, {}};
    // A pipe gives less than it was asked for.
    QByteArray all;
    while (all.size() <= proto::kLargestMessage) {
        const QByteArray more = input.read(1 << 16);
        if (more.isEmpty())
            return all;
        all += more;
    }
    return doc::Error{QStringLiteral("limit"),
                      QStringLiteral("The input is larger than 8 MiB."),
                      QStringLiteral("Use several batches."),
                      {}};
}

// If one of them is closed, the next file or socket that is opened would take its place, and what
// is meant for the terminal would end there. What takes it here fails to read or to write.
void holdStandardStreams() {
#ifdef Q_OS_UNIX
    for (const int stream : {0, 1, 2})
        if (::fcntl(stream, F_GETFD) == -1)
            ::open("/dev/null", stream == 0 ? O_WRONLY : O_RDONLY);
#endif
}

// On Unix the name of a file can be bytes that are no text. Qt puts another sign in their place,
// and that would be the name of another file.
bool isText([[maybe_unused]] const char* argument) {
#ifdef Q_OS_UNIX
    return QString::fromLocal8Bit(argument).toLocal8Bit() == argument;
#else
    return true; // Qt asks Windows for the words, and these here are not used
#endif
}

bool write(std::FILE* stream, const QByteArray& bytes) {
    const auto size = std::size_t(bytes.size());
    return std::fwrite(bytes.constData(), 1, size, stream) == size && std::fflush(stream) == 0;
}

} // namespace

// `hobel host ...` is how the other parts of the program start a host, and `hobel mcp ...` serves
// an agent. `hobel unsaved` asks no host. All else is the command line.
int main(int argc, char** argv) {
    holdStandardStreams();
    // In a locale such as C, which scripts like to set, Qt takes UTF-8 instead, as it should, and
    // warns. That would come between our own lines on stderr.
    const QtMessageHandler usual =
        qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString&) {});
    // QGuiApplication takes options such as -platform for itself and would drop them from what was
    // typed, so it does not see our arguments. This object only reads them.
    const QStringList arguments =
        std::make_unique<QCoreApplication>(argc, argv)->arguments().mid(1);
    if (!std::all_of(argv + std::min(argc, 1), argv + argc, isText)) {
        const cli::Answer refusal = cli::failure(
            arguments, cli::Exit::BadArguments,
            proto::rpcError(QStringLiteral("bad_text"),
                            QStringLiteral("The command line has a name or a text that is not "
                                           "UTF-8. Nothing was done."),
                            QStringLiteral("Give a file with such a name another name first.")));
        write(stderr, refusal.messages);
        return int(refusal.exit);
    }
    // draw.text needs fonts, which come with QGuiApplication, but never a display or anything
    // else of a desktop.
#ifdef Q_OS_WIN
    // There "offscreen" knows none of the fonts of the system. This one shows nothing either as
    // long as there is no window.
    qputenv("QT_QPA_PLATFORM", "windows");
#else
    qputenv("QT_QPA_PLATFORM", "offscreen");
#endif
    for (const char* name :
         {"QT_QPA_PLATFORMTHEME", "QT_QPA_GENERIC_PLUGINS", "QT_IM_MODULE", "QT_IM_MODULES"})
        qunsetenv(name);
    int count = std::min(argc, 1);
    QGuiApplication app(count, argv);
    text::forgetLanguage();
    qInstallMessageHandler(usual);
    doc::Registry registry;
    if (const auto added = doc::addProgramCommands(
            registry, {text::outlineOf, text::outlineAlong, host::readDrawing, host::writeDrawing,
                       render::drawSheet, host::writeWholeFile});
        !added) {
        write(stderr, added.error().message.toUtf8() + '\n');
        return int(cli::Exit::Internal);
    }
    if (arguments.value(0) == u"host")
        return host::runHost(
            arguments.mid(1), registry,
            host::hblLoader(registry, {QStringLiteral("HobelCAM"), QStringLiteral(HOBEL_VERSION)},
                            [](const doc::Project& project, const std::function<bool()>& goesOn) {
                                return render::previewOf(project, goesOn);
                            }));

    if (arguments.value(0) == u"mcp")
        return mcp::runServer(arguments.mid(1), registry, QCoreApplication::applicationFilePath());

    const cli::Answer answer =
        arguments.value(0) == u"unsaved"
            ? host::listUnsaved(arguments.mid(1))
            : cli::runCommandLine(registry, arguments,
                                  {QCoreApplication::applicationFilePath(), readInput, {}});
    const bool isWritten = write(stdout, answer.output);
    if (!isWritten)
        write(stderr,
              cli::failure(
                  arguments, cli::Exit::Internal,
                  proto::rpcError(QStringLiteral("cannot_write"),
                                  QStringLiteral("The result could not be printed. If the command "
                                                 "changes something, that is done.")))
                  .messages);
    write(stderr, answer.messages);
    return int(isWritten || answer.exit != cli::Exit::Done ? answer.exit : cli::Exit::Internal);
}
