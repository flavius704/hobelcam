// SPDX-License-Identifier: EUPL-1.2
// Text along a curve: where the letters stand, the two commands, and what files keep of it.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "geom/tolerance.h"
#include "io/doc_bytes.h"
#include "io/hbl_read.h"
#include "io/hbl_write.h"
#include "support/test_main.h"
#include "text/outline.h"

#include <QFontDatabase>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QJsonArray>
#include <QRawFont>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <vector>

using namespace hobel;
using namespace hobel::doc;
using geom::Bounds;
using geom::Contour;
using geom::ContourBuilder;
using geom::Transform;
using geom::Vec2;
using hobel::test::layer;
using hobel::test::sheet;

namespace {

constexpr double kDegrees = 180.0 / std::numbers::pi;
constexpr double kEm = 10.0;

QString str(const char* text) {
    return QString::fromUtf8(text);
}
const QString kFamily = QStringLiteral("DejaVu Sans");

// ---- Letters

// As the font has it, at the size of the tests.
double advanceOf(const QString& text) {
    QFont font(kFamily);
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setStyleStrategy(QFont::NoFontMerging);
    const double units = QRawFont::fromFont(font).unitsPerEm();
    font.setPixelSize(int(units));
    return QFontMetricsF(font).horizontalAdvance(text) * kEm / units;
}

CurveTextShape along(Contour curve, const QString& text, TextAlign align = TextAlign::Left) {
    CurveTextShape shape{std::move(curve)};
    shape.text = text;
    shape.family = kFamily;
    shape.em = kEm;
    shape.align = align;
    return shape;
}
TextShape plain(const QString& text, TextAlign align = TextAlign::Left) {
    TextShape shape;
    shape.text = text;
    shape.family = kFamily;
    shape.em = kEm;
    shape.align = align;
    return shape;
}

// A letter with the middle of its advance at `point`, turned by `degrees`.
struct Stand {
    QString letter;
    Vec2 point;
    double degrees = 0.0;
};
std::vector<Contour> standing(const std::vector<Stand>& letters) {
    std::vector<Contour> all;
    for (const Stand& s : letters) {
        const auto alone = text::outlineOf(plain(s.letter));
        if (!alone)
            return {};
        const Transform place =
            geom::compose(Transform::translation(s.point),
                          geom::compose(Transform::rotationDegrees(s.degrees),
                                        Transform::translation({-advanceOf(s.letter) / 2.0, 0.0})));
        for (const Contour& c : alone.value())
            all.push_back(c.transformed(place));
    }
    return all;
}

// Where they differ. The contours may come in another order and begin elsewhere.
QString unlike(const doc::Result<std::vector<Contour>>& made, const std::vector<Contour>& wanted) {
    if (!made)
        return made.error().code + u": " + made.error().message;
    if (made.value().size() != wanted.size() || wanted.empty())
        return QStringLiteral("%1 contours, not %2").arg(made.value().size()).arg(wanted.size());
    const double most = 1e-5; // of what comes out of the union of the letters
    for (const Contour& w : wanted) {
        const Bounds b = w.bounds();
        const bool found = std::ranges::any_of(made.value(), [&](const Contour& c) {
            const Bounds a = c.bounds();
            return geom::distance(a.min, b.min) < most && geom::distance(a.max, b.max) < most &&
                   std::abs(c.signedArea() - w.signedArea()) < most * kEm;
        });
        if (!found)
            return QStringLiteral("nothing at %1 %2").arg(b.min.x).arg(b.min.y);
    }
    return {};
}

Contour line(Vec2 from, Vec2 to) {
    return *ContourBuilder(from).lineTo(to).open();
}
// Clockwise over the top from (0, 0) to (100, 0), so that text outside reads from left to right.
Contour halfCircle() {
    return *ContourBuilder({0, 0}).arcTo({100, 0}, -1.0).open();
}
// Its place `way` from the start, `distance` outside, and the direction there.
Stand onHalfCircle(const char* letter, double way, double distance = 0.0) {
    const double angle = std::numbers::pi - way / 50.0;
    const double r = 50.0 + distance;
    return {str(letter), {50.0 + r * std::cos(angle), r * std::sin(angle)}, angle * kDegrees - 90};
}
Contour box(double side) {
    return *ContourBuilder({0, 0}).lineTo({side, 0}).lineTo({side, side}).lineTo({0, side}).close();
}

// ---- Commands

// Stands in for the fonts: every text is one box at the start of its curve.
Result<std::vector<Contour>> boxAtStart(const CurveTextShape& shape, const std::function<bool()>&) {
    if (shape.family != u"Fake")
        return Error{str("text_too_long"),  str("Too long."), {}, str("em"), {},
                     {{str("width"), 12.5}}};
    return std::vector<Contour>{
        *geom::rectangleOutline(shape.curve.start(), shape.em, shape.em, 0.0)};
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        for (const auto add : {addStructureCommands, addDrawCommands, addTransformCommands,
                               addArrangeCommands, addQueryCommands})
            if (const auto added = add(made); !added)
                qFatal("The commands do not follow the registry rules: %s",
                       qPrintable(added.error().message));
        if (const auto added = addCurveTextCommands(made, boxAtStart); !added)
            qFatal("The commands do not follow the registry rules: %s",
                   qPrintable(added.error().message));
        return made;
    }();
    return r;
}

ObjectPtr path(const char* id, std::vector<Contour> contours) {
    Path made;
    made.contours = std::move(contours);
    return std::make_shared<const Object>(Object{str(id), std::move(made), {}});
}

// l1 with v1, a line, v2 of two contours, v3, a group with v4, and v5, an arc of more than a half
// turn with a piece without length. l2 is locked and has v6, a line.
Project sample() {
    Project p = hobel::test::emptyProject();
    p.next = {2, 3, 7};
    const Contour large = *ContourBuilder({0, 0}).lineTo({0, 0}).arcTo({10, 0}, 2.0).open();
    auto l2 = std::make_shared<Layer>(
        *layer(str("l2"), str("Locked"), {path("v6", {line({0, 9}, {50, 9})})}));
    l2->locked = true;
    p.sheets = {sheet(str("s1"), str("Front"),
                      {layer(str("l1"), str("Cut"),
                             {path("v1", {line({5, 6}, {105, 6})}), path("v2", {box(20), box(30)}),
                              hobel::test::group(str("v3"), {path("v4", {line({1, 1}, {2, 2})})}),
                              path("v5", {large})}),
                       l2})};
    return p;
}

struct Drawing {
    Session session{registry(), sample()};
    QJsonObject value;
    Error error{};

    // "accepted", or the code and the argument at fault.
    QString run(const char* name, const QJsonObject& args) {
        const auto reply = session.run(str(name), args, Author::Mcp);
        if (!reply) {
            error = reply.error();
            return error.code + u'@' + error.argument;
        }
        value = reply.value().value;
        const QStringList unsound = problems(session.project());
        return unsound.isEmpty() ? str("accepted") : unsound.join(u'\n');
    }
    QString draw(QJsonObject more = {}) {
        QJsonObject args{{str("on"), str("l1")},
                         {str("text"), str("Ab")},
                         {str("family"), str("Fake")},
                         {str("em"), 4},
                         {str("along"), str("v1")}};
        for (auto it = more.begin(); it != more.end(); ++it)
            args[it.key()] = it.value();
        return run("draw.curvetext", args);
    }
    QString change(QJsonObject args, const char* id = "v7") {
        args[str("object")] = str(id);
        return run("shape.curvetext", args);
    }
    const Path& pathOf(const char* id = "v7") const {
        return std::get<Path>(findObject(session.project(), str(id))->object->content);
    }
    const CurveTextShape& text(const char* id = "v7") const {
        return std::get<CurveTextShape>(pathOf(id).live);
    }
};

const io::WriterInfo kWriter{QStringLiteral("HobelCAM"), QStringLiteral("0.1.0")};

} // namespace

class TestCurveText : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        if (!QFontDatabase::families().contains(kFamily))
            QSKIP("DejaVu Sans is not installed");
    }

    // On a line it must be what plain text is, kerning, marks and gaps included.
    void onALine_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<double>("spacing");
        QTest::addColumn<TextAlign>("align");
        QTest::addColumn<double>("anchor"); // of the plain text, on a line of 200 mm
        QTest::newRow("left") << str("AVA To") << 0.0 << TextAlign::Left << 0.0;
        QTest::newRow("centre") << str("AVA To") << 0.0 << TextAlign::Center << 100.0;
        QTest::newRow("right") << str("AVA To") << 0.0 << TextAlign::Right << 200.0;
        QTest::newRow("spaced") << str("AVA To") << 0.3 << TextAlign::Center << 100.0;
        QTest::newRow("tight") << str("AVA") << -0.1 << TextAlign::Right << 200.0;
        QTest::newRow("Lithuanian") << str("ąžuolų") << 0.1 << TextAlign::Left << 0.0;
        QTest::newRow("combining") << str("a\u0328x") << 0.2 << TextAlign::Left << 0.0;
        QTest::newRow("spaces around") << str(" i ") << 0.2 << TextAlign::Right << 200.0;
        QTest::newRow("right to left") << str("אב ab") << 0.2 << TextAlign::Left << 0.0;
        QTest::newRow("joiner between") << str("A\u200DB") << 0.2 << TextAlign::Left << 0.0;
    }
    void onALine() {
        QFETCH(QString, text);
        QFETCH(double, spacing);
        QFETCH(TextAlign, align);
        QFETCH(double, anchor);
        TextShape straight = plain(text, align);
        straight.letterSpacing = spacing;
        const auto wanted = text::outlineOf(straight);
        QVERIFY(wanted);
        CurveTextShape shape = along(line({0, 0}, {200, 0}), text, align);
        shape.letterSpacing = spacing;
        const auto placed = [&](const Transform& place) {
            std::vector<Contour> all;
            for (const Contour& c : wanted.value())
                all.push_back(c.transformed(place));
            return all;
        };
        QCOMPARE(unlike(text::outlineAlong(shape), placed(Transform::translation({anchor, 0}))),
                 QString());
        // Below the line and moved on, on a line that goes up.
        shape.curve = line({7, -3}, {7, 197});
        shape.distance = -2.5;
        shape.offset = align == TextAlign::Right ? -4.0 : 4.0;
        const Transform up =
            geom::compose(Transform::translation({7, -3}),
                          geom::compose(Transform::rotationDegrees(90),
                                        Transform::translation({anchor + shape.offset, -2.5})));
        QCOMPARE(unlike(text::outlineAlong(shape), placed(up)), QString());
        // On its other side the text starts at its end.
        shape.side = CurveSide::Right;
        const Transform down =
            geom::compose(Transform::translation({7, 197}),
                          geom::compose(Transform::rotationDegrees(-90),
                                        Transform::translation({anchor + shape.offset, -2.5})));
        QCOMPARE(unlike(text::outlineAlong(shape), placed(down)), QString());
    }

    // Each with the middle of its advance on the curve, so none of them is bent.
    void onAnArc() {
        const double h = advanceOf(str("H"));
        const double i = advanceOf(str("I"));
        const double n = advanceOf(str("N"));
        QCOMPARE(advanceOf(str("HIN")), h + i + n); // no kerning, or this test means nothing
        const double from = 25 * std::numbers::pi - (h + i + n) / 2;

        CurveTextShape shape = along(halfCircle(), str("HIN"), TextAlign::Center);
        const auto stands = [&](double begin, double distance) {
            return standing({onHalfCircle("H", begin + h / 2, distance),
                             onHalfCircle("I", begin + h + i / 2, distance),
                             onHalfCircle("N", begin + h + i + n / 2, distance)});
        };
        QCOMPARE(unlike(text::outlineAlong(shape), stands(from, 0)), QString());
        // The letters spread out, but stay in their places along the curve.
        shape.distance = 20.0;
        QCOMPARE(unlike(text::outlineAlong(shape), stands(from, 20)), QString());
        shape.offset = 9.0;
        QCOMPARE(unlike(text::outlineAlong(shape), stands(from + 9, 20)), QString());
        shape.offset = 0.0;
        shape.align = TextAlign::Left;
        QCOMPARE(unlike(text::outlineAlong(shape), stands(0, 20)), QString());
        shape.align = TextAlign::Right;
        QCOMPARE(unlike(text::outlineAlong(shape), stands(50 * std::numbers::pi - h - i - n, 20)),
                 QString());

        // On the inside it reads the other way, turned round and not mirrored.
        shape.side = CurveSide::Right;
        shape.align = TextAlign::Left;
        shape.distance = 5.0;
        Stand first = onHalfCircle("H", 50 * std::numbers::pi - h / 2, -5);
        Stand second = onHalfCircle("I", 50 * std::numbers::pi - h - i / 2, -5);
        Stand third = onHalfCircle("N", 50 * std::numbers::pi - h - i - n / 2, -5);
        for (Stand* s : {&first, &second, &third})
            s->degrees += 180;
        QCOMPARE(unlike(text::outlineAlong(shape), standing({first, second, third})), QString());
    }

    void onACubic() {
        const Contour bow = *ContourBuilder({0, 0}).cubicTo({0, 50}, {100, 50}, {100, 0}).open();
        QCOMPARE(unlike(text::outlineAlong(along(bow, str("H"), TextAlign::Center)),
                        standing({{str("H"), {50, 37.5}, 0}})),
                 QString());
    }

    // It starts, is centred or ends at the start point, and goes round.
    void onAClosedCurve() {
        const double h = advanceOf(str("H"));
        // Clockwise, so that the letters stand outside and do not meet in a corner.
        const Contour turned =
            *ContourBuilder({0, 0}).lineTo({0, 40}).lineTo({40, 40}).lineTo({40, 0}).close();
        QCOMPARE(unlike(text::outlineAlong(along(turned, str("HH"), TextAlign::Center)),
                        standing({{str("H"), {h / 2, 0}, 180}, {str("H"), {0, h / 2}, 90}})),
                 QString());
        CurveTextShape shape = along(box(40), str("HH"));
        QCOMPARE(unlike(text::outlineAlong(shape),
                        standing({{str("H"), {h / 2, 0}, 0}, {str("H"), {h * 1.5, 0}, 0}})),
                 QString());
        shape.align = TextAlign::Right;
        QCOMPARE(unlike(text::outlineAlong(shape),
                        standing({{str("H"), {0, h * 1.5}, -90}, {str("H"), {0, h / 2}, -90}})),
                 QString());
        shape.offset = 160 * 3 + 40 + 2 * h; // three times round and one side
        QCOMPARE(unlike(text::outlineAlong(shape),
                        standing({{str("H"), {40, h / 2}, 90}, {str("H"), {40, h * 1.5}, 90}})),
                 QString());
        // Clockwise and outside.
        shape = along(box(40), str("HH"));
        shape.side = CurveSide::Right;
        shape.distance = 3;
        QCOMPARE(unlike(text::outlineAlong(shape),
                        standing({{str("H"), {-3, h / 2}, 90}, {str("H"), {-3, h * 1.5}, 90}})),
                 QString());
        // The segment that starts at a corner decides there.
        QCOMPARE(unlike(text::outlineAlong(along(box(40), str("H"), TextAlign::Center)),
                        standing({{str("H"), {0, 0}, 0}})),
                 QString());
    }

    void tooLong() {
        const QString word = str("HHHH");
        const double w = advanceOf(word);
        const auto refused = [&](const CurveTextShape& shape) {
            const auto made = text::outlineAlong(shape);
            return made ? QStringLiteral("accepted")
                        : made.error().code + u'@' + made.error().argument;
        };
        const auto number = [](const CurveTextShape& shape, const char* name) {
            const QJsonValue v = text::outlineAlong(shape).error().data.value(str(name));
            return v.isDouble() ? v.toDouble() : std::numeric_limits<double>::quiet_NaN();
        };
        const auto near = [](double a, double b) { return std::abs(a - b) < 1e-9; };

        CurveTextShape shape = along(line({0, 0}, {w, 0}), word);
        QCOMPARE(refused(shape), str("accepted"));
        shape.offset = 1.5;
        QCOMPARE(refused(shape), str("text_too_long@offset"));
        QVERIFY(near(number(shape, "width"), w) && near(number(shape, "length"), w));
        QVERIFY(near(number(shape, "before"), 0) && near(number(shape, "after"), 1.5));
        shape.offset = -1.5;
        QVERIFY(near(number(shape, "before"), 1.5) && near(number(shape, "after"), 0));
        shape = along(line({0, 0}, {w - 3, 0}), word, TextAlign::Center);
        QCOMPARE(refused(shape), str("text_too_long@em"));
        QVERIFY(near(number(shape, "before"), 1.5) && near(number(shape, "after"), 1.5));
        QVERIFY(near(number(shape, "length"), w - 3));

        // Round a closed one there are no ends, wherever it begins.
        shape = along(box(w / 4), word);
        shape.offset = 1000;
        QCOMPARE(refused(shape), str("accepted"));
        shape.curve = box(w / 4 - 0.01);
        QCOMPARE(refused(shape), str("text_too_long@em"));
        QVERIFY(near(number(shape, "length"), w - 0.04));
        QVERIFY(!text::outlineAlong(shape).error().data.contains(str("before")));
        QVERIFY(!text::outlineAlong(shape).error().data.contains(str("after")));
    }

    // One inside the line is not seen, and the letters behind it stand as without it.
    void softHyphens() {
        for (const double spacing : {0.0, 1.5}) {
            CurveTextShape shape = along(line({0, 0}, {200, 0}), str("HOHE"));
            shape.letterSpacing = spacing;
            const auto plain = text::outlineAlong(shape);
            QVERIFY(plain);
            const QChar hyphen(0xAD);
            for (const QString& word :
                 {str("HO") + hyphen + str("HE"), hyphen + str("HOHE"),
                  str("H") + hyphen + hyphen + str("OH") + hyphen + str("E")}) {
                shape.text = word;
                const auto made = text::outlineAlong(shape);
                QVERIFY2(made, qPrintable(word));
                QVERIFY2(made.value() == plain.value(), qPrintable(word));
            }
        }
    }

    // As in straight text: one letter as the font sets it, two once letters are moved apart.
    void ligatures() {
        CurveTextShape shape = along(line({0, 0}, {200, 0}), str("fi"));
        CurveTextShape apart = shape;
        apart.text = str("f") + QChar(0x200C) + str("i"); // the non-joiner forbids the ligature
        const auto one = text::outlineAlong(shape);
        const auto two = text::outlineAlong(apart);
        QVERIFY(one && two);
        if (one.value() == two.value())
            QSKIP("This DejaVu Sans has no ligature fi");
        for (const double spacing : {1.0, 0.001, -0.02}) {
            shape.letterSpacing = apart.letterSpacing = spacing;
            const auto made = text::outlineAlong(shape);
            const auto expected = text::outlineAlong(apart);
            QVERIFY(made && expected);
            QVERIFY2(made.value() == expected.value(), qPrintable(QString::number(spacing)));
        }
    }

    // Letters on top of each other are united, and that can be stopped anywhere.
    void givesUp() {
        CurveTextShape shape = along(line({0, 0}, {200, 0}), str("ROGROGROG"));
        shape.letterSpacing = -0.6;
        int all = 0;
        QVERIFY(text::outlineAlong(shape, [&] { return ++all > 0; }));
        QVERIFY(all > 20);
        for (int last = 0; last < all; last += all / 10) {
            int asked = 0;
            const auto made = text::outlineAlong(shape, [&] { return asked++ < last; });
            QVERIFY(!made);
            QCOMPARE(made.error().code, str("cancelled"));
        }
    }

    void refusedTexts() {
        const auto refused = [&](const auto& edit) {
            CurveTextShape shape = along(line({0, 0}, {100, 0}), str("H"));
            edit(shape);
            const auto made = text::outlineAlong(shape);
            return made ? QStringLiteral("accepted")
                        : made.error().code + u'@' + made.error().argument;
        };
        QCOMPARE(refused([](auto& s) { s.text = str("a\nb"); }), str("invalid_format@text"));
        QCOMPARE(refused([](auto& s) { s.family = str("No Such Font"); }),
                 str("font_not_found@family"));
        QCOMPARE(refused([](auto& s) { s.style = str("No Such Style"); }),
                 str("font_not_found@style"));
        QCOMPARE(refused([](auto& s) { s.text = str("a\U0010FFFD"); }),
                 str("letters_missing@text"));
        QCOMPARE(refused([](auto& s) { s.em = 0; }), str("out_of_range@em"));
        // So far out that numbers are too coarse. The font is not to blame.
        QCOMPARE(refused([](auto& s) { s.distance = 9.5e8; }), str("out_of_range@distance"));
        QCOMPARE(refused([](auto& s) { s.curve = line({1, 1}, {1, 1}); }), str("degenerate@along"));
    }

    // ---- Commands

    void draws() {
        Drawing d;
        const Contour before = d.pathOf("v1").contours.front();
        QCOMPARE(d.draw({{str("weight"), 700},
                         {str("align"), str("center")},
                         {str("letter_spacing"), 0.5},
                         {str("offset"), -3},
                         {str("side"), str("right")},
                         {str("distance"), 2}}),
                 str("accepted"));
        QCOMPARE(d.value.value(str("id")).toString(), str("v7"));
        CurveTextShape wanted{before};
        wanted.text = str("Ab");
        wanted.family = str("Fake");
        wanted.weight = 700;
        wanted.em = 4;
        wanted.align = TextAlign::Center;
        wanted.letterSpacing = 0.5;
        wanted.offset = -3;
        wanted.side = CurveSide::Right;
        wanted.distance = 2;
        QVERIFY(d.text() == wanted);
        QCOMPARE(d.pathOf().contours.front().start(), Vec2(5, 6));

        // Nothing links the two.
        QCOMPARE(d.run("arrange.delete", {{str("objects"), str("v1")}}), str("accepted"));
        QVERIFY(d.text() == wanted);

        QCOMPARE(d.run("query.get", {{str("object"), str("v7")}}), str("accepted"));
        const QJsonObject object = d.value.value(str("object")).toObject();
        QCOMPARE(object.value(str("kind")).toString(), str("curvetext"));
        const QJsonObject shape = object.value(str("shape")).toObject();
        const QJsonObject curve{{str("closed"), false}, {str("segments"), 1}, {str("length"), 100}};
        QCOMPARE(shape.value(str("curve")).toObject(), curve);
        QCOMPARE(shape.value(str("side")).toString(), str("right"));
        QCOMPARE(shape.value(str("offset")).toDouble(), -3.0);
        QCOMPARE(shape.value(str("distance")).toDouble(), 2.0);
        QCOMPARE(d.run("query.find", {{str("objects"), str("kind=curvetext")}}), str("accepted"));
    }

    void choosesACurve() {
        Drawing d;
        QCOMPARE(d.draw({{str("along"), str("v9")}}), str("not_found@along"));
        QCOMPARE(d.draw({{str("along"), str("v3")}}), str("not_a_path@along"));
        QCOMPARE(d.draw({{str("along"), str("v2")}}), str("missing_argument@contour"));
        QCOMPARE(d.draw({{str("along"), str("v2")}, {str("contour"), 2}}),
                 str("out_of_range@contour"));
        QCOMPARE(d.draw({{str("text"), str("a\nb")}}), str("invalid_format@text"));
        QCOMPARE(d.draw({{str("on"), str("l2")}}), str("locked@on"));
        QCOMPARE(d.draw({{str("em"), 0}}), str("out_of_range@em"));
        QCOMPARE(d.session.project().next.object, sample().next.object);

        QCOMPARE(d.draw({{str("along"), str("v2")}, {str("contour"), 1}}), str("accepted"));
        QVERIFY(d.text().curve == box(30));
        QCOMPARE(d.draw({{str("along"), str("v4")}}), str("accepted")); // in a group
        QVERIFY(d.text("v8").curve == line({1, 1}, {2, 2}));
        QCOMPARE(d.draw({{str("along"), str("v6")}}), str("accepted")); // on a locked layer
        QVERIFY(d.text("v9").curve == line({0, 9}, {50, 9}));
        // Without its empty piece, and in halves, as files have it.
        QCOMPARE(d.draw({{str("along"), str("v5")}}), str("accepted"));
        const auto& pieces = d.text("v10").curve.segments();
        QCOMPARE(pieces.size(), std::size_t(2));
        for (const geom::Segment& piece : pieces)
            QVERIFY(piece.kind() == geom::Segment::Kind::Arc && std::abs(piece.bulge()) < 1.0);
        QVERIFY(std::abs(d.text("v10").curve.length() - d.pathOf("v5").contours.front().length()) <
                1e-9);
    }

    void passesOnWhatTheFontSays() {
        Drawing d;
        QCOMPARE(d.draw({{str("family"), str("Other")}}), str("text_too_long@em"));
        QCOMPARE(d.error.data.value(str("width")).toDouble(), 12.5);
    }

    // It did fit, so the refusal names something that was given.
    void namesWhatMadeItTooLong() {
        Drawing d;
        QCOMPARE(d.draw(), str("accepted"));
        const QString family = str("family");
        const QString other = str("Other");
        QCOMPARE(d.change({{family, other}}), str("text_too_long@family"));
        QCOMPARE(d.change({{family, other}, {str("text"), str("Longer")}}),
                 str("text_too_long@text"));
        QCOMPARE(d.change({{family, other}, {str("em"), 50}}), str("text_too_long@em"));
        QCOMPARE(d.error.data.value(str("width")).toDouble(), 12.5);
    }

    void curvesOfManySegments() {
        const auto zigzag = [](int segments) {
            ContourBuilder made({0, 0});
            for (int i = 1; i <= segments; ++i)
                made.lineTo({double(i) / 100, double(i % 2)});
            return *made.open();
        };
        Project p = sample();
        auto front = std::make_shared<Sheet>(*p.sheets.front());
        auto cut = std::make_shared<Layer>(*front->layers.front());
        cut->objects = {path("v1", {zigzag(5000)}), path("v2", {zigzag(5001)})};
        front->layers.front() = cut;
        p.sheets.front() = front;
        Drawing d{Session{registry(), p}, {}, {}};
        QCOMPARE(d.draw({{str("along"), str("v2")}}), str("out_of_range@along"));
        QCOMPARE(d.draw(), str("accepted"));
    }

    void changes() {
        Drawing d;
        QCOMPARE(d.draw(), str("accepted"));
        CurveTextShape wanted = d.text();
        const auto becomes = [&](const char* name, const QJsonValue& value, const auto& edit) {
            edit(wanted);
            const QString done = d.change({{str(name), value}});
            return done != u"accepted" ? done : d.text() == wanted ? QString() : str("differs");
        };
        QCOMPARE(becomes("text", str("C"), [](auto& s) { s.text = str("C"); }), QString());
        QCOMPARE(becomes("style", str("Bold"), [](auto& s) { s.style = str("Bold"); }), QString());
        QCOMPARE(becomes("italic", true, [](auto& s) { s.italic = true, s.style.clear(); }),
                 QString());
        QCOMPARE(becomes("em", 6, [](auto& s) { s.em = 6; }), QString());
        QCOMPARE(d.pathOf().contours.front().bounds().max, Vec2(11, 12));
        QCOMPARE(becomes("align", str("right"), [](auto& s) { s.align = TextAlign::Right; }),
                 QString());
        QCOMPARE(becomes("letter_spacing", 1, [](auto& s) { s.letterSpacing = 1; }), QString());
        QCOMPARE(becomes("offset", -7, [](auto& s) { s.offset = -7; }), QString());
        QCOMPARE(becomes("side", str("right"), [](auto& s) { s.side = CurveSide::Right; }),
                 QString());
        QCOMPARE(becomes("distance", 3, [](auto& s) { s.distance = 3; }), QString());

        QCOMPARE(d.change({}).section(u'@', 0, 0), str("missing_argument"));
        QCOMPARE(d.change({{str("contour"), 0}}), str("missing_argument@along"));
        QCOMPARE(d.change({{str("contour"), 0}, {str("em"), 5}}), str("missing_argument@along"));
        QCOMPARE(d.change({{str("text"), str("a\nb")}}), str("invalid_format@text"));
        QCOMPARE(d.change({{str("em"), 5}}, "v1").section(u'@', 1), str("object"));
        QVERIFY(d.text() == wanted);
    }

    // The curve goes along with the text, and a new one is taken as it is on the sheet.
    void afterMoving() {
        Drawing d;
        QCOMPARE(d.draw(), str("accepted"));
        QCOMPARE(d.run("transform.rotate", {{str("objects"), str("v7")},
                                            {str("angle"), 90},
                                            {str("about"), QJsonArray{5, 6}}}),
                 str("accepted"));
        QVERIFY(d.text().curve == line({5, 6}, {105, 6}));
        QCOMPARE(d.change({{str("em"), 8}}), str("accepted"));
        QVERIFY(geom::distance(d.pathOf().contours.front().bounds().min, {-3, 6}) < 1e-9);
        QCOMPARE(d.change({{str("along"), str("v6")}}), str("accepted"));
        const Contour onSheet = d.text().curve.transformed(d.pathOf().matrix);
        QVERIFY(geom::distance(onSheet.start(), {0, 9}) < 1e-9);
        QVERIFY(geom::distance(onSheet.end(), {50, 9}) < 1e-9);
        QVERIFY(d.pathOf().matrix != Transform{});
    }

    // ---- Files

    void files_data() {
        QTest::addColumn<QJsonObject>("more");
        QTest::addColumn<QByteArray>("curve"); // in h:params
        QTest::newRow("line") << QJsonObject{} << QByteArray("{\"d\":\"M 5 6 L 105 6\"}");
        QTest::newRow("closed") << QJsonObject{{str("along"), str("v2")}, {str("contour"), 0}}
                                << QByteArray("{\"d\":\"M 0 0 L 20 0 L 20 20 L 0 20 L 0 0 Z\"}");
        QTest::newRow("arcs") << QJsonObject{{str("along"), str("v5")}} << QByteArray("bulges");
    }
    void files() {
        QFETCH(QJsonObject, more);
        QFETCH(QByteArray, curve);
        Drawing d;
        more[str("offset")] = 0.1;
        more[str("side")] = str("right");
        more[str("align")] = str("center");
        QCOMPARE(d.draw(more), str("accepted"));
        const auto written = io::hblEntries(d.session.project(), kWriter);
        QVERIFY2(!written.error, written.error ? qPrintable(written.error->message) : "");
        QByteArray svg;
        for (const io::ZipEntry& entry : written.entries)
            if (entry.name.endsWith(u"vectors.svg"))
                svg = entry.bytes;
        QVERIFY(svg.contains("h:kind=\"curvetext\""));
        QVERIFY2(svg.contains(curve.replace('"', "&quot;")), svg.constData());

        const io::HblRead read = io::readHbl(written.entries, kWriter);
        QVERIFY2(!read.error, read.error ? qPrintable(read.error->message) : "");
        QVERIFY(read.notes.empty() && !read.readOnly);
        const auto& back = std::get<Path>(findObject(read.project, str("v7"))->object->content);
        QVERIFY(std::get<CurveTextShape>(back.live) == d.text());

        // The recovery journal.
        const auto kept = io::projectFrom(io::projectBytes(d.session.project()));
        QVERIFY(kept && sameContent(*kept, d.session.project()));
        for (qsizetype size = 0; size < 200; ++size)
            QVERIFY(!io::projectFrom(io::projectBytes(d.session.project()).chopped(size + 1)));
    }
};

int main(int argc, char** argv) {
    // Letters need an application with fonts, but no screen.
    std::vector<char*> arguments(argv, argv + argc);
    char platform[] = "-platform";
    char offscreen[] = "offscreen";
    arguments.push_back(platform);
    arguments.push_back(offscreen);
    int count = static_cast<int>(arguments.size());
    QGuiApplication app(count, arguments.data());
    TestCurveText test;
    return QTest::qExec(&test, hobel::test::withOutput(QCoreApplication::arguments()));
}

#include "tst_curve_text.moc"
