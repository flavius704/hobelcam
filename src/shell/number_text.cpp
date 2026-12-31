// SPDX-License-Identifier: EUPL-1.2
#include "shell/number_text.h"

#include "geom/compare.h"

#include <QLocale>

#include <cmath>

namespace hobel::shell {

std::optional<double> readNumber(const QString& typed) {
    QString plain = typed.trimmed();
    plain.replace(u',', u'.');
    bool isNumber = false;
    const double value = QLocale::c().toDouble(plain, &isNumber);
    if (!isNumber || !std::isfinite(value))
        return std::nullopt;
    return value;
}

QString numberText(double value) {
    // Nobody in a workshop writes 1e+06.
    const double size = std::abs(value);
    const char format = size >= 1e-6 && size < 1e15 ? 'f' : 'g';
    return QString::number(value, format, QLocale::FloatingPointShortest)
        .replace(u'.', QLocale().decimalPoint());
}

QString lengthText(double value) {
    if (geom::isExactlyAtMost(0.1, std::abs(value)))
        return numberText(std::round(value * 100.0) / 100.0);
    return numberText(QString::number(value, 'g', 2).toDouble() + 0.0);
}

} // namespace hobel::shell
