// SPDX-License-Identifier: EUPL-1.2
// The real host, but each picture waits a while before it is sent, as from a busy computer. The
// answers and what is announced come at once, so several orders are done before the first picture.
#include "doc/commands.h"
#include "hobel/file_reader.h"
#include "hobel/file_writer.h"
#include "hobel/hbl_store.h"
#include "hobel/run_host.h"
#include "render/picture.h"
#include "text/outline.h"

#include <QGuiApplication>

#include <chrono>

using namespace hobel;

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    if (app.arguments().value(1) != u"host")
        return 1;
    doc::Registry registry;
    // All of the program, as in src/hobel/main.cpp.
    if (const auto added = doc::addProgramCommands(
            registry, {text::outlineOf, text::outlineAlong, host::readDrawing, host::writeDrawing,
                       render::drawSheet, host::writeWholeFile, host::writeClip, host::readClip});
        !added)
        qFatal("%ls", qUtf16Printable(added.error().message));
    host::HostTimes times;
    times.connection.beforeView = std::chrono::milliseconds(300);
    // Of what comes meanwhile only the last, as if very much were waiting.
    if (qEnvironmentVariableIsSet("HOBEL_TEST_ONLY_LAST_VIEW"))
        times.connection.waitingRevisions = 1;
    return host::runHost(
        app.arguments().mid(2), registry,
        host::hblLoader(registry, {QStringLiteral("HobelCAM"), QStringLiteral("0.1.0")}), times);
}
