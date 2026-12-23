// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "hobel/command_line.h"
#include "hobel/hbl_store.h"
#include "hobel/run_host.h"
#include "proto/frame.h"

#include <QCoreApplication>
#include <QFile>

#include <cstdio>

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

bool write(std::FILE* stream, const QByteArray& bytes) {
    const auto size = std::size_t(bytes.size());
    return std::fwrite(bytes.constData(), 1, size, stream) == size && std::fflush(stream) == 0;
}

} // namespace

// `hobel host ...` is how the other parts of the program start a host. All else is the command
// line.
int main(int argc, char** argv) {
    // In a locale such as C, which scripts like to set, Qt takes UTF-8 instead, as it should, and
    // warns. That would come between our own lines on stderr.
    const QtMessageHandler usual =
        qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString&) {});
    QCoreApplication app(argc, argv);
    qInstallMessageHandler(usual);
    const QStringList arguments = QCoreApplication::arguments().mid(1);
    doc::Registry registry;
    if (const auto added = doc::addProgramCommands(registry); !added) {
        write(stderr, added.error().message.toUtf8() + '\n');
        return int(cli::Exit::Internal);
    }
    if (arguments.value(0) == u"host")
        return host::runHost(
            arguments.mid(1), registry,
            host::hblLoader(registry, {QStringLiteral("HobelCAM"), QStringLiteral(HOBEL_VERSION)}));

    const cli::Answer answer = cli::runCommandLine(
        registry, arguments, {QCoreApplication::applicationFilePath(), readInput, {}});
    const bool isWritten = write(stdout, answer.output);
    if (!isWritten)
        write(stderr, "The result could not be written. The command was carried out.\n");
    write(stderr, answer.messages);
    return int(isWritten || answer.exit != cli::Exit::Done ? answer.exit : cli::Exit::Internal);
}
