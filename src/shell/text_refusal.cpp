// SPDX-License-Identifier: EUPL-1.2
#include "shell/text_refusal.h"

#include "geom/compare.h"
#include "geom/tolerance.h"
#include "shell/number_text.h"

#include <QCoreApplication>

#include <algorithm>

namespace hobel::shell {
namespace {

struct Say {
    Q_DECLARE_TR_FUNCTIONS(hobel::shell::TextRefusal)
};

double number(const QJsonObject& data, const char* name) {
    return data.value(QLatin1String(name)).toDouble();
}

} // namespace

QString refusalText(const QString& code, const QString& message, const QJsonObject& data) {
    if (code != u"text_too_long" || !data.contains(QLatin1String("width")) ||
        !data.contains(QLatin1String("length")))
        return message;
    const double width = number(data, "width");
    const double length = number(data, "length");
    if (geom::isMore(width, length, geom::tol::kLength))
        return Say::tr("The text is %1 mm long and the line only %2 mm. Make the letters smaller "
                       "or bring them closer together, or take a longer line.")
            .arg(lengthText(width), lengthText(length));
    return Say::tr("The text reaches %1 mm beyond an end of the line. Change how far it is moved "
                   "along it, or how it is aligned.")
        .arg(lengthText(std::max(number(data, "before"), number(data, "after"))));
}

} // namespace hobel::shell
