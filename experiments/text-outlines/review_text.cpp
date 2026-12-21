// SPDX-License-Identifier: EUPL-1.2
// An independent check of actual filled areas and advances in the Linux
// fixtures. Requires DejaVu Sans and Noto Sans as in the experiment report.
#include <QFontInfo>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QPainterPath>
#include <QRawFont>

#include <cmath>
#include <cstdio>

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    if (app.platformName() != QStringLiteral("offscreen"))
        return 1;

    QFont font(QStringLiteral("DejaVu Sans"));
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setStyleStrategy(QFont::NoFontMerging);
    font.setPixelSize(2048);
    if (QFontInfo(font).family() != font.family())
        return 2;
    const auto raw = QRawFont::fromFont(font);
    for (const auto letter : QStringLiteral("ĄČĘĖĮŠŲŪŽąčęėįšųūž")) {
        const auto ids = raw.glyphIndexesForString(QString(letter));
        if (ids.size() != 1 || !ids.first() || raw.pathForGlyph(ids.first()).isEmpty())
            return 3;
    }
    // Counting contours alone cannot distinguish a counter from a second
    // disjoint piece. Cross the middle of O from the outside.
    QPainterPath ring;
    ring.addText(0, 0, font, QStringLiteral("O"));
    const auto box = ring.boundingRect();
    // A one-to-one em scale need not put converted cubic controls
    // on the integer lattice of the source font.
    int fractional = 0;
    for (int i = 0; i < ring.elementCount(); ++i) {
        const auto e = ring.elementAt(i);
        if (e.x != std::round(e.x) || e.y != std::round(e.y))
            ++fractional;
    }
    std::printf("O at %g units per em: %d of %d elements have fractional coordinates.\n",
                raw.unitsPerEm(), fractional, ring.elementCount());
    for (auto rule : {Qt::WindingFill, Qt::OddEvenFill}) {
        ring.setFillRule(rule);
        if (box.isEmpty() || ring.contains(box.center()))
            return 4;
        int runs = 0;
        bool prev = false;
        for (int i = 0; i < 512; ++i) {
            const bool hit =
                ring.contains({box.left() + box.width() * (i + 0.5) / 512, box.center().y()});
            if (hit && !prev)
                ++runs;
            prev = hit;
        }
        if (runs != 2)
            return 5;
    }
    font.setKerning(true);
    const auto kerned = QFontMetricsF(font).horizontalAdvance(QStringLiteral("AV"));
    font.setKerning(false);
    const auto plain = QFontMetricsF(font).horizontalAdvance(QStringLiteral("AV"));
    if (!(kerned > 0 && kerned < plain))
        return 6;

    font.setFamily(QStringLiteral("Noto Sans"));
    if (QFontInfo(font).family() != font.family())
        return 7;
    // Sample the original curves with Qt containment, avoiding the
    // experiment's integer pixel raster and angle calculation.
    QPainterPath glyph;
    glyph.addText(0, 0, font, QStringLiteral("ą"));
    auto other = glyph;
    glyph.setFillRule(Qt::WindingFill);
    other.setFillRule(Qt::OddEvenFill);
    const auto bounds = glyph.boundingRect();
    int twice = 0;
    for (int i = 0; i < 173; ++i)
        for (int j = 0; j < 173; ++j) {
            const QPointF q{bounds.x() + bounds.width() * (i + 0.5) / 173,
                            bounds.y() + bounds.height() * (j + 0.5) / 173};
            if (glyph.contains(q) && !other.contains(q))
                ++twice;
        }
    std::printf("AV %g with kerning, %g without. Noto Sans ą: %d winding-only samples.\n", kerned,
                plain, twice);
    return twice > 0 ? 0 : 8;
}
