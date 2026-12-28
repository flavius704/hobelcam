// SPDX-License-Identifier: EUPL-1.2
// Pictures of sheets, looked at in chosen places: whole images differ between versions of Qt
// and between fonts.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "render/picture.h"
#include "support/test_main.h"
#include "support/work_timer.h"

#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using namespace hobel;
using namespace hobel::doc;
using geom::Vec2;
using hobel::test::group;
using hobel::test::layer;
using hobel::test::sheet;
using hobel::test::square;
using namespace Qt::StringLiterals;

namespace {

const Colour kRed{255, 0, 0};
const Colour kGreen{0, 160, 0};
const Colour kBlue{0, 0, 255};

struct Watch final : RunWatch {
    int stopAfter = 1000000;
    mutable int asked = 0;
    bool isCancelled() const override { return ++asked > stopAfter; }
    void progress(std::optional<double>, const QString&) override {}
    std::optional<Error> admit(const Reply&, const Project*) override { return std::nullopt; }
};

ObjectPtr path(const QString& id, std::vector<geom::Contour> contours) {
    Path made;
    made.contours = std::move(contours);
    return std::make_shared<const Object>(Object{id, std::move(made), {}});
}

ObjectPtr line(const QString& id, Vec2 from, Vec2 to) {
    return path(id, {*geom::ContourBuilder(from).lineTo(to).open()});
}

LayerPtr coloured(const QString& id, Colour colour, std::vector<ObjectPtr> objects,
                  bool isVisible = true) {
    auto made = std::make_shared<Layer>(*layer(id, id, std::move(objects)));
    made->colour = colour;
    made->visible = isVisible;
    return made;
}

Project projectOf(std::vector<LayerPtr> layers) {
    Project p = hobel::test::emptyProject();
    p.sheets = {sheet(u"s1"_s, u"Front"_s, std::move(layers))};
    p.next = {2, 100, 1000000};
    return p;
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        const auto noFiles = [](const CommandContext&, const QByteArray&,
                                const FileRequest&) -> Result<bool> {
            qFatal("No file was asked for");
        };
        if (!addViewCommands(made, render::drawSheet, noFiles))
            qFatal("The command does not fit");
        return made;
    }();
    return r;
}

struct Picture {
    QImage image;
    Vec2 min;
    Vec2 max;
    qint64 leftOut = 0;
    QByteArray png;

    // In the picture, by what the result says of its corners.
    QPointF at(Vec2 p) const {
        return {(p.x - min.x) / (max.x - min.x) * image.width(),
                (max.y - p.y) / (max.y - min.y) * image.height()};
    }
    double pixel() const { return (max.x - min.x) / image.width(); } // in mm
    QColor colour(Vec2 p) const {
        const QPointF q = at(p);
        const QPoint where(int(std::floor(q.x())), int(std::floor(q.y())));
        return image.rect().contains(where) ? image.pixelColor(where) : QColor();
    }
    // Whether something of that colour is drawn there, or at most a pixel beside it.
    bool has(Vec2 p, Colour colour) const {
        const QPointF q = at(p);
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                const QPoint where(int(std::floor(q.x())) + dx, int(std::floor(q.y())) + dy);
                if (image.rect().contains(where) && isLike(image.pixelColor(where), colour))
                    return true;
            }
        return false;
    }
    static bool isLike(const QColor& seen, Colour colour) {
        return std::abs(seen.red() - colour.red) < 90 &&
               std::abs(seen.green() - colour.green) < 90 &&
               std::abs(seen.blue() - colour.blue) < 90;
    }
};

Vec2 pointOf(const QJsonValue& value) {
    return {value.toArray().at(0).toDouble(), value.toArray().at(1).toDouble()};
}

std::optional<Picture> tryDraw(const Project& project, QJsonObject arguments,
                               RunWatch* watch = nullptr) {
    Session session(registry(), project);
    arguments.insert(u"sheet"_s, u"s1"_s);
    const auto reply = session.run(u"view.render"_s, arguments, Author::Mcp, 0, watch);
    if (!reply) {
        qWarning("%s", qPrintable(reply.error().code + u' ' + reply.error().message));
        return std::nullopt;
    }
    const QJsonObject value = reply.value().value;
    Picture p;
    p.png = QByteArray::fromBase64(value.value(u"image").toString().toLatin1());
    if (!p.image.loadFromData(p.png, "PNG"))
        return std::nullopt;
    if (p.image.width() != value.value(u"width").toInt() ||
        p.image.height() != value.value(u"height").toInt())
        return std::nullopt;
    p.min = pointOf(value.value(u"min"));
    p.max = pointOf(value.value(u"max"));
    p.leftOut = value.value(u"labels_left_out").toInteger();
    return p;
}

Picture drawn(const Project& project, const QJsonObject& arguments = {}) {
    auto made = tryDraw(project, arguments);
    if (!made)
        qFatal("There is no picture");
    return std::move(*made);
}

QJsonObject part(Vec2 min, Vec2 max, QJsonObject more = {}) {
    more.insert(u"min"_s, QJsonArray{min.x, min.y});
    more.insert(u"max"_s, QJsonArray{max.x, max.y});
    return more;
}

int differences(const QImage& a, const QImage& b, const QRect& within) {
    int count = 0;
    for (int y = within.top(); y <= within.bottom(); ++y)
        for (int x = within.left(); x <= within.right(); ++x)
            count += a.pixel(x, y) != b.pixel(x, y);
    return count;
}

// The first and last dark column of each number below the drawing.
std::vector<std::pair<int, int>> numbersBelow(const QImage& image) {
    std::vector<std::pair<int, int>> all;
    for (int x = 0; x < image.width(); ++x) {
        bool isDark = false;
        for (int y = image.height() - 14; y < image.height(); ++y)
            isDark = isDark || image.pixelColor(x, y).lightness() < 128;
        if (!isDark)
            continue;
        if (all.empty() || x - all.back().second > 8)
            all.emplace_back(x, x);
        all.back().second = x;
    }
    return all;
}

} // namespace

class TestPicture : public QObject {
    Q_OBJECT

private slots:
    void wholeSheet() {
        const Picture p =
            drawn(projectOf({coloured(u"l1"_s, kRed, {square(u"v1"_s, 100, 100, 50)})}));
        // 600 x 400 mm with 2 % of 600 around it.
        QCOMPARE(p.image.width(), 1024);
        QCOMPARE(p.image.height(), 696);
        QVERIFY(std::abs(p.min.x + 12) < 0.01 && std::abs(p.max.x - 612) < 0.01);
        QVERIFY(std::abs(p.min.y + 12) < 0.5 && std::abs(p.max.y - 412) < 0.5);
        for (const Vec2 at : {Vec2{100, 125}, {150, 125}, {125, 100}, {125, 150}})
            QVERIFY(p.has(at, kRed));
        // Lines, not areas.
        QCOMPARE(p.colour({125, 125}), QColor(Qt::white));
        QCOMPARE(p.colour({300, 300}), QColor(Qt::white));
        QCOMPARE(p.colour({595, 395}), QColor(Qt::white));
        // Beside the sheet it is not white, and its edge shows.
        for (const Vec2 at : {Vec2{-6, 200}, {606, 200}, {300, -6}, {300, 406}})
            QVERIFY(p.colour(at) != QColor(Qt::white));
        QVERIFY(p.colour({0, 200}).lightness() < p.colour({-6, 200}).lightness());
    }

    void yPointsUp() {
        const Picture p =
            drawn(projectOf({coloured(u"l1"_s, kRed, {line(u"v1"_s, {0, 300}, {600, 300})})}));
        QVERIFY(p.has({300, 300}, kRed));
        QVERIFY(!p.has({300, 100}, kRed));
        QVERIFY(p.at({300, 300}).y() < p.image.height() / 2.0);
    }

    void layers() {
        // Later layers lie on top of earlier ones, and hidden ones are not there.
        const auto across = [](const QString& id, double y) {
            return line(id, {100, y}, {500, y});
        };
        const Picture p = drawn(projectOf({
            coloured(u"l1"_s, kRed, {across(u"v1"_s, 100), across(u"v2"_s, 200)}),
            coloured(u"l2"_s, kBlue, {across(u"v3"_s, 200), across(u"v4"_s, 300)}),
            coloured(u"l3"_s, kGreen, {across(u"v5"_s, 100), across(u"v6"_s, 350)}, false),
        }));
        QVERIFY(p.has({300, 100}, kRed));
        QVERIFY(p.has({300, 200}, kBlue));
        QVERIFY(!p.has({300, 200}, kRed));
        QVERIFY(p.has({300, 300}, kBlue));
        QVERIFY(!p.has({300, 100}, kGreen));
        QCOMPARE(p.colour({300, 350}), QColor(Qt::white));
    }

    void groupsWithinGroups() {
        const Picture p = drawn(projectOf(
            {coloured(u"l1"_s, kRed,
                      {group(u"v1"_s, {square(u"v2"_s, 50, 50, 20),
                                       group(u"v3"_s, {square(u"v4"_s, 200, 200, 40)})})})}));
        QVERIFY(p.has({50, 60}, kRed));
        QVERIFY(p.has({200, 220}, kRed));
    }

    void curves_data() {
        QTest::addColumn<double>("radius");
        QTest::addColumn<int>("pixels");
        QTest::newRow("small") << 4.0 << 1024;
        QTest::newRow("middle") << 60.0 << 512;
        QTest::newRow("large") << 190.0 << 4096;
    }
    void curves() {
        QFETCH(const double, radius);
        QFETCH(const int, pixels);
        const Vec2 centre{300, 200};
        // An arc of three quarters, and the lower right quarter as a cubic.
        const double bulge = std::tan(270.0 / 4 * M_PI / 180);
        const auto arc = geom::ContourBuilder(centre + Vec2{radius, 0})
                             .arcTo(centre + Vec2{0, -radius}, bulge)
                             .open();
        const double k = 0.5522847498 * radius;
        const auto cubic = geom::ContourBuilder(centre + Vec2{0, -radius})
                               .cubicTo(centre + Vec2{k, -radius}, centre + Vec2{radius, -k},
                                        centre + Vec2{radius, 0})
                               .open();
        QVERIFY(arc && cubic);
        const Picture p = drawn(projectOf({coloured(u"l1"_s, kRed, {path(u"v1"_s, {*arc})}),
                                           coloured(u"l2"_s, kBlue, {path(u"v2"_s, {*cubic})})}),
                                {{u"pixels"_s, pixels}});
        const double off = 3.5 * p.pixel();
        for (int degrees = 3; degrees < 360; degrees += 6) {
            const double angle = degrees * M_PI / 180;
            const Vec2 way{std::cos(angle), std::sin(angle)};
            const Colour colour = degrees < 270 ? kRed : kBlue;
            QVERIFY2(p.has(centre + radius * way, colour), qPrintable(QString::number(degrees)));
            QCOMPARE(p.colour(centre + (radius + off) * way), QColor(Qt::white));
            QCOMPARE(p.colour(centre + (radius - off) * way), QColor(Qt::white));
        }
    }

    // A cubic whose ends and middle are on one line would look straight if only those counted.
    void curveThroughItsOwnChord() {
        const auto s =
            geom::ContourBuilder({100, 200}).cubicTo({200, 500}, {400, -100}, {500, 200}).open();
        const Picture p = drawn(projectOf({coloured(u"l1"_s, kRed, {path(u"v1"_s, {*s})})}));
        for (int n = 0; n <= 20; ++n)
            QVERIFY(p.has(s->segments().front().pointAt(n / 20.0), kRed));
        QVERIFY(!p.has({200, 200}, kRed));
    }

    // The corners in the result have to fit what is seen, or an agent reads wrong coordinates.
    void corners_data() {
        QTest::addColumn<QJsonObject>("arguments");
        QTest::newRow("part") << part({90, 90}, {170, 130});
        QTest::newRow("small picture") << part({90, 90}, {170, 130}, {{u"pixels"_s, 64}});
        QTest::newRow("upright") << part({80, 20}, {170, 390}, {{u"pixels"_s, 700}});
        QTest::newRow("grid") << part({90, 90}, {170, 130}, {{u"grid"_s, true}});
        QTest::newRow("upright, grid") << part({80, 20}, {170, 390}, {{u"grid"_s, true}});
        QTest::newRow("around") << QJsonObject{{u"around"_s, u"v1"_s}};
        QTest::newRow("around, grid") << QJsonObject{{u"around"_s, u"v1"_s}, {u"grid"_s, true}};
        QTest::newRow("far off") << part({-2000, -3000}, {900, 500}, {{u"pixels"_s, 2000}});
    }
    void corners() {
        QFETCH(const QJsonObject, arguments);
        const Picture p =
            drawn(projectOf({coloured(u"l1"_s, kRed, {square(u"v1"_s, 100, 100, 20)})}), arguments);
        const double scaleX = p.image.width() / (p.max.x - p.min.x);
        const double scaleY = p.image.height() / (p.max.y - p.min.y);
        QVERIFY(std::abs(scaleX / scaleY - 1) < 1e-9);
        // Where red begins and ends.
        QRect red;
        for (int y = 0; y < p.image.height(); ++y)
            for (int x = 0; x < p.image.width(); ++x)
                if (Picture::isLike(p.image.pixelColor(x, y), kRed))
                    red |= QRect(x, y, 1, 1);
        const QPointF topLeft = p.at({100, 120});
        const QPointF bottomRight = p.at({120, 100});
        QVERIFY(std::abs(red.left() + 0.5 - topLeft.x()) <= 1.3);
        QVERIFY(std::abs(red.top() + 0.5 - topLeft.y()) <= 1.3);
        QVERIFY(std::abs(red.right() + 0.5 - bottomRight.x()) <= 1.3);
        QVERIFY(std::abs(red.bottom() + 0.5 - bottomRight.y()) <= 1.3);
    }

    // The asked part is all in the picture, and a long strip is made higher, not a mere line.
    void shapes_data() {
        QTest::addColumn<Vec2>("size");
        QTest::addColumn<bool>("hasGrid");
        for (const bool hasGrid : {false, true})
            for (const Vec2 size : {Vec2{500, 100}, {100, 380}, {600, 1}, {1, 400}, {0.02, 0.02}})
                QTest::addRow("%g x %g%s", size.x, size.y, hasGrid ? ", grid" : "")
                    << size << hasGrid;
    }
    void shapes() {
        QFETCH(const Vec2, size);
        QFETCH(const bool, hasGrid);
        const Picture p = drawn(projectOf({coloured(u"l1"_s, kRed, {})}),
                                part({0, 0}, size, {{u"pixels"_s, 800}, {u"grid"_s, hasGrid}}));
        const double pixel = p.pixel();
        QCOMPARE(std::max(p.image.width(), p.image.height()), 800);
        QVERIFY(std::min(p.image.width(), p.image.height()) >= 99);
        QVERIFY(p.min.x <= pixel && p.min.y <= pixel);
        QVERIFY(p.max.x >= size.x - pixel && p.max.y >= size.y - pixel);
    }

    void farAway() {
        // Both ends a million metres from the sheet, and a circle that passes through it.
        const auto circle = geom::ellipseOutline({300 + 5e8, 200}, 5e8, 5e8);
        QVERIFY(circle);
        const Picture p = drawn(
            projectOf({coloured(u"l1"_s, kRed, {line(u"v1"_s, {-9e8, -9e8 + 50}, {9e8, 9e8 + 50})}),
                       coloured(u"l2"_s, kBlue, {path(u"v2"_s, {*circle})})}));
        for (const double x : {20.0, 100.0, 330.0})
            QVERIFY(p.has({x, x + 50}, kRed));
        QVERIFY(p.has({300, 100}, kBlue));
        QVERIFY(p.has({300, 380}, kBlue));
        QCOMPARE(p.colour({450, 100}), QColor(Qt::white));
    }

    void tinyObjectsAreDots() {
        const Project project =
            projectOf({coloured(u"l1"_s, kRed, {square(u"v1"_s, 300, 200, 0.001)}),
                       coloured(u"l2"_s, kBlue, {square(u"v2"_s, 100, 200, 0.001)}, false)});
        const Picture p = drawn(project);
        QVERIFY(p.has({300, 200}, kRed));
        QVERIFY(!p.has({100, 200}, kBlue));
    }

    // A dot is wider than a line, but what comes after it is not.
    void sizeOfDots() {
        const Picture p = drawn(projectOf(
            {coloured(u"l1"_s, kRed,
                      {square(u"v1"_s, 300, 200, 0.001), line(u"v2"_s, {100, 50}, {100, 350})})}));
        const auto columns = [&](Vec2 at) {
            int count = 0;
            for (int dx = -6; dx <= 6; ++dx)
                count += p.colour(at + Vec2{dx * p.pixel(), 0}) != QColor(Qt::white);
            return count;
        };
        const int ofTheLine = columns({100, 200});
        QVERIFY(ofTheLine >= 1 && ofTheLine <= 3);
        QVERIFY(columns({300, 200}) > ofTheLine);
    }

    // Leaves the picture at the right and comes back at the left.
    void outAndInAgain() {
        const auto outline = geom::ContourBuilder({150, 150})
                                 .lineTo({250, 150})
                                 .lineTo({250, 350})
                                 .lineTo({50, 350})
                                 .lineTo({50, 180})
                                 .lineTo({150, 180})
                                 .open();
        QVERIFY(outline);
        const Picture p = drawn(projectOf({coloured(u"l1"_s, kRed, {path(u"v1"_s, {*outline})})}),
                                part({100, 100}, {200, 200}));
        QVERIFY(p.has({180, 150}, kRed));
        QVERIFY(p.has({120, 180}, kRed));
        for (double x = 100.5; x < 200; x += 0.5)
            QVERIFY(!p.has({x, 165}, kRed));
    }

    // Both ends and the line between them are beside the picture.
    void curveThatReachesIn() {
        const auto curve =
            geom::ContourBuilder({50, 100}).cubicTo({200, 100}, {200, 200}, {50, 200}).open();
        QVERIFY(curve);
        const Picture p = drawn(projectOf({coloured(u"l1"_s, kRed, {path(u"v1"_s, {*curve})})}),
                                part({100, 100}, {200, 200}));
        QVERIFY(p.has({162.5, 150}, kRed));
    }

    // Millions of millions of pixels, which is more than Qt can do.
    void farAwayFromNearby() {
        const Picture p = drawn(projectOf({coloured(u"l1"_s, kRed,
                                                    {line(u"v1"_s, {300.5 - 9e8, 200.5 - 9e8},
                                                          {300.5 + 9e8, 200.5 + 9e8})})}),
                                part({300, 200}, {301, 201}));
        const Picture near =
            drawn(projectOf({coloured(u"l1"_s, kRed, {line(u"v1"_s, {299, 199}, {302, 202})})}),
                  part({300, 200}, {301, 201}));
        int count = 0;
        for (int y = 0; y < p.image.height(); ++y)
            for (int x = 0; x < p.image.width(); ++x)
                count += std::abs(p.image.pixelColor(x, y).green() -
                                  near.image.pixelColor(x, y).green()) > 40;
        QCOMPARE(count, 0);
    }

    void labels() {
        const Project project =
            projectOf({coloured(u"l1"_s, kRed,
                                {square(u"v1"_s, 100, 100, 50),
                                 group(u"v2"_s, {square(u"v3"_s, 300, 100, 50)}),
                                 square(u"v4"_s, 700, 700, 50)}),
                       coloured(u"l2"_s, kBlue, {square(u"v5"_s, 100, 300, 50)}, false)});
        const Picture without = drawn(project);
        const Picture with = drawn(project, {{u"labels"_s, true}});
        QCOMPARE(with.image.size(), without.image.size());
        QCOMPARE(with.leftOut, 0);
        QCOMPARE(without.leftOut, 0);
        const auto around = [&](Vec2 lower, Vec2 upper) {
            const QPoint topLeft = with.at({lower.x, upper.y}).toPoint();
            const QPoint bottomRight = with.at({upper.x, lower.y}).toPoint();
            return QRect(topLeft, bottomRight).adjusted(-40, -30, 40, 30);
        };
        const int first = differences(with.image, without.image, around({100, 100}, {150, 150}));
        const int second = differences(with.image, without.image, around({300, 100}, {350, 150}));
        QVERIFY(first > 10);
        QVERIFY(second > 10);
        // And nowhere else: none for hidden objects.
        QCOMPARE(first + second, differences(with.image, without.image, with.image.rect()));
    }

    void labelsWithoutRoom() {
        std::vector<ObjectPtr> many;
        for (int n = 0; n < 400; ++n)
            many.push_back(square(u"v%1"_s.arg(n + 1), 300 + n % 20, 200 + n / 20, 0.8));
        const Project project = projectOf({coloured(u"l1"_s, kRed, many)});
        const Picture all = drawn(project, {{u"labels"_s, true}});
        QVERIFY(all.leftOut > 300 && all.leftOut < 400);
        // A closer look has room for those that are in it.
        const Picture close =
            drawn(project, part({300, 200}, {301.9, 201.9}, {{u"labels"_s, true}}));
        QCOMPARE(close.leftOut, 0);
        QCOMPARE(drawn(project).leftOut, 0);
    }

    // The label of a large object of which only a part shows is in the picture, too.
    void labelOfWhatSurroundsThePicture() {
        const Project project =
            projectOf({coloured(u"l1"_s, kRed, {square(u"v1"_s, 100, 0, 390)})});
        const QJsonObject area = part({90, 100}, {290, 200});
        QJsonObject labelled = area;
        labelled.insert(u"labels"_s, true);
        const Picture with = drawn(project, labelled);
        const Picture without = drawn(project, area);
        QCOMPARE(with.leftOut, 0);
        QVERIFY(differences(with.image, without.image, with.image.rect()) > 10);
    }

    void grid() {
        const Project project = projectOf({coloured(u"l1"_s, kRed, {})});
        const Picture p = drawn(project, {{u"grid"_s, true}});
        // 1 mm is about 1.6 pixels, so that lines 50 mm apart are the closest with 70 pixels.
        const QColor onLine = p.colour({150, 175});
        QVERIFY(onLine != QColor(Qt::white));
        int lines = 0;
        for (int x = 25; x < 600; x += 50) {
            QCOMPARE(p.colour({double(x), 175}), QColor(Qt::white));
            const Vec2 at{x + 25.0, 175};
            bool isLine = false;
            for (int dx = -1; dx <= 1; ++dx)
                isLine = isLine || p.colour(at + Vec2{dx * p.pixel(), 0}) != QColor(Qt::white);
            lines += isLine;
        }
        QCOMPARE(lines, 12); // with the edge of the sheet
        // Numbers at the left and below, dark on white.
        const auto darkIn = [&](const QRect& where) {
            int count = 0;
            for (int y = where.top(); y <= where.bottom(); ++y)
                for (int x = where.left(); x <= where.right(); ++x)
                    count += p.image.pixelColor(x, y).lightness() < 100;
            return count;
        };
        const int height = p.image.height();
        const int at = int(p.at({300, 0}).x());
        QVERIFY(darkIn(QRect(at - 9, height - 14, 18, 13)) > 10);
        QCOMPARE(darkIn(QRect(int(p.at({325, 0}).x()) - 5, height - 13, 10, 12)), 0);
        QVERIFY(darkIn(QRect(1, int(p.at({0, 200}).y()) - 7, 20, 14)) > 10);
    }

    // Twenty, as ten is too close and fifty farther apart than needed.
    void stepsOfTwo() {
        const Picture p = drawn(projectOf({coloured(u"l1"_s, kRed, {})}),
                                part({100, 100}, {300, 300}, {{u"grid"_s, true}}));
        const auto isLine = [&](double x) {
            for (int dx = -1; dx <= 1; ++dx)
                if (p.colour(Vec2{x + dx * p.pixel(), 170}) != QColor(Qt::white))
                    return true;
            return false;
        };
        for (const double x : {140.0, 160.0, 220.0, 280.0})
            QVERIFY(isLine(x));
        for (const double x : {130.0, 150.0, 210.0, 250.0})
            QVERIFY(!isLine(x));
    }

    // Shorter numbers would be wrong, and longer ones take more room.
    void numbersWithFractions() {
        const auto roomForNumbers = [](Vec2 max) {
            const Picture p = drawn(projectOf({coloured(u"l1"_s, kRed, {})}),
                                    part({100, 100}, max, {{u"grid"_s, true}}));
            // The line beside them goes all the way up.
            for (int x = 0; x < p.image.width(); ++x) {
                bool isLine = true;
                for (int y = 0; y < p.image.height() / 2; ++y)
                    isLine = isLine && p.image.pixelColor(x, y).lightness() < 200;
                // What was asked for begins there, with a little room.
                if (isLine)
                    return std::abs(p.at({100, 100}).x() - x) < 0.05 * p.image.width() ? x : -2;
            }
            return -1;
        };
        const int whole = roomForNumbers({200, 200});
        QVERIFY(whole > 10);
        QVERIFY(roomForNumbers({101, 101}) >= whole + 8);
    }

    // What was asked for is in the middle of the room beside the numbers.
    void centredBesideTheNumbers() {
        const Picture p = drawn(projectOf({coloured(u"l1"_s, kRed, {})}),
                                part({100, 100}, {200, 200}, {{u"grid"_s, true}}));
        const double before = p.at({100, 100}).x();
        const double after = p.image.width() - p.at({200, 200}).x();
        // The numbers have three digits, and nothing else is on that side.
        QVERIFY(before - after > 15);
        QVERIFY(before - after < 60);
    }

    void longNumbersStayApart() {
        for (int pixels = 400; pixels <= 1000; pixels += 50) {
            const Picture p = drawn(projectOf({coloured(u"l1"_s, kRed, {})}),
                                    part({9e8, 9e8}, {9e8 + 0.02, 9e8 + 0.02},
                                         {{u"grid"_s, true}, {u"pixels"_s, pixels}}));
            const auto numbers = numbersBelow(p.image);
#ifdef Q_OS_WIN
            // With the wider font of that system none fits whole into a small picture.
            if (pixels < 600 && numbers.empty())
                continue;
#endif
            QVERIFY2(!numbers.empty(), qPrintable(QString::number(pixels)));
            for (const auto& [first, last] : numbers)
                QVERIFY2(last - first < 130, qPrintable(QString::number(pixels)));
        }
    }

    // One that would be cut off by the side of the picture is left out.
    void numbersAreWhole() {
        for (int shift = 0; shift < 40; ++shift) {
            const double x = 1234000.0 + 5.0 * shift;
            const Picture p = drawn(projectOf({coloured(u"l1"_s, kRed, {})}),
                                    part({x, 5.0 * shift}, {x + 900, 5.0 * shift + 900},
                                         {{u"grid"_s, true}, {u"pixels"_s, 500}}));
            // Those at the left are all as high as each other.
            std::vector<int> heights;
            for (int y = 0, height = 0; y < p.image.height() - 20; ++y) {
                bool isDark = false;
                for (int column = 0; column < 20; ++column)
                    isDark = isDark || p.image.pixelColor(column, y).lightness() < 128;
                height = isDark ? height + 1 : 0;
                if (height == 1)
                    heights.push_back(1);
                else if (isDark)
                    heights.back() = height;
            }
            QVERIFY(heights.size() > 2);
            QVERIFY2(heights.front() >= heights[1] - 1, qPrintable(QString::number(shift)));
            const auto numbers = numbersBelow(p.image);
            QVERIFY(!numbers.empty());
            QVERIFY2(numbers.front().first > 0 && numbers.back().second < p.image.width() - 1,
                     qPrintable(QString::number(shift)));
            // They are as long as each other, up to the width of a digit 1.
            for (const auto& [first, last] : numbers)
                QVERIFY(last - first > 35);
        }
    }

    // The same for those at the left, when they have no room.
    // Much wider ones below than beside the drawing, so that half of one does not fit there.
    void firstNumberBelowIsWhole() {
        for (const double from : {123456001.0, 123456000.99, 123456000.9}) {
            const Picture p =
                drawn(projectOf({coloured(u"l1"_s, kRed, {})}),
                      part({from, 0}, {from + 9, 9}, {{u"grid"_s, true}, {u"pixels"_s, 1024}}));
            const auto numbers = numbersBelow(p.image);
            QVERIFY(!numbers.empty());
            QVERIFY2(numbers.front().first > 0, qPrintable(QString::number(from, 'f', 2)));
        }
    }

    void noLabelsForWhatNumbersHide() {
        const Project project = projectOf({coloured(u"l1"_s, kRed, {square(u"v1"_s, 98, 150, 1)})});
        const auto shown = [&](bool labels) {
            return drawn(project,
                         part({100, 100}, {200, 200}, {{u"grid"_s, true}, {u"labels"_s, labels}}));
        };
        const Picture p = shown(true);
        QVERIFY(p.min.x < 98);
        QCOMPARE(p.leftOut, 0);
        QVERIFY(p.image == shown(false).image);
    }

    void numbersWithoutRoom() {
        for (int pixels = 64; pixels <= 200; pixels += 4) {
            const Picture p = drawn(projectOf({coloured(u"l1"_s, kRed, {})}),
                                    part({9e8, 9e8}, {9e8 + 0.02, 9e8 + 0.02},
                                         {{u"grid"_s, true}, {u"pixels"_s, pixels}}));
            // They leave half of the picture for the drawing.
            QVERIFY2(0.02 / p.pixel() > pixels / 2.0 - 1.0, qPrintable(QString::number(pixels)));
            for (int y = 0; y < p.image.height() - 20; ++y)
                QVERIFY2(p.image.pixelColor(0, y).lightness() >= 128,
                         qPrintable(QString::number(pixels)));
        }
    }

    void aroundSomethingTiny() {
        const Picture p = drawn(
            projectOf({coloured(u"l1"_s, kRed, {line(u"v1"_s, {100, 100}, {100.00001, 100})})}),
            {{u"around"_s, u"v1"_s}});
        QVERIFY(p.max.x - p.min.x >= 0.01 && p.max.y - p.min.y >= 0.01);
        QVERIFY(p.has({100, 100}, kRed));
    }

    void zeroHasNoSign() {
        const Picture p = drawn(projectOf({coloured(u"l1"_s, kRed, {})}),
                                part({-20, -20}, {180, 180}, {{u"grid"_s, true}}));
        const double zero = p.at({0, 0}).x();
        bool isFound = false;
        for (const auto& [first, last] : numbersBelow(p.image)) {
            if (first > zero + 5 || last < zero - 5)
                continue;
            isFound = true;
            QVERIFY(last - first < 9);
        }
        QVERIFY(isFound);
    }

    // There, the halves of a curve soon have the same ends as the whole.
    void curveBetweenTheLastDigits() {
        const double far = 9e8;
        const Picture p = drawn(
            projectOf({coloured(
                u"l1"_s, kRed,
                {path(u"v1"_s, {*geom::ContourBuilder({far, far})
                                     .cubicTo({far + 0.013, far + 0.001},
                                              {far - 0.003, far + 0.009}, {far + 0.01, far + 0.01})
                                     .open()})})}),
            part({far, far}, {far + 0.01, far + 0.01}, {{u"pixels"_s, 4096}}));
        QVERIFY(!p.image.isNull());
    }

    void gridHidesNothingOfTheDrawing() {
        const Project project =
            projectOf({coloured(u"l1"_s, kRed, {line(u"v1"_s, {100, 50}, {100, 350})})});
        const Picture p = drawn(project, {{u"grid"_s, true}});
        for (const double y : {60.0, 100.0, 200.0, 340.0})
            QVERIFY(p.has({100, y}, kRed));
    }

    // Where the numbers of a grid would need thousands of digits or lines.
    void gridInOddPlaces_data() {
        QTest::addColumn<Vec2>("min");
        QTest::addColumn<Vec2>("max");
        QTest::newRow("all there can be") << Vec2{-1e9, -1e9} << Vec2{1e9, 1e9};
        QTest::newRow("tiny, far off") << Vec2{9e8, 9e8} << Vec2{9e8 + 0.02, 9e8 + 0.02};
        QTest::newRow("tiny") << Vec2{100, 100} << Vec2{100.02, 100.01};
        QTest::newRow("strip") << Vec2{0, 0} << Vec2{1e9, 0.01};
    }
    void gridInOddPlaces() {
        QFETCH(const Vec2, min);
        QFETCH(const Vec2, max);
        for (const int pixels : {64, 1024}) {
            hobel::test::WorkTimer timer;
            const Picture p = drawn(
                projectOf({coloured(u"l1"_s, kRed, {square(u"v1"_s, 0, 0)})}),
                part(min, max, {{u"grid"_s, true}, {u"labels"_s, true}, {u"pixels"_s, pixels}}));
            QCOMPARE(std::max(p.image.width(), p.image.height()), pixels);
            QVERIFY(timer.elapsed() < 5000);
        }
    }

    // As an agent may want to know whether something changed, and as commands run on a thread
    // of their own.
    void sameEverywhere() {
        const Project project = projectOf(
            {coloured(u"l1"_s, kRed, {square(u"v1"_s, 100, 100, 50), square(u"v2"_s, 9, 9, 3)})});
        const QJsonObject all{{u"grid"_s, true}, {u"labels"_s, true}};
        const Picture here = drawn(project, all);
        QByteArray made[2];
        std::vector<std::unique_ptr<QThread>> threads;
        for (QByteArray& png : made)
            threads
                .emplace_back(
                    QThread::create([&png, &project, &all] { png = drawn(project, all).png; }))
                ->start();
        for (const auto& thread : threads)
            QVERIFY(thread->wait());
        QVERIFY(made[0] == here.png && made[1] == here.png);
    }

    void stops() {
        std::vector<ObjectPtr> many;
        for (int n = 0; n < 20000; ++n)
            many.push_back(square(u"v%1"_s.arg(n + 1), n % 200, n / 200.0, 0.8));
        const Project project = projectOf({coloured(u"l1"_s, kRed, many)});
        Watch watch;
        watch.stopAfter = 0;
        Session session(registry(), project);
        const auto reply =
            session.run(u"view.render"_s, {{u"sheet"_s, u"s1"_s}}, Author::Mcp, 0, &watch);
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, CommandContext::cancelled().code);
    }

    void stopsWithinAnObject() {
        geom::ContourBuilder zigzag({0, 0});
        for (int n = 1; n <= 6000; ++n)
            zigzag.lineTo({n / 12.0, n % 2 * 300.0});
        const Project project =
            projectOf({coloured(u"l1"_s, kRed, {path(u"v1"_s, {*zigzag.open()})})});
        const auto noFiles = [](const CommandContext&, const QByteArray&,
                                const FileRequest&) -> Result<bool> { return true; };
        const auto timeWith = [&](int mostMs) {
            Registry limited;
            const auto painter = [mostMs](const CommandContext& context, const Sheet& sheet,
                                          PictureRequest request) {
                request.mostMs = mostMs;
                return render::drawSheet(context, sheet, request);
            };
            if (!addViewCommands(limited, painter, noFiles))
                qFatal("The command does not fit");
            Session session(limited, project);
            hobel::test::WorkTimer timer;
            const auto reply = session.run(u"view.render"_s, {{u"sheet"_s, u"s1"_s}}, Author::Mcp);
            const qint64 elapsed = timer.elapsed();
            return std::pair(bool(reply), elapsed);
        };
        const auto [isWhole, whole] = timeWith(1000000);
        const auto [isStopped, stopped] = timeWith(1);
        QVERIFY(isWhole);
        QVERIFY(!isStopped);
        qInfo("%lld ms, stopped after %lld ms", whole, stopped);
        QVERIFY(stopped < whole / 2);
    }

    void takesNoLongerThanAllowed() {
        std::vector<ObjectPtr> many;
        for (int n = 0; n < 40000; ++n)
            many.push_back(square(u"v%1"_s.arg(n + 1), n % 200, n / 200.0, 0.8));
        const Project project = projectOf({coloured(u"l1"_s, kRed, many)});
        Registry hurried;
        const auto painter = [](const CommandContext& context, const Sheet& sheet,
                                PictureRequest request) {
            request.mostMs = 60;
            return render::drawSheet(context, sheet, request);
        };
        const auto noFiles = [](const CommandContext&, const QByteArray&,
                                const FileRequest&) -> Result<bool> { return true; };
        QVERIFY(addViewCommands(hurried, painter, noFiles));
        Session session(hurried, project);
        const auto reply = session.run(
            u"view.render"_s, {{u"sheet"_s, u"s1"_s}, {u"pixels"_s, 4096}, {u"labels"_s, true}},
            Author::Mcp);
        QVERIFY(!reply);
        QCOMPARE(reply.error().code, u"limit"_s);
    }

    void preview() {
        Project project =
            projectOf({coloured(u"l1"_s, kRed, {line(u"v1"_s, {0, 200}, {600, 200})})});
        project.sheets.push_back(sheet(u"s2"_s, u"Back"_s, {layer(u"l9"_s, u"Other"_s)}));
        QImage image;
        QVERIFY(image.loadFromData(render::previewOf(project, [] { return true; }), "PNG"));
        QCOMPARE(image.size(), QSize(256, 171));
        QVERIFY(Picture::isLike(image.pixelColor(128, 85), kRed) ||
                Picture::isLike(image.pixelColor(128, 86), kRed));
        QCOMPARE(image.pixelColor(128, 40), QColor(Qt::white));

        QVERIFY(render::previewOf(project, [] { return false; }).isEmpty());
        std::vector<ObjectPtr> many;
        for (int n = 0; n < 40000; ++n)
            many.push_back(square(u"v%1"_s.arg(n + 10), n % 200, n / 200.0, 0.8));
        QVERIFY(render::previewOf(
                    projectOf({coloured(u"l1"_s, kRed, many)}), [] { return true; }, 1)
                    .isEmpty());
        // Nor half of a single object.
        std::vector<geom::Contour> parts;
        for (int n = 0; n < 100000; ++n)
            parts.push_back(*geom::rectangleOutline({n % 200 * 1.0, n / 500.0}, 0.8, 0.8, 0.2));
        QVERIFY(render::previewOf(
                    projectOf({coloured(u"l1"_s, kRed, {path(u"v1"_s, std::move(parts))})}),
                    [] { return true; }, 1)
                    .isEmpty());
        project.sheets.clear();
        QVERIFY(render::previewOf(project, [] { return true; }).isEmpty());
    }
};

// Fonts need a QGuiApplication, and the tests must run without a display.
int main(int argc, char** argv) {
    std::vector<char*> arguments(argv, argv + argc);
    char platform[] = "-platform";
#ifdef Q_OS_WIN
    char name[] = "windows"; // as hobel does, for the fonts
#else
    char name[] = "offscreen";
#endif
    arguments.push_back(platform);
    arguments.push_back(name);
    int count = static_cast<int>(arguments.size());
    QGuiApplication app(count, arguments.data());
    if (!hobel::test::applyTestLocale())
        return 1;
    TestPicture test;
    return QTest::qExec(&test, hobel::test::withOutput(QCoreApplication::arguments()));
}

#include "tst_picture.moc"
