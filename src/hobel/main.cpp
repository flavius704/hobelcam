// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "hobel/hbl_store.h"
#include "hobel/run_host.h"

#include <QCoreApplication>

#include <cstdio>

// `hobel host ...` is all there is yet. The command line comes with M1-41.
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList arguments = QCoreApplication::arguments().mid(1);
    if (arguments.isEmpty() || arguments.front() != u"host") {
        std::fprintf(stderr, "This program has no command line yet.\n");
        return 1;
    }
    hobel::doc::Registry registry;
    using Add = hobel::doc::Result<bool> (*)(hobel::doc::Registry&);
    for (const Add add :
         {Add(&hobel::doc::addStructureCommands), Add(&hobel::doc::addFileCommands),
          Add(&hobel::doc::addDrawCommands), Add(&hobel::doc::addQueryCommands),
          Add(&hobel::doc::addSelectionCommands), Add(&hobel::doc::addTransformCommands),
          Add(&hobel::doc::addArrangeCommands)}) {
        if (const auto added = add(registry); !added) {
            std::fprintf(stderr, "%s\n", added.error().message.toUtf8().constData());
            return 1;
        }
    }
    return hobel::host::runHost(arguments.mid(1), registry,
                                hobel::host::hblLoader(registry, {QStringLiteral("HobelCAM"),
                                                                  QStringLiteral(HOBEL_VERSION)}));
}
