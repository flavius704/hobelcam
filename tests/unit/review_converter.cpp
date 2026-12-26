// SPDX-License-Identifier: EUPL-1.2
// Compares two versions of the private converter of src/text, both put into this file by hand
// (that was for M1-18). It is in no test, since the older version is gone from the sources.
#include <QFontDatabase>
#include <QGuiApplication>
#include <QPainterPath>
#include <QRawFont>
#include <QtEndian>

#include <cstdio>
#include <limits>

using namespace hobel;

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    int paths = 0, failures = 0, fonts = 0;
    const auto compare = [&](const QPainterPath& path, double scale, bool expected) {
        text::previous::Converter before(scale, 13.25);
        text::Converter after(scale, 13.25);
        const bool oldResult = before.add(path);
        const bool newResult = after.add(path);
        ++paths;
        if (oldResult != expected || newResult != expected || before.take() != after.take()) {
            std::printf("difference at path %d\n", paths);
            ++failures;
        }
    };

    QPainterPath mixed;
    compare(mixed, 1, true);
    mixed.moveTo(2, 3);
    compare(mixed, 1, true);
    mixed.moveTo(4, 5);
    mixed.lineTo(9, 8);
    mixed.cubicTo(7, 8, 6, 9, 4, 5);
    mixed.moveTo(1, 0);
    mixed.cubicTo(1, 2, 3, 4, 1, 0);
    compare(mixed, 0.125, true);
    mixed.moveTo(2, 7);
    compare(mixed, 0.125, true);
    compare(mixed, std::numeric_limits<double>::infinity(), false);

    // Check paths before the union can discard evidence of a lost or repeated
    // contour. The maxp table lists the glyph count after its 4-byte version.
    for (const auto& family : {QStringLiteral("Noto Sans"), QStringLiteral("DejaVu Sans")}) {
        if (!QFontDatabase::families().contains(family))
            continue;
        QRawFont raw = QRawFont::fromFont(QFont(family));
        const auto table = raw.fontTable("maxp");
        if (!raw.isValid() || table.size() < 6)
            return 2;
        const auto count = qFromBigEndian<quint16>(table.constData() + 4);
        raw.setPixelSize(raw.unitsPerEm());
        ++fonts;
        for (quint32 i = 0; i < count; ++i)
            compare(raw.pathForGlyph(i).translated(-7.25, 4.5), 10.0 / raw.unitsPerEm(), true);
    }
    std::printf("%d fonts, %d paths, %d failures\n", fonts, paths, failures);
    return failures || !fonts;
}
