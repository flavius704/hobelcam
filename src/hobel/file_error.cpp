// SPDX-License-Identifier: EUPL-1.2
#include "hobel/file_error.h"

#include <QJsonObject>

#include <optional>
#include <utility>

namespace hobel::host {

doc::Error asError(const io::FileError& error) {
    QJsonObject data;
    if (!error.entry.isEmpty())
        data.insert(QStringLiteral("entry"), error.entry);
    if (!error.object.isEmpty())
        data.insert(QStringLiteral("object"), error.object);
    for (const auto& [name, number] :
         {std::pair("measured", error.measured), std::pair("allowed", error.allowed),
          std::pair("offset", error.offset)})
        if (number)
            data.insert(QString::fromLatin1(name), *number);
    return {error.code, error.message, {}, {}, std::nullopt, data};
}

} // namespace hobel::host
