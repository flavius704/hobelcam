// SPDX-License-Identifier: EUPL-1.2

// A reviewer's checks of the SVG and DXF writers, with files read by a few lines of their own.
#include "doc_samples.h"
#include "io/dxf_write.h"
#include "io/svg_write.h"
#include "support/test_main.h"

#include <cmath>

using namespace hobel;
using namespace hobel::test;
using namespace Qt::StringLiterals;
using geom::Contour;
using geom::Segment;
using geom::Vec2;

namespace {

doc::SheetPtr sheetWith(const Contour& contour) {
    doc::Path path;
    path.contours = {contour};
    return sheet(
        u"s1"_s, u"Sheet"_s,
        {layer(u"l1"_s, u"A"_s,
               {std::make_shared<const doc::Object>(doc::Object{u"v1"_s, std::move(path), {}})})});
}

Contour twoArcs(Vec2 a, Vec2 b, double bulge) {
    return *Contour::fromSegments({Segment::arc(a, b, bulge), Segment::arc(b, a, bulge)}, true);
}

// The values with this code after the start of the first entity.
QList<double> valuesOf(const QByteArray& dxf, int code) {
    const QList<QByteArray> lines = dxf.mid(dxf.indexOf("ENTITIES")).split('\n');
    QList<double> values;
    for (qsizetype i = 1; i + 1 < lines.size(); i += 2)
        if (lines[i].trimmed().toInt() == code)
            values.append(lines[i + 1].trimmed().toDouble());
    return values;
}

} // namespace

class ReviewWriters : public QObject {
    Q_OBJECT
private slots:
    // Two half circles are a circle. Two arcs that are nearly flat lie on their first circle up
    // to 0.000001 mm as well, but that circle is kilometres large.
    void sliverIsNoCircle_data() {
        QTest::addColumn<double>("bulge");
        QTest::addColumn<bool>("circle");
        QTest::newRow("circle") << 1.0 << true;
        QTest::newRow("lens") << 0.5 << false;
        QTest::newRow("sliver") << 8e-6 << false;
        QTest::newRow("thinner than 0.000001 mm") << 8e-8 << false;
    }
    void sliverIsNoCircle() {
        QFETCH(const double, bulge);
        QFETCH(const bool, circle);
        for (const double sign : {1.0, -1.0}) {
            const doc::SheetPtr drawing = sheetWith(twoArcs({10, 10}, {20, 10}, sign * bulge));
            QCOMPARE(io::writeSvg(*drawing).bytes.contains("<circle"), circle);
            QCOMPARE(io::writeDxf(*drawing).bytes.contains("\nCIRCLE\r"), circle);
        }
    }

    // By hand: a quarter turn from (30, 10) about (20, 10) to (20, 20), on a sheet 400 mm high.
    void quarterTurnIsWhereItWas() {
        const double bulge = std::tan(std::acos(-1.0) / 8.0);
        const doc::SheetPtr drawing =
            sheetWith(*Contour::fromSegments({Segment::arc({30, 10}, {20, 20}, bulge)}, false));
        const QByteArray svg = io::writeSvg(*drawing).bytes;
        QVERIFY(svg.contains(" d=\"M30,390 A10,10 0 0 0 20,380\""));
        QVERIFY(svg.contains("width=\"600mm\" height=\"400mm\" viewBox=\"0 0 600 400\""));
        const QByteArray dxf = io::writeDxf(*drawing).bytes;
        QCOMPARE(valuesOf(dxf, 10), (QList<double>{30, 20}));
        QCOMPARE(valuesOf(dxf, 20), (QList<double>{10, 20}));
        QCOMPARE(valuesOf(dxf, 42).size(), 1);
        QVERIFY(std::abs(valuesOf(dxf, 42).front() - bulge) < 1e-14);
        QVERIFY(dxf.simplified().contains("$INSUNITS 70 4 "));
    }
};

HOBEL_TEST_MAIN(ReviewWriters)
#include "review_writers.moc"
