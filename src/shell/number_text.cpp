// SPDX-License-Identifier: EUPL-1.2
#include "shell/number_text.h"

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
    return QString::number(value, 'g', QLocale::FloatingPointShortest)
        .replace(u'.', QLocale().decimalPoint());
}

QString lengthText(double value) {
    if (std::abs(value) >= 0.1)
        return numberText(std::round(value * 100.0) / 100.0);
    return numberText(QString::number(value, 'g', 2).toDouble() + 0.0);
}

} // namespace hobel::shell
