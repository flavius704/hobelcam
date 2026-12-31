// SPDX-License-Identifier: EUPL-1.2
#include "doc/selector.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "support/rounding.h"
#include "support/test_main.h"

#include <QRegularExpression>
#include <QTest>

#include <cmath>
#include <functional>

#include <random>

using namespace hobel;
using namespace hobel::doc;
using geom::Vec2;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;

namespace {

QString str(const char* text) {
    return QString::fromUtf8(text);
}

template <typename T> QString code(const Result<T>& result) {
    return result ? QStringLiteral("accepted") : result.error().code;
}

ObjectPtr shape(const char* id, Live live, std::optional<geom::Contour> outline) {
    Path path;
    path.contours.push_back(*outline);
    path.live = std::move(live);
    return std::make_shared<const Object>(Object{str(id), std::move(path), {}});
}

ObjectPtr line(const char* id, Vec2 from, Vec2 to) {
    Path path;
    path.contours.push_back(*geom::ContourBuilder(from).lineTo(to).open());
    return std::make_shared<const Object>(Object{str(id), std::move(path), {}});
}

// s1 "Front": l1 "Cut" (v1 square 1 at 0,0; v2 circle r 3 at 10,10; v3 group of v4
// square and v5 open line), l2 "Engrave" (v6 rectangle 20x5 at 0,30, radius 1).
// s2 "Back": l3 "Cut" (v7 ellipse 4x2 at 0,0; v8 hexagon r 2 at 5,5), l4 "Mark me"
// (v9 star 5/2 at 0,0; v10 open line).
Project sample() {
    Project p;
    p.name = str("Sample");
    p.defaultSize = {300.0, 200.0};
    p.next = {3, 5, 11};
    p.sheets.push_back(sheet(
        str("s1"), str("Front"),
        {layer(str("l1"), str("Cut"),
               {square(str("v1"), 0, 0),
                shape("v2", EllipseShape{10, 10, 3, 3}, geom::ellipseOutline({10, 10}, 3, 3)),
                group(str("v3"), {square(str("v4"), 50, 50, 2), line("v5", {50, 60}, {58, 60})})}),
         layer(str("l2"), str("Engrave"),
               {shape("v6", RectangleShape{0, 30, 20, 5, 1},
                      geom::rectangleOutline({0, 30}, 20, 5, 1))})}));
    p.sheets.push_back(sheet(
        str("s2"), str("Back"),
        {layer(str("l3"), str("Cut"),
               {shape("v7", EllipseShape{0, 0, 4, 2}, geom::ellipseOutline({0, 0}, 4, 2)),
                shape("v8", PolygonShape{5, 5, 2, 6, 90}, geom::polygonOutline({5, 5}, 2, 6, 90))}),
         layer(str("l4"), str("Mark me"),
               {shape("v9", StarShape{0, 0, 5, 2, 5, 90}, geom::starOutline({0, 0}, 5, 2, 5, 90)),
                line("v10", {-1, -1}, {1, 1})})}));
    return p;
}

// The value of a term as written by the random test: after "=", unquoted.
QString valueOf(const QString& term) {
    QString value = term.section(u'=', 1);
    if (value.startsWith(u'"'))
        value =
            value.mid(1, value.size() - 2).replace(QStringLiteral("\\\""), QStringLiteral("\""));
    return value;
}

// The ids a selector gives on the sample, or the error code.
QString pick(const char* text, const std::vector<Id>* selection = nullptr) {
    const auto parsed = parseSelector(str(text), str("select"));
    if (!parsed)
        return parsed.error().code;
    const Project p = sample();
    const auto chosen = resolve(p, parsed.value(), selection, str("select"));
    if (!chosen)
        return chosen.error().code;
    QStringList ids;
    for (const ObjectPlace& place : chosen.value())
        ids << place.object->id;
    return ids.join(u' ');
}

} // namespace

class TestSelector : public QObject {
    Q_OBJECT

private slots:
    void writtenForm_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("written");
        const auto row = [](const char* text, const char* written) {
            QTest::newRow(text) << str(text) << str(written);
        };
        row("all", "all");
        row("  all\t ", "all");
        row("v3", "v3");
        row("v3 v1 v3", "v3 v1");
        row("selected v2", "v2 selected");
        row("closed open", "open closed");
        row("layer=Cut sheet=s1", "sheet=s1 layer=Cut");
        row("layer=\"Mark me\"", "layer=\"Mark me\"");
        row("layer=\"\\\"q\\\\\"", "layer=\"\\\"q\\\\\"");
        row("layer=a\\b", "layer=a\\b");
        row("layer=a=b", "layer=a=b");
        row("layer=\"plain\"", "layer=plain");
        row("layer=Größe", "layer=Größe");
        // Unquoted, a $ at the start makes a reference (docs/protocol.md).
        row("layer=\"$cheap\" sheet=5$", "sheet=5$ layer=\"$cheap\"");
        // A bare id of the right kind is the id; quoted, or of another kind, a name.
        row("layer=l1", "layer=l1");
        row("layer=\"l1\"", "layer=\"l1\"");
        row("sheet=\"s1\" sheet=s1", "sheet=\"s1\" sheet=s1");
        row("layer=s1 sheet=l1", "sheet=l1 layer=s1");
        row("layer=v1 layer=l01 layer=l0", "layer=v1 layer=l01 layer=l0");
        row("kind=circle kind=path kind=circle", "kind=circle kind=path");
        row("width<10 height>=2.5 size<=1e3 size>-1", "width<10 height>=2.5 size<=1000 size>-1");
        if (hobel::test::roundsToNearest())
            row("width<0.1", "width<0.10000000000000001");
        row("inside=10,20,-5,0", "inside=-5,0,10,20");
        row("all closed", "closed");
    }
    void writtenForm() {
        QFETCH(QString, text);
        QFETCH(QString, written);
        const auto parsed = parseSelector(text);
        QVERIFY2(parsed, parsed ? "" : qPrintable(parsed.error().message));
        QCOMPARE(selectorText(parsed.value()), written);
        QCOMPARE(parseSelector(written).value(), parsed.value());
    }

    void refusedForms_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("term");
        const auto row = [](const char* text, const char* term) {
            QTest::newRow(text) << str(text) << str(term);
        };
        row("", "");
        row("   ", "");
        row("everything", "everything");
        row("closed l1", "l1");
        row("s1", "s1");
        row("v0", "v0");
        row("V1", "V1");
        row("v1,v2", "v1,v2");
        row("all v1", "all");
        row("selected all", "all");
        row("layer", "layer");
        row("layer=", "layer=");
        row("layer=\"\"", "layer=\"\"");
        row("layer<Cut", "layer<Cut");
        row("layer=\"Cut", "layer=\"Cut");
        row("layer=\"a\\x\"", "layer=\"a\\x\"");
        row("layer=\"a\"b", "layer=\"a\"b");
        row("layer=a\"b\"", "layer=a\"b\"");
        row("\"layer\"=a", "\"layer\"=a");
        row("kind=square", "kind=square");
        row("kind=\"path\"", "kind=\"path\"");
        row("kind<path", "kind<path");
        row("width=3", "width=3");
        row("width<", "width<");
        row("width<x", "width<x");
        row("width<1,5", "width<1,5");
        row("width<inf", "width<inf");
        row("width<nan", "width<nan");
        row("width<\"3\"", "width<\"3\"");
        row("width<<3", "width<<3");
        row("width<3\n", "width<3\n");
        row("width<\r3", "width<\r3");
        row("depth<3", "depth<3");
        row("inside=1,2,3", "inside=1,2,3");
        row("inside=1,2,3,4,5", "inside=1,2,3,4,5");
        row("inside=1,2,3,", "inside=1,2,3,");
        row("inside<1,2,3,4", "inside<1,2,3,4");
        row("open=1", "open=1");
        row("=3", "=3");
        row("closed -v1", "-v1");
    }
    void refusedForms() {
        QFETCH(QString, text);
        QFETCH(QString, term);
        const auto parsed = parseSelector(text, str("objects"));
        QVERIFY(!parsed);
        QCOMPARE(parsed.error().code, str("invalid_format"));
        QCOMPARE(parsed.error().argument, str("objects"));
        QVERIFY(!parsed.error().hint.isEmpty());
        if (!term.isEmpty())
            QVERIFY2(parsed.error().message.contains(u'"' + term + u'"'),
                     qPrintable(parsed.error().message));
    }

    // From B's M1-10 review: a bare sheet or layer id is refused with the key of
    // its own kind only, since layer=s2 names the layer called s2 (M1-17).
    void bareIdHints_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("hint");
        QTest::newRow("sheet") << str("s2") << str("Write sheet=s2 for the objects on it.");
        QTest::newRow("layer") << str("l2") << str("Write layer=l2 for the objects on it.");
        QTest::newRow("sheet among terms")
            << str("closed s12") << str("Write sheet=s12 for the objects on it.");
        QTest::newRow("object") << str("v2") << QString();
    }
    void bareIdHints() {
        QFETCH(QString, text);
        QFETCH(QString, hint);
        const auto parsed = parseSelector(text, str("objects"));
        if (hint.isEmpty()) {
            QVERIFY(parsed);
            QCOMPARE(parsed.value().ids, std::vector<Id>{text});
            return;
        }
        QVERIFY(!parsed);
        QCOMPARE(parsed.error().code, str("invalid_format"));
        QCOMPARE(parsed.error().hint, hint);
        const QString other = hint.contains(str("sheet=")) ? str("layer=") : str("sheet=");
        QVERIFY(!parsed.error().hint.contains(other));
        QVERIFY(!parsed.error().message.contains(str("sheet or layer")));
    }

    void byId() {
        QCOMPARE(pick("all"), str("v1 v2 v3 v6 v7 v8 v9 v10"));
        QCOMPARE(pick("v9 v1 v6"), str("v1 v6 v9")); // document order
        QCOMPARE(pick("v9 v1 v9"), str("v1 v9"));
        QCOMPARE(pick("v3"), str("v3"));
        QCOMPARE(pick("v11"), str("not_found"));
        QCOMPARE(pick("v1 v4"), str("not_top_level"));
        const Project p = sample();
        const auto refused = resolve(p, parseSelector(str("v5")).value(), nullptr, str("what"));
        QCOMPARE(refused.error().argument, str("what"));
        QVERIFY(refused.error().message.contains(str("v3")));
    }

    void bySheetAndLayer() {
        QCOMPARE(pick("sheet=s2"), str("v7 v8 v9 v10"));
        QCOMPARE(pick("sheet=Front"), str("v1 v2 v3 v6"));
        QCOMPARE(pick("sheet=Front sheet=s2"), pick("all"));
        QCOMPARE(pick("sheet=front"), str("not_found"));
        QCOMPARE(pick("layer=Cut"), str("v1 v2 v3 v7 v8"));
        QCOMPARE(pick("layer=Cut sheet=Back"), str("v7 v8"));
        QCOMPARE(pick("layer=l2 layer=\"Mark me\""), str("v6 v9 v10"));
        QCOMPARE(pick("layer=Mark"), str("not_found"));
        QCOMPARE(pick("layer=Front"), str("not_found"));
        QCOMPARE(pick("layer=l9"), str("not_found"));
        QCOMPARE(pick("layer=Engrave sheet=Back"), str(""));
        QCOMPARE(pick("v1 v7 layer=Cut sheet=s1"), str("v1"));
    }

    // A sheet or layer named like the id of another. The id names only its owner,
    // and the quoted name only the one named so.
    void idsAndNamesCollide() {
        Project p;
        p.name = str("Collide");
        p.defaultSize = {300.0, 200.0};
        p.next = {3, 4, 4};
        p.sheets.push_back(sheet(str("s1"), str("Front"),
                                 {layer(str("l1"), str("Cut"), {square(str("v1"), 0, 0)}),
                                  layer(str("l2"), str("l1"), {square(str("v2"), 5, 0)})}));
        p.sheets.push_back(
            sheet(str("s2"), str("s1"), {layer(str("l3"), str("l9"), {square(str("v3"), 10, 0)})}));
        const auto choose = [&](const char* text) -> QString {
            const auto parsed = parseSelector(str(text));
            if (!parsed)
                return parsed.error().code;
            const auto chosen = resolve(p, parsed.value(), nullptr, str("objects"));
            if (!chosen)
                return chosen.error().code + u' ' + chosen.error().message;
            QStringList ids;
            for (const ObjectPlace& place : chosen.value())
                ids << place.object->id;
            return ids.join(u' ');
        };
        QCOMPARE(choose("sheet=s1"), str("v1 v2"));
        QCOMPARE(choose("sheet=\"s1\""), str("v3"));
        QCOMPARE(choose("sheet=s1 sheet=\"s1\""), str("v1 v2 v3"));
        QCOMPARE(choose("layer=l1"), str("v1"));
        QCOMPARE(choose("layer=\"l1\""), str("v2"));
        QCOMPARE(choose("layer=l2"), str("v2"));
        QCOMPARE(choose("layer=l9"), str("not_found There is no layer l9."));
        QCOMPARE(choose("layer=\"l9\""), str("v3"));
        QCOMPARE(choose("sheet=s3"), str("not_found There is no sheet s3."));
        QCOMPARE(choose("sheet=\"s3\""), str("not_found There is no sheet named \"s3\"."));
        QCOMPARE(choose("layer=Front"), str("not_found There is no layer named \"Front\"."));
        // An id of the other kind is only a name.
        QCOMPARE(choose("layer=s1"), str("not_found There is no layer named \"s1\"."));
        // The written form keeps the difference.
        for (const char* text : {"sheet=s1", "sheet=\"s1\"", "layer=l1", "layer=\"l1\""})
            QCOMPARE(choose(qPrintable(selectorText(parseSelector(str(text)).value()))),
                     choose(text));
    }

    void byKind() {
        QCOMPARE(pick("kind=path"), str("v1 v10"));
        QCOMPARE(pick("kind=group"), str("v3"));
        QCOMPARE(pick("kind=ellipse"), str("v2 v7"));
        QCOMPARE(pick("kind=circle"), str("v2"));
        QCOMPARE(pick("kind=rectangle kind=star"), str("v6 v9"));
        QCOMPARE(pick("kind=polygon"), str("v8"));
        QCOMPARE(pick("kind=text"), str(""));
    }

    // Kinds of a newer version have one name together. A known kind with a value of a newer
    // version is still found by its own.
    void byUnknownKind() {
        const auto stored = [](const char* kind) {
            Path path;
            path.live = UnknownShape{str(kind), {}, false};
            return Object{str("v1"), std::move(path), {}};
        };
        const auto all = {ObjectKind::Path,    ObjectKind::Group,  ObjectKind::Rectangle,
                          ObjectKind::Ellipse, ObjectKind::Circle, ObjectKind::Polygon,
                          ObjectKind::Star,    ObjectKind::Text,   ObjectKind::Unknown};
        for (const auto& [kind, expected] : {std::pair{"spiral", ObjectKind::Unknown},
                                             {"circle", ObjectKind::Unknown},
                                             {"path", ObjectKind::Unknown},
                                             {"unknown", ObjectKind::Unknown},
                                             {"text", ObjectKind::Text},
                                             {"rectangle", ObjectKind::Rectangle},
                                             {"ellipse", ObjectKind::Ellipse},
                                             {"polygon", ObjectKind::Polygon},
                                             {"star", ObjectKind::Star}}) {
            const Object object = stored(kind);
            QVERIFY2(objectKind(object) == expected, kind);
            for (const ObjectKind other : all)
                QVERIFY2(isKind(object, other) == (other == expected), kind);
        }
        QCOMPARE(pick("kind=unknown"), str(""));
        QCOMPARE(selectorText(parseSelector(str("kind=unknown")).value()), str("kind=unknown"));
    }

    void byClosure() {
        QCOMPARE(pick("open"), str("v3 v10"));
        QCOMPARE(pick("closed"), str("v1 v2 v6 v7 v8 v9"));
        QCOMPARE(pick("open closed"), str(""));
        QCOMPARE(pick("v3 v10 v1 closed"), str("v1"));
    }

    void byMeasure() {
        // Width x height: v1 1x1, v2 6x6, v3 8x10, v6 20x5, v7 8x4, v8 3.46x4, v9 9.51x9.05,
        // v10 2x2. Thresholds sit on exact sizes only where the outline is exact.
        QCOMPARE(pick("width<2"), str("v1"));
        QCOMPARE(pick("width<=2"), str("v1 v10"));
        QCOMPARE(pick("width>8.5"), str("v6 v9"));
        QCOMPARE(pick("width>=7.9"), str("v3 v6 v7 v9"));
        QCOMPARE(pick("height<4.5"), str("v1 v7 v8 v10"));
        QCOMPARE(pick("height>=4.5 height<=6.5"), str("v2 v6"));
        QCOMPARE(pick("height>=10"), str("v3"));
        QCOMPARE(pick("height>10"), str(""));
        QCOMPARE(pick("size<4.5"), str("v1 v8 v10"));
        QCOMPARE(pick("size>=5.5 size<9.8"), str("v2 v7 v9"));
        QCOMPARE(pick("size>=10"), str("v3 v6"));
        QCOMPARE(pick("size>1e9"), str(""));
    }

    // A width is a difference of coordinates, so its last digit depends on the place.
    void exactlyTheMeasure() {
        std::vector<ObjectPtr> squares;
        for (int i = 0; i < 100; ++i) {
            squares.push_back(
                square(str("v") + QString::number(i + 1), 7.3 + 21.7 * i, 50.1 + 0.7 * i, 6.35));
        }
        Project project;
        project.sheets.push_back(sheet(str("s1"), str("S"), {layer(str("l1"), str("L"), squares)}));
        const auto found = [&](const QString& limit) {
            const auto parsed = parseSelector(limit, str("select"));
            const auto chosen = parsed ? resolve(project, parsed.value(), nullptr, str("select"))
                                       : Result<std::vector<ObjectPlace>>(parsed.error());
            return chosen ? int(chosen.value().size()) : -1;
        };
        for (const char* measure : {"width", "height", "size"}) {
            const QString name = str(measure);
            QCOMPARE(found(name + str("<=6.35")), 100);
            QCOMPARE(found(name + str(">=6.35")), 100);
            QCOMPARE(found(name + str("<6.35")), 0);
            QCOMPARE(found(name + str(">6.35")), 0);
            QCOMPARE(found(name + str("<6.351")), 100);
            QCOMPARE(found(name + str(">6.349")), 100);
        }
    }

    // Radii that were worked out are not always equal to the last digit.
    void nearlyRoundIsACircle() {
        const double next = std::nextafter(25.0, 26.0);
        QVERIFY((EllipseShape{0, 0, 25.0, next}.isRound()));
        QVERIFY((EllipseShape{0, 0, next, 25.0}.isRound()));
        QVERIFY((!EllipseShape{0, 0, 25.0, 25.000001}.isRound()));
        QVERIFY((!EllipseShape{0, 0, 30.0, 10.0}.isRound()));
    }

    void byBox() {
        QCOMPARE(pick("inside=0,0,1,1"), str("v1"));
        QCOMPARE(pick("inside=1,1,0,0"), str("v1"));
        // Within the same-point tolerance, but not past it.
        QCOMPARE(pick("inside=0.0000005,0,1,1"), str("v1"));
        QCOMPARE(pick("inside=0.000002,0,1,1"), str(""));
        QCOMPARE(pick("inside=-10,-10,20,20"), str("v1 v2 v7 v8 v9 v10"));
        QCOMPARE(pick("inside=-10,-10,20,20 inside=0,0,100,100"), str("v1 v2 v8"));
        QCOMPARE(pick("inside=49,49,60,61"), str("v3"));
        QCOMPARE(pick("inside=49,49,57,61"), str(""));
    }

    void bySelection() {
        QCOMPARE(pick("selected"), str("no_gui"));
        QCOMPARE(pick("closed"), pick("closed", nullptr));
        const std::vector<Id> none;
        QCOMPARE(pick("selected", &none), str(""));
        QCOMPARE(pick("all", &none), pick("all"));
        const std::vector<Id> some{str("v10"), str("v2"), str("v3")};
        QCOMPARE(pick("selected", &some), str("v2 v3 v10"));
        QCOMPARE(pick("selected v1 v2", &some), str("v1 v2 v3 v10"));
        QCOMPARE(pick("selected closed", &some), str("v2"));
        // A snapshot taken before a batch may name objects that a step deleted or
        // grouped: they are left out. Ids written in the selector stay strict.
        const std::vector<Id> stale{str("v4"), str("v99"), str("v2")};
        QCOMPARE(pick("selected", &stale), str("v2"));
        QCOMPARE(pick("selected v4", &stale), str("not_top_level"));
        QCOMPARE(pick("selected v99", &stale), str("not_found"));
    }

    // Random projects and selectors against a direct reading of the grammar.
    void randomAgainstDirect() {
        std::mt19937 random(20261222);
        const auto uniform = [&](double low, double high) {
            return std::uniform_real_distribution<double>(low, high)(random);
        };
        const auto below = [&](int n) {
            return std::uniform_int_distribution<int>(0, n - 1)(random);
        };
        const QStringList names{str("Cut"), str("Mark"), str("A b"), str("q\"x")};
        int compared = 0, nonEmpty = 0;
        for (int round = 0; round < 200; ++round) {
            Project p;
            p.defaultSize = {100.0, 100.0};
            int objectNumber = 1, layerNumber = 1;
            const int sheetCount = 1 + below(3);
            for (int s = 1; s <= sheetCount; ++s) {
                std::vector<LayerPtr> layers;
                for (int l = 0, count = 1 + below(3); l < count; ++l) {
                    std::vector<ObjectPtr> objects;
                    for (int o = 0, n = below(5); o < n; ++o) {
                        const QByteArray id = "v" + QByteArray::number(objectNumber++);
                        const Vec2 at{uniform(-50, 50), uniform(-50, 50)};
                        const double size = uniform(0.5, 20);
                        switch (below(5)) {
                        case 0:
                            objects.push_back(square(str(id), at.x, at.y, size));
                            break;
                        case 1:
                            objects.push_back(line(id, at, at + Vec2{size, uniform(-5, 5)}));
                            break;
                        case 2: {
                            const double ry = below(2) ? size : uniform(0.5, 20);
                            objects.push_back(shape(id, EllipseShape{at.x, at.y, size, ry},
                                                    geom::ellipseOutline(at, size, ry)));
                            break;
                        }
                        case 3:
                            objects.push_back(shape(id,
                                                    StarShape{at.x, at.y, size, size / 2, 5, 90},
                                                    geom::starOutline(at, size, size / 2, 5, 90)));
                            break;
                        default: {
                            const QByteArray child = "v" + QByteArray::number(objectNumber++);
                            objects.push_back(group(
                                str(id), {below(2) ? square(str(child), at.x, at.y, size)
                                                   : line(child, at, at + Vec2{size, size})}));
                        }
                        }
                    }
                    layers.push_back(layer(QStringLiteral("l%1").arg(layerNumber++),
                                           names[below(int(names.size()))], std::move(objects)));
                }
                p.sheets.push_back(sheet(QStringLiteral("s%1").arg(s),
                                         s == 1 ? str("Front") : str("Back"), std::move(layers)));
            }
            p.next = {sheetCount + 1, layerNumber, objectNumber};

            for (int trial = 0; trial < 20; ++trial) {
                // A selector as terms, built only from names that exist.
                QStringList terms;
                if (objectNumber > 1 && below(4) == 0)
                    terms << QStringLiteral("v%1").arg(1 + below(objectNumber - 1));
                if (below(3) == 0)
                    terms << QStringLiteral("sheet=") + (below(2) ? str("Front") : str("s1"));
                if (below(3) == 0) {
                    const QString name = names[below(int(names.size()))];
                    terms << QStringLiteral("layer=\"%1\"")
                                 .arg(QString(name).replace(u'"', str("\\\"")));
                }
                const char* kinds[] = {"path", "group", "ellipse", "circle", "star"};
                if (below(3) == 0)
                    terms << QStringLiteral("kind=") + str(kinds[below(5)]);
                if (below(4) == 0)
                    terms << (below(2) ? str("open") : str("closed"));
                const char* measures[] = {"width", "height", "size"};
                const char* compares[] = {"<", "<=", ">", ">="};
                if (below(2) == 0)
                    terms << str(measures[below(3)]) + str(compares[below(4)]) +
                                 QString::number(uniform(0, 25), 'g', 6);
                if (below(3) == 0) {
                    const double x = uniform(-60, 40), y = uniform(-60, 40);
                    terms << QStringLiteral("inside=%1,%2,%3,%4")
                                 .arg(x)
                                 .arg(y)
                                 .arg(x + uniform(10, 80))
                                 .arg(y + uniform(10, 80));
                }
                if (terms.isEmpty())
                    terms << str("all");
                const QString text = terms.join(u' ');
                const auto parsed = parseSelector(text);
                QVERIFY2(parsed, qPrintable(text));
                QCOMPARE(parseSelector(selectorText(parsed.value())).value(), parsed.value());
                const auto chosen = resolve(p, parsed.value(), nullptr, {});

                // The direct reading: every term must hold.
                std::vector<Id> expected;
                bool missing = false;
                for (const SheetPtr& s : p.sheets)
                    for (const LayerPtr& l : s->layers)
                        for (const ObjectPtr& o : l->objects) {
                            bool keep = true;
                            bool anyLayer = false, anySheet = false, anyKind = false;
                            bool hasLayer = false, hasSheet = false, hasKind = false;
                            geom::Bounds b;
                            bool open = false;
                            const std::function<void(const Object&)> walk = [&](const Object& x) {
                                if (const auto* g = std::get_if<Group>(&x.content)) {
                                    for (const ObjectPtr& c : g->children)
                                        walk(*c);
                                    return;
                                }
                                for (const geom::Contour& c : std::get<Path>(x.content).contours) {
                                    b.include(c.bounds());
                                    open = open || !c.closed();
                                }
                            };
                            walk(*o);
                            for (const QString& t : terms) {
                                const QString value = valueOf(t);
                                if (t.startsWith(u'v'))
                                    keep = keep && o->id == t;
                                else if (t.startsWith(str("sheet="))) {
                                    hasSheet = true;
                                    // Written bare, s1 is an id; the names are not ids.
                                    anySheet = anySheet ||
                                               (value == u"s1" ? s->id == value : s->name == value);
                                } else if (t.startsWith(str("layer="))) {
                                    hasLayer = true;
                                    anyLayer = anyLayer || l->name == value;
                                } else if (t.startsWith(str("kind="))) {
                                    hasKind = true;
                                    const Live* live = std::holds_alternative<Path>(o->content)
                                                           ? &std::get<Path>(o->content).live
                                                           : nullptr;
                                    const auto* e =
                                        live ? std::get_if<EllipseShape>(live) : nullptr;
                                    anyKind = anyKind || (value == u"group" && !live) ||
                                              (value == u"path" && live &&
                                               std::holds_alternative<std::monostate>(*live)) ||
                                              (value == u"ellipse" && e) ||
                                              (value == u"circle" && e && e->rx == e->ry) ||
                                              (value == u"star" && live &&
                                               std::holds_alternative<StarShape>(*live));
                                } else if (t == u"open")
                                    keep = keep && open;
                                else if (t == u"closed")
                                    keep = keep && !open;
                                else if (t.startsWith(str("inside="))) {
                                    const QStringList v = value.split(u',');
                                    keep = keep && b.min.x >= v[0].toDouble() - 1e-6 &&
                                           b.min.y >= v[1].toDouble() - 1e-6 &&
                                           b.max.x <= v[2].toDouble() + 1e-6 &&
                                           b.max.y <= v[3].toDouble() + 1e-6;
                                } else if (t != u"all") {
                                    const qsizetype op = t.indexOf(QRegularExpression(str("[<>]")));
                                    const QString m = t.left(op);
                                    const QString c =
                                        t.mid(op).section(QRegularExpression(str("[0-9]")), 0, 0);
                                    const double n = t.mid(op + c.size()).toDouble();
                                    const double w = b.max.x - b.min.x, h = b.max.y - b.min.y;
                                    const double x = m == u"width"    ? w
                                                     : m == u"height" ? h
                                                                      : std::max(w, h);
                                    keep = keep && (c == u"<"    ? x < n
                                                    : c == u"<=" ? x <= n
                                                    : c == u">"  ? x > n
                                                                 : x >= n);
                                }
                            }
                            keep = keep && (!hasSheet || anySheet) && (!hasLayer || anyLayer) &&
                                   (!hasKind || anyKind);
                            if (keep)
                                expected.push_back(o->id);
                        }
                // Names that are on no layer, or ids inside groups, are refused instead.
                for (const QString& t : terms) {
                    if (t.startsWith(str("layer="))) {
                        const QString value = valueOf(t);
                        bool found = false;
                        for (const SheetPtr& s : p.sheets)
                            for (const LayerPtr& l : s->layers)
                                found = found || l->name == value;
                        missing = missing || !found;
                    }
                    if (t.startsWith(u'v')) {
                        const auto place = findObject(p, t);
                        if (place && place->group) {
                            QCOMPARE(code(chosen), str("not_top_level"));
                            missing = true;
                        }
                    }
                }
                if (missing) {
                    QVERIFY2(!chosen, qPrintable(text));
                    continue;
                }
                QVERIFY2(chosen,
                         qPrintable(text + u' ' + (chosen ? QString() : chosen.error().message)));
                std::vector<Id> got;
                for (const ObjectPlace& place : chosen.value()) {
                    got.push_back(place.object->id);
                    QCOMPARE(place.layer->objects[place.position], place.object);
                    QVERIFY(!place.group);
                }
                QVERIFY2(got == expected, qPrintable(text));
                ++compared;
                nonEmpty += got.empty() ? 0 : 1;
            }
        }
        QVERIFY2(
            compared > 3000 && nonEmpty > 1000,
            qPrintable(QStringLiteral("%1 compared, %2 not empty").arg(compared).arg(nonEmpty)));
    }

    // Random names, with quotes, backslashes and spaces, survive writing and parsing.
    void namesRoundTrip() {
        std::mt19937 random(7);
        const QString alphabet = str("ab \"\\=<>,\tvß1");
        for (int i = 0; i < 2000; ++i) {
            QString name;
            for (int n = 1 + int(random() % 8u); n > 0; --n)
                name += alphabet[qsizetype(random() % std::size_t(alphabet.size()))];
            Selector selector;
            selector.layers.push_back({name});
            selector.sheets.push_back({name + u'x'});
            // Names spelled like ids, which must stay names, next to the ids themselves.
            const QString number = QString::number(1 + random() % 30u);
            const bool asId = random() % 2u == 0;
            selector.layers.push_back({u'l' + number, asId});
            selector.sheets.push_back({u's' + number, !asId});
            selector.layers.push_back({u's' + number});
            const QString text = selectorText(selector);
            const auto parsed = parseSelector(text);
            QVERIFY2(parsed, qPrintable(text));
            QCOMPARE(parsed.value(), selector);
        }
    }
};

HOBEL_TEST_MAIN(TestSelector)
#include "tst_selector.moc"
