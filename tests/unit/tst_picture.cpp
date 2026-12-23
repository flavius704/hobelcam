// SPDX-License-Identifier: EUPL-1.2
// Pictures of sheets, looked at in chosen places: whole images differ between versions of Qt
// and between fonts.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/shapes.h"
#include "render/picture.h"
#include "support/test_main.h"

#include <QElapsedTimer>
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
            QElapsedTimer timer;
            timer.start();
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
        project.sheets.clear();
        QVERIFY(render::previewOf(project, [] { return true; }).isEmpty());
    }
};

// Fonts need a QGuiApplication, and the tests must run without a display.
int main(int argc, char** argv) {
    std::vector<char*> arguments(argv, argv + argc);
    char platform[] = "-platform";
    char offscreen[] = "offscreen";
    arguments.push_back(platform);
    arguments.push_back(offscreen);
    int count = static_cast<int>(arguments.size());
    QGuiApplication app(count, arguments.data());
    if (!hobel::test::applyTestLocale())
        return 1;
    TestPicture test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_picture.moc"
