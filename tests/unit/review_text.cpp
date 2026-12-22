// SPDX-License-Identifier: EUPL-1.2
#include "geom/tolerance.h"
#include "text/outline.h"
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QRawFont>
#include <cmath>
#include <cstdio>

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    using namespace hobel;
    const QString family = QStringLiteral("Noto Sans");
    QFont f(family);
    f.setHintingPreference(QFont::PreferNoHinting);
    f.setStyleStrategy(QFont::NoFontMerging);
    const auto em = QRawFont::fromFont(f).unitsPerEm();
    if (!(em > 0))
        return 2;
    f.setPixelSize(int(em));
    int failed = 0;
    const QFontMetricsF metrics(f);
    for (const auto& s :
         {QStringLiteral("f"), QStringLiteral("T"), QStringLiteral("f\n "), QStringLiteral("T  "),
          QStringLiteral("Ą"), QStringLiteral("A\u0328"), QStringLiteral("")}) {
        auto out = text::outline(s, {family, 10});
        double expected = 0;
        for (const auto& line : s.split(QLatin1Char('\n')))
            expected = std::max(expected, metrics.horizontalAdvance(line) * 10 / em);
        if (!out || std::abs(out.value().width - expected) > geom::tol::kSamePoint) {
            std::printf("text %s, expected advance %g mm, got %g\n", qPrintable(s), expected,
                        out ? out.value().width : -1.);
            ++failed;
        }
    }
    const auto missing = text::outline(QStringLiteral("Ą漢"), {family});
    if (missing || missing.error().code != QStringLiteral("letters_missing"))
        ++failed;
    if (text::outline(QStringLiteral("A"), {family, -1}) ||
        text::outline(QStringLiteral("A"), {QStringLiteral("Not installed test font 214")}))
        ++failed;
    std::printf("%d failures\n", failed);
    return failed != 0;
}
