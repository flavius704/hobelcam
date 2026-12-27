// SPDX-License-Identifier: EUPL-1.2
// The real host, but arrange.copy names so many ids, all but the first ones of nothing, that they
// are too many for one result. Otherwise a test would need more than half a million objects.
#include "doc/commands.h"
#include "hobel/hbl_store.h"
#include "hobel/run_host.h"

#include <QCoreApplication>
#include <QJsonArray>

using namespace hobel;
using namespace hobel::doc;

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (app.arguments().value(1) != u"host")
        return 1;
    Registry real;
    for (const auto& add :
         {addStructureCommands, addDrawCommands, addQueryCommands, addSelectionCommands,
          addTransformCommands, addArrangeCommands, addFileCommands})
        if (const auto added = add(real); !added)
            qFatal("%ls", qUtf16Printable(added.error().message));
    Registry registry;
    for (const Command* each : real.all()) {
        Command command = *each;
        if (command.name == u"arrange.copy")
            command.run = [run = each->run](CommandContext& context,
                                            const Arguments& given) -> Result<QJsonObject> {
                auto result = run(context, given);
                if (!result)
                    return result;
                QJsonObject value = result.value();
                QJsonArray ids = value.value(QStringLiteral("ids")).toArray();
                for (int i = 0; i < 700000; ++i)
                    ids.append(QStringLiteral("v%1").arg(10000000 + i));
                value.insert(QStringLiteral("ids"), ids);
                return value;
            };
        if (const auto added = registry.add(std::move(command)); !added)
            qFatal("%ls", qUtf16Printable(added.error().message));
    }
    return host::runHost(
        app.arguments().mid(2), registry,
        host::hblLoader(registry, {QStringLiteral("HobelCAM"), QStringLiteral("0.1.0")}), {});
}
