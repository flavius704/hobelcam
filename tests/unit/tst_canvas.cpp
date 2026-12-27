// SPDX-License-Identifier: EUPL-1.2
// Camera, painter, canvas and the numbers people type.
#include "geom/shapes.h"
#include "shell/camera.h"
#include "shell/canvas.h"
#include "shell/new_project_dialog.h"
#include "shell/number_text.h"
#include "support/widget_test_main.h"

#include <QElapsedTimer>
#include <QFocusEvent>
#include <QImage>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QSignalSpy>
#include <QTest>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <vector>

using namespace hobel;
using namespace hobel::shell;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

geom::Contour box(geom::Vec2 corner, double width, double height) {
    return *geom::ContourBuilder(corner)
                .lineTo({corner.x + width, corner.y})
                .lineTo({corner.x + width, corner.y + height})
                .lineTo({corner.x, corner.y + height})
                .close();
}

proto::DrawablePtr drawable(const char* id, geom::Contour contour) {
    auto made = std::make_shared<proto::Drawable>();
    made->id = str(id);
    made->contours.push_back(std::move(contour));
    return made;
}

// Two sheets of 200 x 100 mm. The first has a red box from (50, 20), 100 x 60 mm, and a hidden
// layer with a blue one around it.
std::shared_ptr<proto::View> sample() {
    auto view = std::make_shared<proto::View>();
    view->revision = 1;
    for (const char* id : {"s1", "s2"}) {
        proto::ViewSheet sheet;
        sheet.id = str(id);
        sheet.size = {200.0, 100.0};
        view->sheets.push_back(sheet);
    }
    proto::ViewLayer shown;
    shown.id = str("l1");
    shown.colour = {255, 0, 0};
    shown.drawables.push_back(drawable("v1", box({50, 20}, 100, 60)));
    proto::ViewLayer hidden;
    hidden.id = str("l2");
    hidden.colour = {0, 0, 255};
    hidden.visible = false;
    hidden.drawables.push_back(drawable("v2", box({20, 10}, 160, 80)));
    view->sheets[0].layers = {shown, hidden};
    return view;
}

QImage paint(SheetPainter& painter, const Camera& camera, QSize size, double ratio = 1.0) {
    QImage image(size * ratio, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(ratio);
    image.fill(Qt::white);
    QPainter to(&image);
    painter.paint(to, camera, QRectF(QPointF(), size), std::atomic<bool>{false});
    return image;
}

bool isRed(QColor c) {
    return c.red() > 200 && c.green() < 160 && c.blue() < 160;
}

// Whether there is something red within a pixel of this place.
bool hasRed(const QImage& image, QPointF at) {
    const QPoint middle = (at * image.devicePixelRatio()).toPoint();
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            if (image.rect().contains(middle + QPoint(x, y)) &&
                isRed(image.pixelColor(middle + QPoint(x, y))))
                return true;
    return false;
}

int inked(const QImage& image) {
    int n = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            n += image.pixelColor(x, y) != QColor(Qt::white);
    return n;
}

bool isNear(geom::Vec2 a, geom::Vec2 b) {
    return std::hypot(a.x - b.x, a.y - b.y) < 1e-9;
}

void turnWheel(Canvas& canvas, QPointF at, int notches) {
    QWheelEvent event(at, canvas.mapToGlobal(at), {}, {0, 120 * notches}, Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&canvas, &event);
}

// A canvas with someone behind it who does at once what it asks.
struct Desk {
    Canvas canvas;
    std::shared_ptr<proto::View> view;
    SelectionPtr selection = std::make_shared<IdSet>();
    QStringList asked;
    bool obeys = true;

    explicit Desk(std::shared_ptr<proto::View> shown) : view(std::move(shown)) {
        canvas.resize(848, 448);
        QObject::connect(&canvas, &Canvas::gestureBegan, [this] { asked << str("begin"); });
        QObject::connect(&canvas, &Canvas::gestureEnded, [this] { asked << str("end"); });
        QObject::connect(&canvas, &Canvas::selectAsked, [this](std::vector<doc::Id> ids) {
            asked << str("select ") + text(ids);
            selection = std::make_shared<IdSet>(ids.begin(), ids.end());
            show();
        });
        QObject::connect(&canvas, &Canvas::moveAsked,
                         [this](std::vector<doc::Id> ids, geom::Vec2 by) {
                             asked << str("move %1 by %2 %3").arg(text(ids)).arg(by.x).arg(by.y);
                             if (obeys)
                                 move(ids, by);
                         });
        QObject::connect(&canvas, &Canvas::removeAsked,
                         [this](std::vector<doc::Id> ids) { asked << str("remove ") + text(ids); });
        show();
        canvas.QWidget::show();
    }
    void show() { canvas.show(view, str("s1"), selection); }
    void move(const std::vector<doc::Id>& ids, geom::Vec2 by) {
        view = std::make_shared<proto::View>(*view);
        for (auto& layer : view->sheets[0].layers)
            for (auto& one : layer.drawables)
                if (std::ranges::count(ids, one->id) > 0) {
                    auto moved = std::make_shared<proto::Drawable>(*one);
                    for (auto& contour : moved->contours)
                        contour = contour.transformed(geom::Transform::translation(by));
                    one = moved;
                }
        show();
    }
    static QString text(std::vector<doc::Id> ids) {
        std::ranges::sort(ids);
        return QStringList(ids.begin(), ids.end()).join(u'+');
    }
    // What was asked since the last time, without the ends of gestures.
    QStringList take() {
        QStringList taken = std::exchange(asked, {});
        // Always in pairs, and nothing but selections and deletions outside of them.
        int depth = 0;
        for (const QString& one : taken) {
            depth += one == u"begin" ? 1 : one == u"end" ? -1 : 0;
            if (depth < 0 || depth > 1 || (one.startsWith(u"move") && depth != 1))
                return {str("not within a gesture")};
        }
        taken.removeAll(str("begin"));
        taken.removeAll(str("end"));
        return taken;
    }
    QPoint at(geom::Vec2 point) const { return canvas.camera().toCanvas(point).toPoint(); }
    void click(geom::Vec2 point, Qt::KeyboardModifiers keys = {}) {
        QTest::mouseClick(&canvas, Qt::LeftButton, keys, at(point));
    }
    void press(geom::Vec2 point, Qt::KeyboardModifiers keys = {}) {
        QTest::mousePress(&canvas, Qt::LeftButton, keys, at(point));
    }
    void go(geom::Vec2 point) { QTest::mouseMove(&canvas, at(point)); }
    void release(geom::Vec2 point) { QTest::mouseRelease(&canvas, Qt::LeftButton, {}, at(point)); }
    void drag(geom::Vec2 from, geom::Vec2 to, Qt::KeyboardModifiers keys = {}) {
        press(from, keys);
        go({(from.x + to.x) / 2, (from.y + to.y) / 2});
        go(to);
        release(to);
    }
    QStringList chosen() const {
        QStringList ids(selection->begin(), selection->end());
        ids.sort();
        return ids;
    }
};

bool isMark(QColor c) {
    return c.blue() > 200 && c.red() < 120;
}

bool hasMark(const QImage& image, QPointF at) {
    const QPoint middle = (at * image.devicePixelRatio()).toPoint();
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            if (image.rect().contains(middle + QPoint(x, y)) &&
                isMark(image.pixelColor(middle + QPoint(x, y))))
                return true;
    return false;
}

// The box of sample(), v1, at 4 pixels in a mm, and beside it v3 from (10, 10), 20 x 20 mm, and
// v4 from (170, 70), 10 x 10 mm. v5 is on a locked layer, from (10, 70), 20 x 20 mm.
std::shared_ptr<proto::View> several() {
    auto view = sample();
    auto& layers = view->sheets[0].layers;
    layers[0].drawables.push_back(drawable("v3", box({10, 10}, 20, 20)));
    layers[0].drawables.push_back(drawable("v4", box({170, 70}, 10, 10)));
    proto::ViewLayer locked;
    locked.id = str("l3");
    locked.colour = {255, 0, 0};
    locked.locked = true;
    locked.drawables.push_back(drawable("v5", box({10, 70}, 20, 20)));
    layers.push_back(locked);
    return view;
}

// A tool in the hand of someone at the desk, and what is asked of the host with it.
struct Pen {
    std::shared_ptr<QStringList> asked = std::make_shared<QStringList>();
    int last = 0;

    Pen(Desk& desk, DrawTool::Shape shape) {
        const auto tools = drawTools();
        const DrawTool* tool = shape == DrawTool::Shape::CurveText
                                   ? &textTool(true)
                                   : &*std::ranges::find(tools, shape, &DrawTool::shape);
        std::vector<double> numbers;
        for (const PathField& field : tool->fields)
            numbers.push_back(field.usual);
        desk.canvas.setDrawTool(tool, numbers);
        QObject::connect(&desk.canvas, &Canvas::drawAsked, &desk.canvas,
                         [this](const DrawCall& call, int number) {
                             last = number;
                             *asked << text(call);
                         });
    }
    Pen(const Pen&) = delete;
    Pen& operator=(const Pen&) = delete;
    // With the frame around it.
    static QString text(const DrawCall& call) {
        const auto rounded = [](double v) { return std::round(v * 100.0) / 100.0; };
        geom::Bounds all;
        if (call.outline)
            all = call.outline->bounds();
        if (call.letters) {
            all = call.letters->letters->bounds;
            all.min = all.min + call.letters->at;
            all.max = all.max + call.letters->at;
        }
        return str("%1 %2,%3 %4,%5%6")
            .arg(call.command)
            .arg(rounded(all.min.x))
            .arg(rounded(all.min.y))
            .arg(rounded(all.max.x))
            .arg(rounded(all.max.y))
            .arg(call.args.value(str("closed")).toBool() ? str(" closed") : QString());
    }
    QStringList take() const { return std::exchange(*asked, {}); }
};

} // namespace

class CanvasTest : public QObject {
    Q_OBJECT

private slots:
    // ---- Camera

    void fits() {
        Camera camera;
        camera.fit({200, 100}, {848, 1000});
        QCOMPARE(camera.scale(), 4.0);
        QCOMPARE(camera.toCanvas({0, 0}), QPointF(24, 700));
        QCOMPARE(camera.toCanvas({200, 100}), QPointF(824, 300));
        QVERIFY(isNear(camera.toSheet({24, 700}), {0, 0}));
        QCOMPARE(camera.transform().map(QPointF(200, 100)), camera.toCanvas({200, 100}));
        // The largest and the smallest sheet in a window without room.
        for (const double side : {doc::kLargestDimension, 1e-3}) {
            camera.fit({side, side}, {1, 1});
            QVERIFY(std::isfinite(camera.scale()) && camera.scale() > 0.0);
        }
    }

    void fitsAnArea() {
        geom::Bounds area;
        area.include(geom::Vec2{1000, -50});
        area.include(geom::Vec2{1200, 50});
        Camera camera;
        camera.fitArea(area, {848, 1000});
        QCOMPARE(camera.scale(), 4.0);
        QCOMPARE(camera.toCanvas({1000, -50}), QPointF(24, 700));
        QCOMPARE(camera.toCanvas({1200, 50}), QPointF(824, 300));
        // A line and a point.
        geom::Bounds flat;
        flat.include(geom::Vec2{7, 5});
        camera.fitArea(flat, {848, 1000});
        QVERIFY(std::isfinite(camera.scale()) && isNear(camera.toSheet({424, 500}), {7, 5}));
        flat.include(geom::Vec2{207, 5});
        camera.fitArea(flat, {848, 1000});
        QCOMPARE(camera.scale(), 4.0);
    }

    void reveals() {
        Canvas canvas;
        canvas.resize(848, 448);
        canvas.show(sample(), str("s1"));
        canvas.QWidget::show();
        const auto area = [](geom::Vec2 low, geom::Vec2 high) {
            geom::Bounds bounds;
            bounds.include(low);
            bounds.include(high);
            return bounds;
        };
        const Camera before = canvas.camera();
        canvas.reveal({});
        canvas.reveal(area({10, 10}, {190, 90}));
        QVERIFY(canvas.camera() == before);
        // On each side a little is not to be seen.
        for (const geom::Bounds& hidden : {area({-50, 10}, {20, 20}), area({180, 10}, {250, 20}),
                                           area({10, -50}, {20, 20}), area({10, 80}, {20, 150})}) {
            canvas.fitSheet();
            QVERIFY(canvas.camera() == before);
            canvas.reveal(hidden);
            QVERIFY(canvas.camera() != before);
            const QRectF seen = QRectF(canvas.camera().toCanvas({hidden.min.x, hidden.max.y}),
                                       canvas.camera().toCanvas({hidden.max.x, hidden.min.y}));
            QVERIFY(QRectF(canvas.rect()).contains(seen));
        }
    }

    void showsPlaces() {
        Canvas canvas;
        canvas.resize(848, 448);
        canvas.show(sample(), str("s1"));
        canvas.QWidget::show();
        const Camera before = canvas.camera();
        // The colour of the circle, which nothing else here has.
        const auto isCircled = [&](geom::Vec2 place) {
            const QImage image = canvas.grab().toImage();
            const QPointF side = canvas.camera().toCanvas(place) + QPointF(9, 0);
            const QColor there = image.pixelColor((side * image.devicePixelRatio()).toPoint());
            return there.red() > 180 && there.green() < 90 && there.blue() < 150;
        };
        canvas.setPlaces({{50, 50}, {120, 20}});
        QVERIFY(isCircled({50, 50}) && isCircled({120, 20}) && !isCircled({150, 60}));
        canvas.show(geom::Vec2{50, 50});
        QVERIFY(canvas.camera() == before);
        // It moves no further than it must, and does not zoom.
        canvas.show(geom::Vec2{500, 50});
        QCOMPARE(canvas.camera().scale(), before.scale());
        QVERIFY(isNear(canvas.camera().toSheet(QRectF(canvas.rect()).center()), {500, 50}));
        canvas.lookCloser({50, 50});
        QVERIFY(canvas.camera().scale() > before.scale());
        QVERIFY(isNear(canvas.camera().toSheet(QRectF(canvas.rect()).center()), {50, 50}));
        QVERIFY(isCircled({50, 50}));
        // Another sheet has other places.
        canvas.show(sample(), str("s1"));
        QCOMPARE(canvas.places().size(), std::size_t(2));
        canvas.show(sample(), str("s2"));
        QVERIFY(canvas.places().empty());
    }

    void zoomKeepsThePlace() {
        Camera camera;
        camera.fit({200, 100}, {848, 1000});
        const geom::Vec2 under = camera.toSheet({100, 200});
        for (const double factor : {1.25, 3.0, 0.01, 1e9, 1e-20, 1e9}) {
            camera.zoom(factor, {100, 200});
            QVERIFY(std::isfinite(camera.scale()) && camera.scale() > 0.0);
            QVERIFY(std::hypot(camera.toSheet({100, 200}).x - under.x,
                               camera.toSheet({100, 200}).y - under.y) < 1e-6);
        }
        const Camera most = camera;
        camera.zoom(2.0, {0, 0});
        QVERIFY(camera == most);
        camera.pan({3, 4});
        QCOMPARE(camera.toCanvas(most.toSheet({10, 10})), QPointF(13, 14));
    }

    // ---- Painter

    void paintsWhatIsThere_data() {
        QTest::addColumn<double>("ratio");
        QTest::newRow("100 %") << 1.0;
        QTest::newRow("200 %") << 2.0;
    }
    void paintsWhatIsThere() {
        QFETCH(double, ratio);
        const auto painter = makeSheetPainter();
        Camera camera;
        camera.fit({200, 100}, {848, 448});
        QCOMPARE(inked(paint(*painter, camera, {848, 448}, ratio)), 0);
        painter->show(sample(), str("s1"));
        const QImage image = paint(*painter, camera, {848, 448}, ratio);
        for (const geom::Vec2 on : {geom::Vec2{50, 50}, {150, 50}, {100, 20}, {100, 80}})
            QVERIFY(hasRed(image, camera.toCanvas(on)));
        // Neither inside, nor the hidden one.
        for (const geom::Vec2 off : {geom::Vec2{100, 50}, {20, 50}, {100, 10}})
            QCOMPARE(image.pixelColor((camera.toCanvas(off) * ratio).toPoint()), QColor(Qt::white));
        painter->show(sample(), str("s2"));
        QCOMPARE(inked(paint(*painter, camera, {848, 448}, ratio)), 0);
        painter->show(nullptr, {});
        QCOMPARE(inked(paint(*painter, camera, {848, 448}, ratio)), 0);
    }

    // What was made for one scale must not show at another.
    void staysRoundWhenZoomed() {
        auto view = sample();
        view->sheets[0].layers[0].drawables = {drawable(
            "v1", *geom::ContourBuilder({90, 50}).arcTo({110, 50}, 1).arcTo({90, 50}, 1).close())};
        const auto painter = makeSheetPainter();
        painter->show(view, str("s1"));
        Camera camera;
        camera.fit({200, 100}, {848, 448});
        (void)paint(*painter, camera, {848, 448});
        const double angle = 0.7;
        const geom::Vec2 on{100 + 10 * std::cos(angle), 50 + 10 * std::sin(angle)};
        for (int i = 0; i < 12; ++i) {
            camera.zoom(2.0, camera.toCanvas(on));
            QVERIFY2(hasRed(paint(*painter, camera, {848, 448}), camera.toCanvas(on)),
                     qPrintable(QString::number(i)));
        }
    }

    void tinyThingsDoNotVanish() {
        auto view = sample();
        view->sheets[0].layers[0].drawables = {drawable("v1", box({100, 50}, 0.01, 0.01))};
        const auto painter = makeSheetPainter();
        painter->show(view, str("s1"));
        Camera camera;
        camera.fit({200, 100}, {848, 448});
        const int n = inked(paint(*painter, camera, {848, 448}));
        QVERIFY2(n >= 1 && n <= 9, qPrintable(QString::number(n)));
    }

    void showsTheNewView() {
        const auto painter = makeSheetPainter();
        Camera camera;
        camera.fit({200, 100}, {848, 448});
        auto view = sample();
        painter->show(view, str("s1"));
        const QImage before = paint(*painter, camera, {848, 448});
        // One stays, one comes, and then the first one goes.
        auto more = std::make_shared<proto::View>(*view);
        more->sheets[0].layers[0].drawables.push_back(drawable("v3", box({5, 5}, 10, 10)));
        painter->show(more, str("s1"));
        QImage now = paint(*painter, camera, {848, 448});
        QVERIFY(hasRed(now, camera.toCanvas({5, 10})) && hasRed(now, camera.toCanvas({50, 50})));
        auto less = std::make_shared<proto::View>(*more);
        less->sheets[0].layers[0].drawables.erase(less->sheets[0].layers[0].drawables.begin());
        painter->show(less, str("s1"));
        now = paint(*painter, camera, {848, 448});
        QVERIFY(hasRed(now, camera.toCanvas({5, 10})) && !hasRed(now, camera.toCanvas({50, 50})));
        painter->show(view, str("s1"));
        QCOMPARE(paint(*painter, camera, {848, 448}), before);
    }

    // ---- Canvas

    void becomesSharp() {
        Canvas canvas;
        canvas.resize(848, 448);
        canvas.show(sample(), str("s1"));
        canvas.QWidget::show();
        QVERIFY(QTest::qWaitFor([&] { return canvas.isSharp(); }));
        const auto check = [&] {
            const QImage image = canvas.grab().toImage();
            return hasRed(image, canvas.camera().toCanvas({50, 50})) &&
                   hasRed(image, canvas.camera().toCanvas({100, 80})) &&
                   !hasRed(image, canvas.camera().toCanvas({100, 50}));
        };
        QVERIFY(check());
        // The old picture is moved and scaled to the right place at once.
        QSignalSpy cameras(&canvas, &Canvas::cameraChanged);
        turnWheel(canvas, {300, 200}, 1);
        QCOMPARE(cameras.count(), 1);
        QVERIFY(!canvas.isSharp());
        QVERIFY(check());
        QVERIFY(QTest::qWaitFor([&] { return canvas.isSharp(); }));
        QVERIFY(check());
        canvas.resize(500, 300);
        QVERIFY(QTest::qWaitFor([&] { return canvas.isSharp(); }));
        QVERIFY(check());
    }

    void movesAndZooms() {
        Canvas canvas;
        canvas.resize(848, 448);
        canvas.show(sample(), str("s1"));
        canvas.QWidget::show();
        QSignalSpy points(&canvas, &Canvas::pointerMoved);
        const geom::Vec2 under = canvas.camera().toSheet({300, 200});
        turnWheel(canvas, {300, 200}, 3);
        QVERIFY(isNear(canvas.camera().toSheet({300, 200}), under));
        QVERIFY(std::abs(canvas.camera().scale() / 4.0 - std::pow(1.25, 3)) < 1e-9);

        QTest::mousePress(&canvas, Qt::MiddleButton, {}, {300, 200});
        QTest::mouseMove(&canvas, {350, 180});
        QTest::mouseRelease(&canvas, Qt::MiddleButton, {}, {350, 180});
        QVERIFY(isNear(canvas.camera().toSheet({350, 180}), under));
        QVERIFY(points.count() > 0);
        QVERIFY(isNear(points.last().front().value<geom::Vec2>(), under));
        // No longer held, or another button.
        QTest::mouseMove(&canvas, {10, 10});
        QTest::mousePress(&canvas, Qt::LeftButton, {}, {300, 200});
        QTest::mouseMove(&canvas, {350, 200});
        QTest::mouseRelease(&canvas, Qt::LeftButton, {}, {350, 200});
        QVERIFY(isNear(canvas.camera().toSheet({350, 180}), under));

        QTest::keyPress(&canvas, Qt::Key_Space);
        QTest::mousePress(&canvas, Qt::LeftButton, {}, {350, 180});
        QTest::mouseMove(&canvas, {300, 200});
        QTest::mouseRelease(&canvas, Qt::LeftButton, {}, {300, 200});
        QTest::keyRelease(&canvas, Qt::Key_Space);
        QVERIFY(isNear(canvas.camera().toSheet({300, 200}), under));

        canvas.fitSheet();
        QCOMPARE(canvas.camera().scale(), 4.0);
    }

    // The condition of M3-02. Only prints its times, since they depend on the machine.
    void manySegments_data() {
        QTest::addColumn<bool>("isRound");
        QTest::newRow("12,500 rectangles") << false;
        QTest::newRow("12,500 pairs of circles") << true;
    }
    void manySegments() {
        QFETCH(bool, isRound);
        auto view = std::make_shared<proto::View>();
        view->revision = 1;
        proto::ViewSheet sheet;
        sheet.id = str("s1");
        sheet.size = {2500.0, 1250.0};
        proto::ViewLayer layer;
        layer.id = str("l1");
        layer.colour = {255, 0, 0};
        std::size_t segments = 0;
        for (int i = 0; i < 12500; ++i) {
            const geom::Vec2 at{10.0 + 15.0 * (i % 160), 10.0 + 15.0 * (i / 160)};
            auto one = std::make_shared<proto::Drawable>();
            one->id = str("v%1").arg(i + 1);
            if (isRound) {
                for (const double radius : {5.0, 3.0})
                    one->contours.push_back(
                        *geom::ellipseOutline({at.x + 5, at.y + 5}, radius, radius));
            } else {
                one->contours.push_back(box(at, 10, 10));
            }
            for (const auto& contour : one->contours)
                segments += contour.segments().size();
            layer.drawables.push_back(std::move(one));
        }
        sheet.layers.push_back(std::move(layer));
        view->sheets.push_back(std::move(sheet));

        Canvas canvas;
        canvas.resize(1600, 900);
        QElapsedTimer timer;
        timer.start();
        canvas.show(view, str("s1"));
        canvas.QWidget::show();
        const auto sharp = [&] { return canvas.isSharp(); };
        QVERIFY(QTest::qWaitFor(sharp, 60000));
        const auto first = timer.elapsed();

        // What a person waits for at each step of a movement is the event and the paint.
        std::vector<double> steps;
        std::vector<double> untilSharp;
        const auto step = [&](const auto& move) {
            QElapsedTimer one;
            one.start();
            move();
            canvas.repaint();
            steps.push_back(double(one.nsecsElapsed()) / 1e6);
            QCoreApplication::processEvents();
        };
        for (int round = 0; round < 4; ++round) {
            QTest::mousePress(&canvas, Qt::MiddleButton, {}, {800, 450});
            for (int i = 1; i <= 20; ++i)
                step([&] {
                    QTest::mouseMove(&canvas, {800 + (round % 2 ? -5 : 5) * i, 450 + 3 * i});
                });
            QTest::mouseRelease(&canvas, Qt::MiddleButton, {}, {900, 510});
            for (int i = 0; i < 4; ++i)
                step([&] { turnWheel(canvas, {600, 300}, round % 2 ? -1 : 1); });
            QElapsedTimer still;
            still.start();
            QVERIFY(QTest::qWaitFor(sharp, 60000));
            untilSharp.push_back(double(still.nsecsElapsed()) / 1e6);
        }
        std::ranges::sort(steps);
        std::ranges::sort(untilSharp);
        qInfo("%zu segments at %.0f %%: first picture %lld ms. A step of a movement %.1f ms, at "
              "most %.1f ms. Sharp after it in %.0f ms, at most %.0f ms",
              segments, canvas.devicePixelRatioF() * 100, static_cast<long long>(first),
              steps[steps.size() / 2], steps.back(), untilSharp[untilSharp.size() / 2],
              untilSharp.back());

        // The condition of M3-05: clicks, and drags of one object and of all.
        canvas.fitSheet();
        QVERIFY(QTest::qWaitFor(sharp, 60000));
        SelectionPtr selection;
        connect(&canvas, &Canvas::selectAsked, this, [&](const std::vector<doc::Id>& ids) {
            selection = std::make_shared<IdSet>(ids.begin(), ids.end());
            canvas.show(view, str("s1"), selection);
        });
        const auto objects = [&](int column, int row) {
            // The left side of a box, or the leftmost point of a circle.
            return canvas.camera().toCanvas({10.0 + 15.0 * column, 15.0 + 15.0 * row}).toPoint();
        };
        QTest::mouseMove(&canvas, {5, 5}); // from here on it knows the objects
        steps.clear();
        for (int i = 0; i < 40; ++i)
            step([&] { QTest::mouseClick(&canvas, Qt::LeftButton, {}, objects(3 * i, i)); });
        QCOMPARE(selection->size(), 1);
        std::ranges::sort(steps);
        qInfo("A click %.1f ms, at most %.1f ms", steps[steps.size() / 2], steps.back());
        // By a corner, or a circle's quarter, to where snapping has most to look at.
        QVERIFY(QTest::qWaitFor(sharp, 60000));
        steps.clear();
        int snapped = 0;
        const QPoint corner = canvas.camera().toCanvas({10.0, isRound ? 15.0 : 10.0}).toPoint();
        QTest::mousePress(&canvas, Qt::LeftButton, {}, corner);
        for (int i = 1; i <= 60; ++i) {
            step([&] { QTest::mouseMove(&canvas, corner + QPoint(5 * i, -2 * i)); });
            snapped += canvas.snap().has_value();
        }
        QTest::mouseRelease(&canvas, Qt::LeftButton, {}, corner + QPoint(300, -120));
        QVERIFY(snapped > 30);
        std::ranges::sort(steps);
        qInfo("A step of a drag that snaps %.1f ms, at most %.1f ms", steps[steps.size() / 2],
              steps.back());
        for (const bool isAll : {false, true}) {
            if (isAll)
                canvas.selectAll();
            QVERIFY(QTest::qWaitFor(sharp, 60000));
            steps.clear();
            const QPoint from = objects(117, 39);
            QTest::mousePress(&canvas, Qt::LeftButton, {}, from);
            for (int i = 1; i <= 60; ++i)
                step([&] { QTest::mouseMove(&canvas, from + QPoint(5 * i, 2 * i)); });
            QTest::mouseRelease(&canvas, Qt::LeftButton, {}, from + QPoint(300, 120));
            QCOMPARE(selection->size(), isAll ? 12500 : 1);
            std::ranges::sort(steps);
            qInfo("A step of a drag of %lld objects %.1f ms, at most %.1f ms",
                  static_cast<long long>(selection->size()), steps[steps.size() / 2], steps.back());
        }
    }

    // As thick on a screen with smaller pixels.
    void lineWidth() {
        Camera camera;
        camera.fit({200, 100}, {848, 448});
        for (const double ratio : {1.0, 1.5, 2.0, 3.0}) {
            const auto painter = makeSheetPainter();
            painter->show(sample(), str("s1"));
            const QImage image = paint(*painter, camera, {848, 448}, ratio);
            // Across the left side of the box: how much ink there is, in pixels of the screen.
            const QPoint side = (camera.toCanvas({50, 50}) * ratio).toPoint();
            double ink = 0.0;
            for (int x = -10; x <= 10; ++x)
                ink += 1.0 - image.pixelColor(side + QPoint(x, 0)).blueF();
            QVERIFY2(std::abs(ink - ratio) < 0.1, qPrintable(QString::number(ink)));
        }
    }

    // Each sheet comes back as it was left, and one that nobody moved stays fitted.
    void remembersSheets() {
        Canvas canvas;
        canvas.resize(848, 448);
        const auto view = sample();
        canvas.show(view, str("s1"));
        canvas.QWidget::show(); // a hidden one is told of its new size only later
        turnWheel(canvas, {300, 200}, 2);
        const Camera left = canvas.camera();
        canvas.show(view, str("s2"));
        QCOMPARE(canvas.camera().scale(), 4.0);
        canvas.resize(448, 248);
        QCOMPARE(canvas.camera().scale(), 2.0);
        canvas.show(view, str("s1"));
        QVERIFY(canvas.camera() == left);
        canvas.show(view, str("s2"));
        QCOMPARE(canvas.camera().scale(), 2.0);
        canvas.show(nullptr, {});
    }

    // ---- Selecting and moving

    void clicks() {
        Desk desk(several());
        desk.click({50, 50});
        QCOMPARE(desk.take(), QStringList{str("select v1")});
        desk.click({50, 50}); // it is
        QCOMPARE(desk.take(), QStringList{});
        desk.click({11, 20}); // a mm beside it, and 5 pixels are 1.25
        QCOMPARE(desk.take(), QStringList{str("select v3")});
        desk.click({50, 50}, Qt::ShiftModifier);
        QCOMPARE(desk.take(), QStringList{str("select v1+v3")});
        desk.click({100, 50}, Qt::ShiftModifier); // on nothing
        QCOMPARE(desk.take(), QStringList{});
        desk.click({10, 20}, Qt::ShiftModifier);
        QCOMPARE(desk.take(), QStringList{str("select v1")});
        for (const geom::Vec2 nothing : {geom::Vec2{100, 50}, {20, 50}, {10, 80}}) {
            desk.click(nothing);
            QCOMPARE(desk.take(), QStringList{str("select ")});
            desk.click({50, 50});
            QCOMPARE(desk.take(), QStringList{str("select v1")});
        }
        // Of several that are selected only that one stays, but not before the release.
        desk.canvas.selectAll();
        QCOMPARE(desk.take(), QStringList{str("select v1+v3+v4")});
        desk.press({50, 50});
        QCOMPARE(desk.take(), QStringList{});
        desk.release({50, 50});
        QCOMPARE(desk.asked, (QStringList{str("select v1"), str("end")}));
        desk.asked.clear();
        desk.canvas.selectNone();
        desk.canvas.selectNone();
        QCOMPARE(desk.take(), QStringList{str("select ")});
        QTest::mouseClick(&desk.canvas, Qt::RightButton, {}, desk.at({50, 50}));
        QCOMPARE(desk.take(), QStringList{});
    }

    void dragsAFrame() {
        Desk desk(several());
        // To the right what is in it, to the left also what it touches.
        desk.drag({5, 5}, {60, 90});
        QCOMPARE(desk.take(), QStringList{str("select v3")});
        desk.drag({60, 90}, {5, 5});
        QCOMPARE(desk.take(), QStringList{str("select v1+v3")});
        desk.drag({160, 65}, {190, 95});
        QCOMPARE(desk.take(), QStringList{str("select v4")});
        desk.drag({5, 5}, {40, 40}, Qt::ShiftModifier);
        QCOMPARE(desk.take(), QStringList{str("select v3+v4")});
        // With Shift also from an object, and it takes nothing away.
        desk.drag({50, 50}, {48, 90}, Qt::ShiftModifier);
        QCOMPARE(desk.take(), QStringList{str("select v1+v3+v4")});
        desk.drag({160, 40}, {165, 60});
        QCOMPARE(desk.take(), QStringList{str("select ")});
        // It can be seen, and Escape ends it.
        desk.press({160, 40});
        desk.go({190, 60});
        const QImage image = desk.canvas.grab().toImage();
        QVERIFY(hasMark(image, desk.at({160, 50})) && hasMark(image, desk.at({175, 60})));
        QTest::keyClick(&desk.canvas, Qt::Key_Escape);
        QVERIFY(!hasMark(desk.canvas.grab().toImage(), desk.at({160, 50})));
        desk.go({195, 65});
        desk.release({195, 65});
        QCOMPARE(desk.take(), QStringList{});
    }

    void dragsObjects() {
        Desk desk(several());
        desk.drag({50, 50}, {60, 45}); // selects it first
        QCOMPARE(desk.asked, (QStringList{str("begin"), str("select v1"), str("move v1 by 10 -5"),
                                          str("end")}));
        desk.asked.clear();
        desk.click({10, 20}, Qt::ShiftModifier);
        desk.drag({60, 45}, {50, 50});
        QCOMPARE(desk.take(), (QStringList{str("select v1+v3"), str("move v1+v3 by -10 5")}));
        // One that is not selected.
        desk.drag({170, 75}, {171, 85});
        QCOMPARE(desk.take(), (QStringList{str("select v4"), str("move v4 by 1 10")}));
        // Too little to mean it.
        desk.drag({171, 85}, {171.75, 85});
        QCOMPARE(desk.take(), QStringList{});
        // There and back is nothing.
        desk.press({171, 85});
        desk.go({180, 85});
        desk.go({171, 85});
        desk.release({171, 85});
        QCOMPARE(desk.take(), QStringList{});
        // Escape, with the button still down, and leaving the window.
        desk.press({171, 85});
        desk.go({180, 85});
        QTest::keyClick(&desk.canvas, Qt::Key_Escape);
        desk.go({185, 85});
        desk.release({185, 85});
        QCOMPARE(desk.take(), QStringList{});
        QCOMPARE(desk.chosen(), QStringList{str("v4")});
        desk.press({171, 85});
        desk.go({180, 85});
        desk.canvas.leaveGesture();
        desk.release({180, 85});
        QCOMPARE(desk.take(), QStringList{});
        // Not the locked one.
        desk.drag({10, 80}, {40, 80});
        QCOMPARE(desk.take(), QStringList{str("select ")});
        desk.canvas.removeSelected();
        QCOMPARE(desk.take(), QStringList{});
        desk.canvas.selectAll();
        desk.canvas.removeSelected();
        QCOMPARE(desk.take(), (QStringList{str("select v1+v3+v4"), str("remove v1+v3+v4")}));
    }

    // A pixel is a quarter of a mm, and the reach 5 of them. v1 is taken hold of at its lower left
    // corner, (50, 20), and v3 has corners at (10, 10) and (30, 30).
    void snapsWhatIsMoved() {
        Desk desk(several());
        std::vector<geom::Vec2> moves;
        connect(&desk.canvas, &Canvas::moveAsked, this,
                [&](const std::vector<doc::Id>&, geom::Vec2 by) { moves.push_back(by); });
        std::vector<geom::Vec2> told;
        connect(&desk.canvas, &Canvas::pointerMoved, this,
                [&](geom::Vec2 point) { told.push_back(point); });
        const auto snap = [&] { return desk.canvas.snap(); };
        desk.obeys = false;
        // Not hit exactly, neither here nor there.
        desk.press({50.5, 20});
        QVERIFY(!snap());
        desk.go({40, 40});
        QVERIFY(!snap());
        desk.go({31, 30.5});
        QCOMPARE(snap(), (std::optional{Snap{Snap::Kind::End, {30, 30}}}));
        QCOMPARE(told.back(), (geom::Vec2{30, 30}));
        desk.release({31, 30.5});
        QCOMPARE(moves, std::vector{(geom::Vec2{-20, 10})});
        QVERIFY(!snap());
        // The place it came from is not one, as it goes along itself.
        moves.clear();
        desk.press({50, 20});
        desk.go({40, 40});
        desk.go({50.5, 20.75});
        QVERIFY(!snap());
        QTest::keyClick(&desk.canvas, Qt::Key_Escape);
        desk.release({50.5, 20.75});
        // Taken hold of where nothing is, it moves as far as the pointer.
        desk.press({60, 20});
        desk.go({45, 30});
        desk.go({30, 30});
        QVERIFY(!snap());
        desk.release({30, 30});
        QCOMPARE(moves, std::vector{(geom::Vec2{-30, 10})});
        // Nor does a frame snap.
        desk.press({40, 5});
        desk.go({35, 20});
        desk.go({30, 30});
        QVERIFY(!snap());
        desk.release({30, 30});
        // The locked one is as good.
        moves.clear();
        desk.press({50, 20});
        desk.go({40, 40});
        desk.go({30.5, 70.5});
        QCOMPARE(snap(), (std::optional{Snap{Snap::Kind::End, {30, 70}}}));
        desk.release({30.5, 70.5});
        QCOMPARE(moves, std::vector{(geom::Vec2{-20, 50})});
    }

    void snapsUnlessToldNotTo() {
        Desk desk(several());
        std::vector<geom::Vec2> moves;
        connect(&desk.canvas, &Canvas::moveAsked, this,
                [&](const std::vector<doc::Id>&, geom::Vec2 by) { moves.push_back(by); });
        desk.obeys = false;
        const geom::Vec2 near{30.5, 30.5};
        const auto drag = [&](Qt::KeyboardModifiers keys) {
            moves.clear();
            desk.press({50, 20});
            desk.go({40, 40});
            QTest::mouseEvent(QTest::MouseMove, &desk.canvas, Qt::NoButton, keys, desk.at(near));
            const bool isSnapped = desk.canvas.snap().has_value();
            desk.release(near);
            return isSnapped;
        };
        QVERIFY(drag({}));
        QCOMPARE(moves, std::vector{(geom::Vec2{-20, 10})});
        QVERIFY(!drag(Qt::ControlModifier));
        QCOMPARE(moves, std::vector{(geom::Vec2{-19.5, 10.5})});
        desk.canvas.setSnapping(false);
        QVERIFY(!drag({}));
        QCOMPARE(moves, std::vector{(geom::Vec2{-19.5, 10.5})});
        QVERIFY(drag(Qt::ControlModifier));

        // Without a movement of the mouse.
        desk.canvas.setSnapping(true);
        moves.clear();
        desk.press({50, 20});
        desk.go({40, 40});
        desk.go(near);
        QVERIFY(desk.canvas.snap());
        QTest::keyPress(&desk.canvas, Qt::Key_Control);
        QVERIFY(!desk.canvas.snap());
        QTest::keyRelease(&desk.canvas, Qt::Key_Control);
        QVERIFY(desk.canvas.snap());
        desk.canvas.leaveGesture();
        QVERIFY(!desk.canvas.snap());
        desk.release(near);
        QCOMPARE(moves, std::vector<geom::Vec2>{});
    }

    void marksWhereItSnaps() {
        Desk desk(several());
        const auto green = [&](geom::Vec2 point, QPoint beside) {
            const QColor c = desk.canvas.grab().toImage().pixelColor(desk.at(point) + beside);
            return c.green() > c.red() + 60 && c.green() > c.blue() + 40;
        };
        desk.press({50, 20});
        desk.go({40, 40});
        QVERIFY(!green({30, 30}, {6, 3}));
        desk.go({30.5, 30.5});
        QVERIFY(green({30, 30}, {6, 3}) && green({30, 30}, {-6, 3}));
        desk.release({30.5, 30.5});
        QVERIFY(!green({30, 30}, {6, 3}));
    }

    // Numbers that a person would have typed, however far it is zoomed in or out.
    void movesByRoundNumbers() {
        Desk desk(sample());
        std::vector<geom::Vec2> moves;
        connect(&desk.canvas, &Canvas::moveAsked, this,
                [&](const std::vector<doc::Id>&, geom::Vec2 by) { moves.push_back(by); });
        desk.obeys = false;
        desk.click({50, 50});
        for (const int notches : {0, 10, 10, 10, -40, -10, -10}) {
            turnWheel(desk.canvas, QPointF(desk.at({50, 50})), notches);
            const double pixel = 1.0 / desk.canvas.camera().scale();
            const QPoint from = desk.at({50, 50});
            QTest::mousePress(&desk.canvas, Qt::LeftButton, {}, from);
            QTest::mouseMove(&desk.canvas, from + QPoint(37, 13));
            QTest::mouseRelease(&desk.canvas, Qt::LeftButton, {}, from + QPoint(37, 13));
            QVERIFY(!moves.empty());
            const geom::Vec2 by = std::exchange(moves, {}).back();
            QVERIFY(std::abs(by.x - 37 * pixel) <= pixel && std::abs(by.y + 13 * pixel) <= pixel);
            // At most a digit more than the pixel needs, and nothing after it.
            const int digits = std::max(0, int(std::ceil(-std::log10(pixel))));
            QCOMPARE(QString::number(by.x, 'f', digits).toDouble(), by.x);
            QCOMPARE(QString::number(by.y, 'f', digits).toDouble(), by.y);
        }
    }

    void nudges() {
        Desk desk(several());
        const auto key = [&](Qt::Key k, Qt::KeyboardModifiers with = {}) {
            QTest::keyClick(&desk.canvas, k, with);
        };
        key(Qt::Key_Left); // nothing is selected
        QCOMPARE(desk.take(), QStringList{});
        desk.click({50, 50});
        (void)desk.take();
        key(Qt::Key_Left);
        key(Qt::Key_Up, Qt::ShiftModifier);
        key(Qt::Key_Down, Qt::ControlModifier);
        key(Qt::Key_Right, Qt::AltModifier);
        QCOMPARE(desk.take(), (QStringList{str("move v1 by -1 0"), str("move v1 by 0 10"),
                                           str("move v1 by 0 -0.1"), str("move v1 by 0.1 0")}));
        // Held down it is one movement, without a trace of the steps in the number.
        const auto hold = [&](int times) {
            for (int i = 0; i < times; ++i) {
                QKeyEvent press(QEvent::KeyPress, Qt::Key_Right, Qt::AltModifier, {}, i > 0);
                QApplication::sendEvent(&desk.canvas, &press);
                if (i > 0) { // as X11 has it
                    QKeyEvent release(QEvent::KeyRelease, Qt::Key_Right, Qt::AltModifier, {}, true);
                    QApplication::sendEvent(&desk.canvas, &release);
                }
            }
        };
        std::optional<geom::Vec2> by;
        connect(&desk.canvas, &Canvas::moveAsked, this,
                [&](const std::vector<doc::Id>&, geom::Vec2 to) { by = to; });
        hold(33);
        QVERIFY(!by);
        // A second arrow joins in, and the first release ends nothing.
        QTest::keyPress(&desk.canvas, Qt::Key_Up);
        QTest::keyRelease(&desk.canvas, Qt::Key_Right);
        QVERIFY(!by);
        QTest::keyRelease(&desk.canvas, Qt::Key_Up);
        QVERIFY(by == (geom::Vec2{3.3, 1.0}));
        (void)desk.take();
        // Escape takes it back, and what else happens does not lose it.
        hold(5);
        QTest::keyClick(&desk.canvas, Qt::Key_Escape);
        QTest::keyRelease(&desk.canvas, Qt::Key_Right);
        QCOMPARE(desk.take(), QStringList{});
        QCOMPARE(desk.chosen(), QStringList{str("v1")});
        hold(5);
        desk.canvas.leaveGesture();
        QCOMPARE(desk.take(), QStringList{str("move v1 by 0.5 0")});
        hold(5);
        desk.click({100, 50});
        QCOMPARE(desk.take(), (QStringList{str("move v1 by 0.5 0"), str("select ")}));
        desk.canvas.selectAll();
        hold(5);
        desk.canvas.hide();
        QCOMPARE(desk.take(), (QStringList{str("select v1+v3+v4"), str("move v1+v3+v4 by 0.5 0")}));
    }

    // ---- Drawing

    void drawsWithTheMouse() {
        Desk desk(several());
        const Pen pen(desk, DrawTool::Shape::Rectangle);
        desk.canvas.setSnapping(false);
        // From corner to corner, over an object, which stays where it is.
        desk.drag({40, 30}, {70, 50});
        QCOMPARE(pen.take(), QStringList{str("draw.rectangle 40,30 70,50")});
        // With two clicks as well, and what is between them is shown.
        desk.click({40, 30});
        desk.go({60, 40});
        QCOMPARE(pen.take(), QStringList{});
        QVERIFY(desk.canvas.drawing()->isBegun());
        desk.click({70, 50});
        QCOMPARE(pen.take(), QStringList{str("draw.rectangle 40,30 70,50")});
        QVERIFY(!desk.canvas.drawing()->isBegun());
        // A hand that shakes a little has clicked.
        desk.press({40, 30});
        desk.go({40.5, 30});
        desk.release({40.5, 30});
        QCOMPARE(pen.take(), QStringList{});
        desk.click({70, 50});
        QCOMPARE(pen.take(), QStringList{str("draw.rectangle 40,30 70,50")});
        // Twice on one place is nothing yet.
        desk.click({40, 30});
        desk.click({40, 30});
        QTest::mouseDClick(&desk.canvas, Qt::LeftButton, {}, desk.at({40, 30}));
        QCOMPARE(pen.take(), QStringList{});
        desk.click({70, 50});
        QCOMPARE(pen.take(), QStringList{str("draw.rectangle 40,30 70,50")});
        // The other buttons draw nothing.
        QTest::mouseClick(&desk.canvas, Qt::RightButton, {}, desk.at({50, 50}));
        QTest::mouseClick(&desk.canvas, Qt::MiddleButton, {}, desk.at({50, 50}));
        QVERIFY(!desk.canvas.drawing()->isBegun());
        // None of this was meant for the objects.
        QCOMPARE(desk.asked, QStringList{});
        desk.canvas.setDrawTool(nullptr);
        QVERIFY(!desk.canvas.drawing());
        desk.click({50, 50});
        QCOMPARE(desk.take(), QStringList{str("select v1")});
    }

    void drawingSnaps() {
        Desk desk(several());
        const Pen pen(desk, DrawTool::Shape::Rectangle);
        // Both near corners, one of them on a locked layer. A mm is 4 pixels.
        desk.go({49.5, 20.5});
        QCOMPARE(desk.canvas.snap(), (Snap{Snap::Kind::End, {50, 20}})); // before there is a click
        desk.drag({49.5, 20.5}, {10.5, 70.5});
        QCOMPARE(pen.take(), QStringList{str("draw.rectangle 10,20 50,70")});
        // Ctrl is the other way.
        desk.press({49.5, 20.5}, Qt::ControlModifier);
        QCOMPARE(desk.canvas.snap(), std::nullopt);
        desk.go({100, 45});
        desk.release({100, 45});
        QCOMPARE(pen.take(), QStringList{str("draw.rectangle 49.5,20.5 100,45")});
        desk.canvas.setSnapping(false);
        desk.press({49.5, 20.5}, Qt::ControlModifier);
        desk.go({100, 45});
        desk.release({100, 45});
        QCOMPARE(pen.take(), QStringList{str("draw.rectangle 50,20 100,45")});
        // Without a move of the mouse.
        desk.press({70, 40});
        desk.go({149.5, 79.5});
        QTest::keyPress(&desk.canvas, Qt::Key_Control);
        QCOMPARE(desk.canvas.drawing()->numbers()[2], 80.0);
        // And it still holds when the sheet moves away under the pointer.
        desk.canvas.zoomBy(1.001);
        QCOMPARE(desk.canvas.drawing()->numbers()[2], 80.0);
        desk.canvas.zoomBy(1.0 / 1.001);
        QTest::keyRelease(&desk.canvas, Qt::Key_Control);
        QCOMPARE(desk.canvas.drawing()->numbers()[2], 79.5);
        desk.release({149.5, 79.5});
        QCOMPARE(pen.take(), QStringList{str("draw.rectangle 70,40 149.5,79.5")});
    }

    void drawsPointAfterPoint() {
        Desk desk(sample());
        const Pen pen(desk, DrawTool::Shape::Line);
        desk.canvas.setSnapping(false);
        const auto key = [&](Qt::Key which) { QTest::keyClick(&desk.canvas, which); };
        const auto points = [&](std::initializer_list<geom::Vec2> all) {
            for (const geom::Vec2 at : all)
                desk.click(at);
        };
        points({{10, 10}, {20, 10}, {20, 30}});
        QCOMPARE(pen.take(), QStringList{});
        key(Qt::Key_Return);
        QCOMPARE(pen.take(), QStringList{str("draw.polyline 10,10 20,30")});
        // The place under the pointer is no point of it.
        points({{10, 10}, {20, 10}});
        desk.go({90, 90});
        key(Qt::Key_Enter);
        QCOMPARE(pen.take(), QStringList{str("draw.line 10,10 20,10")});
        // The first click of a double click is a point.
        points({{10, 10}, {20, 10}, {20, 30}});
        QTest::mouseDClick(&desk.canvas, Qt::LeftButton, {}, desk.at({20, 30}));
        QCOMPARE(pen.take(), QStringList{str("draw.polyline 10,10 20,30")});
        QVERIFY(!desk.canvas.drawing()->isBegun());
        // Near the first point closes it, also without snapping.
        points({{10, 10}, {20, 10}, {20, 30}, {10.5, 10.5}});
        QCOMPARE(pen.take(), QStringList{str("draw.polyline 10,10 20,30 closed")});
        // While there are only two, a third one there is a point as any other.
        points({{10, 10}, {20, 10}, {10.5, 10.5}});
        QCOMPARE(pen.take(), QStringList{});
        key(Qt::Key_Return);
        QCOMPARE(pen.take(), QStringList{str("draw.polyline 10,10 20,10.5")});
        // One point is nothing, and Return leaves it.
        points({{10, 10}});
        key(Qt::Key_Return);
        QCOMPARE(pen.take(), QStringList{});
        QVERIFY(desk.canvas.drawing()->isBegun());
        points({{30, 10}, {60, 60}});
        key(Qt::Key_Backspace);
        key(Qt::Key_Return);
        QCOMPARE(pen.take(), QStringList{str("draw.line 10,10 30,10")});
        QCOMPARE(desk.asked, QStringList{}); // Backspace has deleted nothing either
        // Zoomed in the middle of it.
        points({{10, 10}, {20, 10}});
        turnWheel(desk.canvas, desk.at({20, 10}), 2);
        points({{20, 30}});
        key(Qt::Key_Return);
        QCOMPARE(pen.take(), QStringList{str("draw.polyline 10,10 20,30")});
    }

    void bendsWithADrag() {
        Desk desk(sample());
        const Pen pen(desk, DrawTool::Shape::Curve);
        desk.canvas.setSnapping(false);
        desk.drag({20, 20}, {20, 40});
        desk.click({80, 20});
        QTest::keyClick(&desk.canvas, Qt::Key_Return);
        // From (20, 20) over (20, 40) and (80, 20) to (80, 20): 20 * 4/9 above it.
        QCOMPARE(pen.take(), QStringList{str("draw.curve 20,20 80,28.89")});
    }

    void leavesWithEscape() {
        Desk desk(several());
        const Pen pen(desk, DrawTool::Shape::Rectangle);
        int left = 0;
        connect(&desk.canvas, &Canvas::drawingLeft, &desk.canvas, [&] { ++left; });
        desk.press({40, 40});
        desk.go({60, 60});
        QTest::keyClick(&desk.canvas, Qt::Key_Escape);
        QVERIFY(!desk.canvas.drawing()->isBegun());
        // The button is still down, and that is not a start.
        desk.go({80, 80});
        desk.release({80, 80});
        QVERIFY(!desk.canvas.drawing()->isBegun());
        QCOMPARE(pen.take(), QStringList{});
        desk.canvas.typeNumber(2, 25.0);
        QTest::keyClick(&desk.canvas, Qt::Key_Escape);
        QVERIFY(!desk.canvas.drawing()->isTyped(2));
        QCOMPARE(left, 0);
        QTest::keyClick(&desk.canvas, Qt::Key_Escape);
        QCOMPARE(left, 1);
        QCOMPARE(desk.asked, QStringList{});
    }

    void typesOverThePicture() {
        Desk desk(sample());
        const Pen pen(desk, DrawTool::Shape::Circle);
        QStringList begun;
        connect(&desk.canvas, &Canvas::numberBegun, &desk.canvas,
                [&](const QString& typed) { begun << typed; });
        QTest::keyClicks(&desk.canvas, str("5-,.x"));
        QCOMPARE(begun, (QStringList{str("5"), str("-"), str(","), str(".")}));
        desk.canvas.setDrawTool(nullptr);
        QTest::keyClicks(&desk.canvas, str("5"));
        QCOMPARE(begun.size(), 4);
        // Nobody has a tool.
        desk.canvas.typeNumber(2, 1.0);
        desk.canvas.addPoint();
        desk.canvas.finishDrawing();
        desk.canvas.escapeDrawing();
        QVERIFY(!desk.canvas.takeBackPoint());
        QCOMPARE(pen.take(), QStringList{});
    }

    void drawsNothingWhereItCannot() {
        Desk desk(sample());
        const Pen pen(desk, DrawTool::Shape::Line);
        int blocked = 0;
        connect(&desk.canvas, &Canvas::drawBlocked, &desk.canvas, [&] { ++blocked; });
        desk.canvas.setCanDraw(false);
        desk.click({10, 10});
        QCOMPARE(blocked, 1);
        desk.canvas.addPoint();
        QCOMPARE(blocked, 2);
        QVERIFY(!desk.canvas.drawing()->isBegun());
        // Someone locks the layer in the middle of it. Nothing is lost.
        desk.canvas.setCanDraw(true);
        desk.click({10, 10});
        desk.click({30, 10});
        desk.canvas.setCanDraw(false);
        QTest::keyClick(&desk.canvas, Qt::Key_Return);
        QCOMPARE(blocked, 3);
        QCOMPARE(pen.take(), QStringList{});
        desk.canvas.setCanDraw(true);
        QTest::keyClick(&desk.canvas, Qt::Key_Return);
        QCOMPARE(pen.take(), QStringList{str("draw.line 10,10 30,10")});
    }

    // It stays in sight until the picture itself has it.
    void showsWhatIsDrawn() {
        Desk desk(sample());
        Pen pen(desk, DrawTool::Shape::Rectangle);
        desk.canvas.setSnapping(false);
        const auto sharp = [&] { return QTest::qWaitFor([&] { return desk.canvas.isSharp(); }); };
        const auto marked = [&](geom::Vec2 at) {
            return hasMark(desk.canvas.grab().toImage(), desk.at(at));
        };
        QVERIFY(sharp());
        desk.press({10, 10});
        desk.go({40, 60});
        QVERIFY(marked({10, 40}) && marked({40, 40}) && marked({25, 60}));
        // Its size, beside the pointer.
        const QImage image = desk.canvas.grab().toImage();
        const QColor behind = desk.canvas.palette().color(QPalette::ToolTipBase);
        const auto labelled = [&](const QImage& in) {
            const QPoint at = desk.at({40, 60});
            int n = 0;
            for (int y = at.y(); y < at.y() + 40; ++y)
                for (int x = at.x(); x < at.x() + 60; ++x)
                    n += in.rect().contains(x, y) && in.pixelColor(x, y).rgb() == behind.rgb();
            return n > 100;
        };
        QVERIFY(labelled(image));
        desk.go({45, 60});
        QVERIFY(desk.canvas.grab().toImage() != image);
        QCOMPARE(desk.canvas.drawing()->sizeText(), QStringLiteral("35 \u00d7 50 mm"));
        desk.go({40, 60});
        desk.release({40, 60});
        QVERIFY(marked({10, 40}));
        // The host has done it, and the window has the view with it but not its picture yet.
        desk.canvas.drawn(pen.last, 2);
        QVERIFY(marked({10, 40}));
        desk.view = std::make_shared<proto::View>(*desk.view);
        desk.view->revision = 2;
        desk.view->sheets[0].layers[0].drawables.push_back(drawable("v9", box({10, 10}, 30, 50)));
        desk.show();
        QVERIFY(marked({10, 40}));
        QVERIFY(sharp());
        QVERIFY(!marked({10, 40}));
        QVERIFY(hasRed(desk.canvas.grab().toImage(), desk.at({10, 40})));

        // The picture was first.
        desk.drag({160, 10}, {180, 60});
        QVERIFY(marked({160, 40}));
        desk.canvas.drawn(pen.last, 2);
        QVERIFY(!marked({160, 40}));
        // Refused. The other one waits on.
        desk.drag({160, 10}, {180, 60});
        const int first = pen.last;
        desk.drag({20, 70}, {40, 90});
        desk.canvas.drawn(first, std::nullopt);
        QVERIFY(!marked({160, 40}) && marked({20, 80}));
        desk.canvas.drawn(first, 7); // twice is no harm
        // Another sheet has none of it.
        desk.press({160, 10});
        desk.go({180, 60});
        desk.canvas.show(desk.view, str("s2"), desk.selection);
        QVERIFY(!marked({160, 40}) && !marked({20, 80}));
        QVERIFY(!desk.canvas.drawing()->isBegun());
        QCOMPARE(pen.take().size(), 4);
    }

    // The letters come from elsewhere, so here they are blocks: 40 x 20 mm, and one far away.
    void placesText() {
        Desk desk(sample());
        Pen pen(desk, DrawTool::Shape::Text);
        desk.canvas.setSnapping(false);
        const auto letters = [&] {
            auto made = std::make_shared<Letters>();
            made->of = *desk.canvas.drawing()->lettersWanted();
            made->contours = {box({0, 0}, 40, 20), box({5000, 0}, 40, 20)};
            made->bounds = made->contours[0].bounds();
            return made;
        };
        const auto marked = [&](geom::Vec2 at) {
            return hasMark(desk.canvas.grab().toImage(), desk.at(at));
        };
        // Nothing is written.
        desk.click({20, 30});
        QCOMPARE(pen.take(), QStringList{});
        const Lettering words{.text = str("HI"), .family = str("Plain")};
        desk.canvas.write(words);
        QVERIFY(!marked({40, 30}));
        desk.canvas.setLetters(letters());
        // The pointer is there already.
        QVERIFY(marked({40, 30}) && marked({20, 40}) && marked({60, 40}));
        desk.go({100, 60});
        QVERIFY(!marked({40, 30}) && marked({120, 60}) && marked({100, 70}));
        QCOMPARE(desk.canvas.drawing()->sizeText(), QStringLiteral("40 \u00d7 20 mm"));
        // It holds on to what is there.
        desk.canvas.setSnapping(true);
        const auto corner = desk.canvas.camera().toSheet(desk.at({100, 60}));
        QCOMPARE(desk.canvas.drawing()->letters()->at, corner);
        desk.canvas.setSnapping(false);

        QEvent leave(QEvent::Leave);
        QCoreApplication::sendEvent(&desk.canvas, &leave);
        QCOMPARE(desk.canvas.drawing()->letters()->at, geom::Vec2(0, 0));
        // One click, and it stays in sight until the view has it.
        desk.click({100, 60});
        QCOMPARE(pen.take(), QStringList{str("draw.text 100,60 140,80")});
        QVERIFY(desk.canvas.drawing()->lettering().text.isEmpty());
        desk.go({20, 20});
        QVERIFY(marked({120, 60}));
        desk.click({20, 20});
        QCOMPARE(pen.take(), QStringList{});

        // Refused, it can be put right, unless there is something new.
        desk.canvas.drawn(pen.last, std::nullopt);
        QCOMPARE(desk.canvas.drawing()->lettering().text, str("HI"));
        QVERIFY(!marked({120, 60}) && marked({40, 20}));
        desk.click({100, 60});
        QCOMPARE(pen.take(), QStringList{str("draw.text 100,60 140,80")});
        desk.canvas.write({.text = str("New"), .family = str("Plain")});
        desk.canvas.drawn(pen.last, std::nullopt);
        QCOMPARE(desk.canvas.drawing()->lettering().text, str("New"));
        QVERIFY(!marked({120, 60}));
    }

    // The line that a text would go along is red, the letters are blocks.
    void placesTextAlongALine() {
        const auto withLine = [](double y, std::int64_t revision) {
            auto view = sample();
            view->revision = revision;
            view->sheets[0].layers[0].colour = {0, 0, 0};
            view->sheets[0].layers[0].drawables = {drawable("v1", box({50, y}, 100, 60))};
            return view;
        };
        Desk desk(withLine(20, 1));
        Pen pen(desk, DrawTool::Shape::CurveText);
        const auto isRed = [&](geom::Vec2 at) {
            return hasRed(desk.canvas.grab().toImage(), desk.at(at));
        };
        const auto marked = [&](geom::Vec2 at) {
            return hasMark(desk.canvas.grab().toImage(), desk.at(at));
        };
        const auto takeLetters = [&](double y) {
            auto made = std::make_shared<Letters>();
            made->of = *desk.canvas.drawing()->lettersWanted();
            made->contours = {box({60, y}, 20, 10)};
            made->bounds = made->contours[0].bounds();
            desk.canvas.setLetters(made);
        };
        desk.canvas.write({.text = str("HI"), .family = str("Plain")});
        desk.go({10, 10});
        QVERIFY(!isRed({100, 80}));
        QVERIFY(!desk.canvas.drawing()->lettersWanted());
        desk.go({100, 80});
        QVERIFY(isRed({120, 80}) && isRed({50, 50}));
        takeLetters(85);
        QVERIFY(marked({70, 85}) && marked({60, 90}));
        // Away from it the numbers can be tried, and it stays.
        desk.go({10, 10});
        QVERIFY(isRed({120, 80}) && marked({70, 85}));

        // Someone moves the line: letters of the old one are not shown at the new one.
        desk.view = withLine(30, 2);
        desk.show();
        QVERIFY(isRed({120, 90}) && !isRed({120, 80}));
        QVERIFY(!marked({70, 85}));
        QVERIFY(desk.canvas.drawing()->line()->drawable ==
                desk.view->sheets[0].layers[0].drawables[0]);
        takeLetters(95);
        QVERIFY(marked({70, 95}));
        // One click, and the letters stay in sight until the view has them.
        desk.click({100, 90});
        QCOMPARE(pen.take(), QStringList{str("draw.curvetext 60,95 80,105")});
        QVERIFY(marked({70, 95}));
        // Refused, the words are there again, for the line of now.
        desk.view = withLine(20, 3);
        desk.show();
        desk.canvas.drawn(pen.last, std::nullopt);
        QCOMPARE(desk.canvas.drawing()->lettering().text, str("HI"));
        QVERIFY(!marked({70, 95}));
        QVERIFY(desk.canvas.drawing()->line()->drawable ==
                desk.view->sheets[0].layers[0].drawables[0]);

        // Without the line there is nothing to click.
        desk.view = std::make_shared<proto::View>(*desk.view);
        desk.view->sheets[0].layers[0].drawables.clear();
        desk.show();
        QVERIFY(!desk.canvas.drawing()->line());
        desk.click({100, 80});
        QCOMPARE(pen.take(), QStringList{});
        QCOMPARE(desk.canvas.drawing()->lettering().text, str("HI"));
    }

    void drawingWaitsForTheKeyboard() {
        Desk desk(sample());
        const Pen pen(desk, DrawTool::Shape::Rectangle);
        desk.canvas.setSnapping(false);
        desk.press({10, 10});
        desk.go({30, 30});
        QFocusEvent out(QEvent::FocusOut);
        QApplication::sendEvent(&desk.canvas, &out);
        QVERIFY(desk.canvas.drawing()->isBegun());
        // The release went elsewhere, so the next click gives the other end.
        desk.go({40, 40});
        QCOMPARE(pen.take(), QStringList{});
        desk.click({50, 60});
        QCOMPARE(pen.take(), QStringList{str("draw.rectangle 10,10 50,60")});

        // Nor does the mouse bend a curve any more.
        const Pen curve(desk, DrawTool::Shape::Curve);
        desk.press({10, 10});
        QApplication::sendEvent(&desk.canvas, &out);
        desk.go({30, 30});
        QVERIFY(desk.canvas.drawing()->isBegun());
        QVERIFY(!desk.canvas.drawing()->handle());
    }

    // The marks go with the pointer at once, and stay there while the view catches up.
    void showsWhatIsSelected() {
        Desk desk(several());
        desk.canvas.setSnapping(false); // the places below are those of the pointer
        const auto marked = [&](geom::Vec2 point) {
            return hasMark(desk.canvas.grab().toImage(), desk.at(point));
        };
        const auto sharp = [&] { return QTest::qWaitFor([&] { return desk.canvas.isSharp(); }); };
        QVERIFY(sharp());
        QVERIFY(!marked({50, 50}));
        desk.click({50, 50});
        QVERIFY(!desk.canvas.isSharp());
        QVERIFY(sharp());
        QVERIFY(marked({50, 50}) && marked({150, 50}) && !marked({10, 20}) && !marked({100, 50}));

        desk.obeys = false;
        desk.press({50, 50});
        desk.go({55, 50});
        for (const double x : {60.0, 70.0, 65.0}) {
            desk.go({x, 55});
            // Without a wait for the painter.
            QVERIFY(marked({x, 55}) && marked({x + 100, 55}) && !marked({50, 40}));
            QVERIFY(hasRed(desk.canvas.grab().toImage(), desk.at({50, 40})));
        }
        QVERIFY(sharp());
        QVERIFY(marked({65, 55}) && !marked({50, 40}));
        desk.release({65, 55});
        QCOMPARE(desk.take().last(), str("move v1 by 15 5"));
        // The view follows later, and nothing jumps before.
        QVERIFY(marked({65, 55}));
        desk.move({str("v1")}, {15, 5});
        QVERIFY(marked({65, 55}));
        QVERIFY(sharp());
        QVERIFY(marked({65, 55}) && !marked({50, 40}));
        QVERIFY(!hasRed(desk.canvas.grab().toImage(), desk.at({50, 40})));

        // Others selected before the picture of them is made: the old one stays where it was.
        desk.press({65, 55});
        desk.go({75, 55});
        desk.go({85, 55});
        QTest::keyClick(&desk.canvas, Qt::Key_Escape);
        QVERIFY(marked({65, 55}) && !marked({85, 55}));
        QVERIFY(sharp());
        desk.click({100, 52});
        QVERIFY(sharp());
        QVERIFY(!marked({65, 55}));

        // Another one is taken along at once. The marks of the first do not go with it.
        desk.obeys = true;
        desk.click({65, 55});
        QVERIFY(sharp());
        desk.press({10, 20});
        desk.go({20, 20});
        desk.go({40, 20});
        QVERIFY(!marked({95, 55}));
        desk.release({40, 20});
        QCOMPARE(desk.take().last(), str("move v3 by 30 0"));
        QVERIFY(sharp());
        QVERIFY(marked({40, 20}) && !marked({65, 55}));

        // What was outside when the marks were made gets them as it comes in.
        const double edge = desk.canvas.camera().toSheet({0, 0}).x;
        desk.press({165, 55});
        desk.go({100, 55});
        desk.go({edge + 5, 55}); // its right side is still to be seen
        desk.release({edge + 5, 55});
        QVERIFY(sharp());
        desk.press({edge + 5, 55});
        desk.go({100, 55});
        desk.go({165, 55});
        QVERIFY(sharp());
        QVERIFY(marked({165, 55}) && marked({65, 55}));
        desk.release({165, 55});
    }

    // ---- Numbers

    void numbers() {
        for (const char* typed : {"1250.5", "1250,5", " 1250,50 ", "1.2505e3", "+1250.5"})
            QCOMPARE(readNumber(str(typed)), std::optional(1250.5));
        for (const char* typed :
             {"", " ", "abc", "1,250.5", "1.250,5", "1 250", "nan", "inf", "1e999", "0x10", "12mm"})
            QVERIFY2(!readNumber(str(typed)), typed);
        const QLocale usual;
        for (const auto& [locale, shown] : {std::pair(QLocale::c(), "1250.5"),
                                            std::pair(QLocale(QLocale::Lithuanian), "1250,5")}) {
            QLocale::setDefault(locale);
            QCOMPARE(numberText(1250.5), str(shown));
            for (const double value : {0.1, 1.0 / 3.0, 1e-7, 1e6, 2500.0})
                QCOMPARE(readNumber(numberText(value)), std::optional(value));
            for (const char* plain : {"0", "100000", "1000000000", "-2000000"})
                QCOMPARE(numberText(str(plain).toDouble()), str(plain));
        }
        QLocale::setDefault(usual);
    }

    void asksForTheWorkArea() {
        NewProjectDialog dialog({2500, 1250.5});
        QCOMPARE(dialog.workArea(), (doc::Size{2500, 1250.5}));
        auto* width = dialog.findChild<QLineEdit*>(str("width"));
        const auto canCreate = [&] {
            dialog.setResult(QDialog::Rejected);
            QTest::keyClick(&dialog, Qt::Key_Return);
            return dialog.result() == QDialog::Accepted;
        };
        dialog.show();
        for (const char* wrong : {"", "0", "-5", "wide", "1000001"}) {
            width->setText(str(wrong));
            QVERIFY2(!canCreate(), wrong);
        }
        width->setText(str("1000,25"));
        QVERIFY(canCreate());
        QCOMPARE(dialog.workArea(), (doc::Size{1000.25, 1250.5}));
    }

    void goesOnAfterARefusal() {
        Desk desk(sample());
        const Pen pen(desk, DrawTool::Shape::Line);
        desk.canvas.setSnapping(false);
        const auto draw = [&] {
            desk.click({20, 20});
            desk.click({60, 20});
            QTest::keyClick(&desk.canvas, Qt::Key_Return);
        };
        draw();
        QCOMPARE(pen.take(), QStringList{str("draw.line 20,20 60,20")});
        QVERIFY(!desk.canvas.drawing()->isBegun());
        desk.canvas.drawn(pen.last, std::nullopt);
        QVERIFY(desk.canvas.drawing()->isBegun());
        QTest::keyClick(&desk.canvas, Qt::Key_Return);
        QCOMPARE(pen.take(), QStringList{str("draw.line 20,20 60,20")});
        // Not over what was begun, or typed, since.
        desk.click({100, 50});
        desk.canvas.drawn(pen.last, std::nullopt);
        QCOMPARE(desk.canvas.drawing()->firstPoint(),
                 std::optional(desk.canvas.camera().toSheet(desk.at({100, 50}))));
        desk.canvas.escapeDrawing();
        draw();
        desk.canvas.typeNumber(0, 5.0);
        desk.canvas.drawn(pen.last, std::nullopt);
        QVERIFY(!desk.canvas.drawing()->isBegun() && desk.canvas.drawing()->isTyped(0));
        // Nor into another tool.
        desk.canvas.escapeDrawing();
        draw();
        const Pen other(desk, DrawTool::Shape::Curve);
        desk.canvas.drawn(pen.last, std::nullopt);
        QVERIFY(!desk.canvas.drawing()->isBegun());
        // A shape that was dragged is dragged again, and is not left at the mouse.
        const Pen shape(desk, DrawTool::Shape::Rectangle);
        desk.drag({20, 20}, {60, 50});
        desk.canvas.drawn(shape.last, std::nullopt);
        QVERIFY(!desk.canvas.drawing()->isBegun() && !desk.canvas.drawing()->outline());
    }

    void fitsWhileItDraws() {
        Desk desk(sample());
        const Pen pen(desk, DrawTool::Shape::Rectangle);
        desk.canvas.setSnapping(false);
        desk.canvas.zoomBy(2.0);
        desk.click({100, 50});
        const QPoint still = desk.at({110, 60});
        QTest::mouseMove(&desk.canvas, still);
        const double width = desk.canvas.drawing()->numbers()[2];
        desk.canvas.fitSheet();
        QVERIFY(std::abs(desk.canvas.drawing()->numbers()[2] - width) > 1.0);
        const geom::Bounds shown = desk.canvas.drawing()->outline()->bounds();
        const geom::Vec2 at = desk.canvas.camera().toSheet(still);
        QVERIFY(std::abs(shown.min.x - at.x) < 0.3 || std::abs(shown.max.x - at.x) < 0.3);

        // Only numbers: there is no pointer that anything could follow.
        const Pen line(desk, DrawTool::Shape::Line);
        desk.canvas.typeNumber(0, 30.0);
        desk.canvas.typeNumber(1, 30.0);
        desk.canvas.addPoint();
        QVERIFY(desk.canvas.drawing()->isBegun());
        desk.canvas.zoomBy(2.0);
        QVERIFY(!desk.canvas.drawing()->outline());
    }

    // The keys of the menu zoom about the middle, so another place comes under the pointer.
    void showsWhatAClickWillMakeAfterZooming() {
        Desk desk(sample());
        const Pen pen(desk, DrawTool::Shape::Rectangle);
        desk.canvas.setSnapping(false);
        desk.click({20, 20});
        const QPoint still = desk.at({60, 50});
        QTest::mouseMove(&desk.canvas, still);
        desk.canvas.zoomBy(2.0);
        const auto shown = desk.canvas.drawing()->outline();
        QVERIFY(shown);
        const geom::Bounds before = shown->bounds();
        QTest::mouseClick(&desk.canvas, Qt::LeftButton, {}, still);
        const QStringList made = pen.take();
        QCOMPARE(made.size(), 1);
        QCOMPARE(made[0], str("draw.rectangle %1,%2 %3,%4")
                              .arg(std::round(before.min.x * 100) / 100)
                              .arg(std::round(before.min.y * 100) / 100)
                              .arg(std::round(before.max.x * 100) / 100)
                              .arg(std::round(before.max.y * 100) / 100));
    }

    // Numbers that are wrong and far too large are painted as fast as others.
    void paintsAbsurdNumbers_data() {
        QTest::addColumn<double>("number");
        QTest::newRow("1e9") << 1e9;
        QTest::newRow("1e15") << 1e15;
        QTest::newRow("1e300") << 1e300;
    }
    void paintsAbsurdNumbers() {
        QFETCH(double, number);
        for (const DrawTool& tool : drawTools()) {
            Desk desk(sample());
            const Pen pen(desk, tool.shape);
            for (std::size_t i = 0; i < tool.fields.size(); ++i) {
                desk.click({20, 20});
                desk.go({60, 50});
                QElapsedTimer timer;
                timer.start();
                desk.canvas.typeNumber(i, number);
                (void)desk.canvas.grab();
                QVERIFY2(timer.elapsed() < 2000,
                         qPrintable(str("%1 %2: %3 ms")
                                        .arg(str(tool.title), str(tool.fields[i].name))
                                        .arg(timer.elapsed())));
                desk.canvas.escapeDrawing();
            }
        }
    }

    // The middle button moves the sheet with the pointer, so what is drawn stays as it is.
    void movesTheSheetWhileItDraws() {
        Desk desk(sample());
        const Pen pen(desk, DrawTool::Shape::Rectangle);
        desk.canvas.setSnapping(false);
        desk.click({20, 20});
        const QPoint from = desk.at({60, 50});
        desk.go({50, 40});
        QTest::mouseMove(&desk.canvas, from);
        QCOMPARE(desk.canvas.drawing()->numbers()[2], 40.0);
        const std::vector<double> before = desk.canvas.drawing()->numbers();
        QTest::mousePress(&desk.canvas, Qt::MiddleButton, {}, from);
        QTest::mouseMove(&desk.canvas, from + QPoint(40, 20));
        QCOMPARE(desk.canvas.drawing()->numbers(), before);
        QTest::mouseRelease(&desk.canvas, Qt::MiddleButton, {}, from + QPoint(40, 20));
        QCOMPARE(desk.canvas.drawing()->numbers(), before);
        turnWheel(desk.canvas, from + QPoint(40, 20), 1);
        QVERIFY(std::abs(desk.canvas.drawing()->numbers()[2] - before[2]) < 0.2);
        QTest::mouseClick(&desk.canvas, Qt::LeftButton, {}, from + QPoint(40, 20));
        QCOMPARE(pen.take().size(), 1);

        // Zoomed with the button down, a curve is not bent by that alone.
        const Pen curve(desk, DrawTool::Shape::Curve);
        desk.press({20, 20});
        desk.canvas.zoomBy(2.0);
        QVERIFY(!desk.canvas.drawing()->handle());
    }

    // The mouse may be elsewhere by the time the answer comes.
    void goesOnWhereTheMouseIsAfterARefusal() {
        Desk desk(sample());
        const Pen pen(desk, DrawTool::Shape::Line);
        desk.canvas.setSnapping(false);
        desk.click({20, 20});
        desk.click({60, 20});
        QTest::keyClick(&desk.canvas, Qt::Key_Return);
        desk.go({60, 60});
        desk.go({60, 70});
        desk.canvas.drawn(pen.last, std::nullopt);
        const auto outline = desk.canvas.drawing()->outline();
        QVERIFY(outline);
        QVERIFY(isNear(outline->end(), desk.canvas.camera().toSheet(desk.at({60, 70}))));
    }

    // ---- Picking places

    // As the tools for single corners do it.
    void pointsAndSelects() {
        Desk desk(several());
        QStringList said;
        bool takes = false; // as whoever is told decides
        QObject::connect(&desk.canvas, &Canvas::pointedAt, [&](geom::Vec2 p) {
            said << str("at %1").arg(p.x, 0, 'f', 0);
            desk.canvas.setTakesClick(takes);
        });
        QObject::connect(&desk.canvas, &Canvas::picked,
                         [&](geom::Vec2 p) { said << str("picked %1").arg(p.x, 0, 'f', 0); });
        QObject::connect(&desk.canvas, &Canvas::pointedNowhere, [&] { said << str("nowhere"); });
        QObject::connect(&desk.canvas, &Canvas::pickingLeft, [&] { said << str("left"); });
        const auto take = [&] { return std::exchange(said, {}); };
        desk.canvas.setPointing(true);
        QVERIFY(!desk.canvas.isPicking());

        // Where nothing is taken all is as ever.
        desk.click({50, 50});
        QCOMPARE(desk.take(), QStringList{str("select v1")});
        QVERIFY(!take().contains(str("picked 50")));
        desk.press({50, 50});
        take();
        desk.go({60, 50});
        QCOMPARE(take(), QStringList{}); // not while something is being moved
        desk.release({60, 50});
        QCOMPARE(desk.take().size(), 1);

        // The click itself finds out whether it is taken: the mouse need not have moved.
        takes = true;
        desk.click({50, 50});
        QCOMPARE(take().last(), str("picked 50"));
        QCOMPARE(desk.canvas.cursor().shape(), Qt::PointingHandCursor);
        QCOMPARE(desk.take(), QStringList{});
        // What the arrow keys do is finished before the click is looked at.
        takes = false;
        desk.go({50, 52});
        for (const Qt::Key key : {Qt::Key_Right, Qt::Key_Left})
            QTest::keyPress(&desk.canvas, key);
        takes = true;
        take();
        desk.click({50, 50});
        QCOMPARE(take().last(), str("picked 50"));
        for (const Qt::Key key : {Qt::Key_Right, Qt::Key_Left})
            QTest::keyRelease(&desk.canvas, key);
        desk.take();

        desk.click({60, 50}, Qt::ShiftModifier); // where it is now
        QVERIFY(!take().contains(str("picked 60")));
        QCOMPARE(desk.take().size(), 1);

        // The second press of a double click counts only if the first is waiting for it.
        for (const bool isHolding : {false, true}) {
            desk.canvas.setHolding(isHolding);
            desk.click({50, 50});
            QTest::mouseDClick(&desk.canvas, Qt::LeftButton, {}, desk.at({50, 50}));
            QCOMPARE(take().count(str("picked 50")), isHolding ? 2 : 1);
        }
        QCOMPARE(desk.take(), QStringList{});

        // With Shift both presses are for the selection.
        desk.canvas.setHolding(false);
        desk.click({60, 50}, Qt::ShiftModifier);
        QTest::mouseDClick(&desk.canvas, Qt::LeftButton, Qt::ShiftModifier, desk.at({60, 50}));
        desk.release({60, 50});
        QCOMPARE(desk.take().size(), 2);
        desk.canvas.setHolding(true);

        // Escape gives up what is waiting. Else it selects nothing, as ever.
        desk.click({60, 50}, Qt::ShiftModifier);
        desk.take();
        take();
        QCOMPARE(desk.chosen(), QStringList{str("v1")});
        QTest::keyClick(&desk.canvas, Qt::Key_Escape);
        QCOMPARE(take(), QStringList{str("left")});
        QCOMPARE(desk.chosen(), QStringList{str("v1")});
        desk.canvas.setHolding(false);
        QTest::keyClick(&desk.canvas, Qt::Key_Escape);
        QVERIFY(!take().contains(str("left")));
        QCOMPARE(desk.chosen(), QStringList{});

        // What is under the mouse may be another thing after a change.
        desk.go({60, 60});
        take();
        desk.show();
        QCOMPARE(take(), QStringList{str("at 60")});

        const QImage plain = desk.canvas.grab().toImage();
        desk.canvas.setMarks({{*geom::ContourBuilder({15, 5}).lineTo({90, 5}).open()}, {}});
        QVERIFY(desk.canvas.grab().toImage() != plain);
        desk.canvas.setMarks({});
        QCOMPARE(desk.canvas.grab().toImage(), plain);
        desk.canvas.setMarks({{}, geom::Vec2{50, 50}});
        QVERIFY(desk.canvas.grab().toImage() != plain);
        QVERIFY(desk.canvas.marks().corner);
        QEvent leave(QEvent::Leave);
        QCoreApplication::sendEvent(&desk.canvas, &leave);
        QCOMPARE(take().last(), str("nowhere"));
        desk.canvas.setPointing(false);
        QVERIFY(!desk.canvas.marks().corner);
        QCOMPARE(desk.canvas.cursor().shape(), Qt::CrossCursor);
        desk.go({60, 60});
        QCOMPARE(take(), QStringList{});
    }

    void picksPlaces() {
        Desk desk(several());
        QStringList said;
        const auto note = [&](const char* what) {
            return [&said, what](geom::Vec2 p) {
                said << str("%1 %2 %3").arg(str(what)).arg(p.x, 0, 'f', 1).arg(p.y, 0, 'f', 1);
            };
        };
        QObject::connect(&desk.canvas, &Canvas::pointedAt, note("at"));
        QObject::connect(&desk.canvas, &Canvas::picked, note("picked"));
        QObject::connect(&desk.canvas, &Canvas::pointedNowhere, [&] { said << str("nowhere"); });
        QObject::connect(&desk.canvas, &Canvas::pickingLeft, [&] { said << str("left"); });
        const auto take = [&] { return std::exchange(said, {}); };

        desk.click({50, 50});
        desk.go({60, 50});
        QCOMPARE(desk.take(), QStringList{str("select v1")});
        QCOMPARE(take(), QStringList{});
        desk.go({50, 50});
        QCOMPARE(desk.canvas.cursor().shape(), Qt::SizeAllCursor);

        desk.canvas.setPicking(true);
        QCOMPARE(desk.canvas.cursor().shape(), Qt::CrossCursor);
        desk.go({50, 40});
        QCOMPARE(take(), QStringList{str("at 50.0 40.0")});
        QCOMPARE(desk.canvas.cursor().shape(), Qt::CrossCursor); // it moves nothing
        // It selects and moves nothing, and draws no frame.
        desk.press({50, 40});
        QCOMPARE(take(), QStringList{str("picked 50.0 40.0")});
        desk.go({60, 40});
        desk.release({60, 40});
        desk.click({100, 50});
        QCOMPARE(take(), (QStringList{str("at 60.0 40.0"), str("picked 100.0 50.0")}));
        QCOMPARE(desk.take(), QStringList{});
        QCOMPARE(desk.chosen(), QStringList{str("v1")});
        // The second press of a double click is not one more click.
        desk.click({100, 50});
        QTest::mouseDClick(&desk.canvas, Qt::LeftButton, {}, desk.at({100, 50}));
        QCOMPARE(take().count(str("picked 100.0 50.0")), 1);

        // Something else is there once the project or the camera has changed.
        desk.go({100, 40});
        take();
        desk.show();
        QCOMPARE(take(), QStringList{str("at 100.0 40.0")});
        desk.canvas.zoomBy(2.0);
        QCOMPARE(take().size(), 1);
        desk.canvas.fitSheet();
        take();
        // With the space bar or the middle button it moves the picture only.
        QTest::keyPress(&desk.canvas, Qt::Key_Space);
        const QPointF before = desk.canvas.camera().toCanvas({0, 0});
        const QPoint from = desk.at({100, 40});
        QTest::mousePress(&desk.canvas, Qt::LeftButton, {}, from);
        QTest::mouseMove(&desk.canvas, from + QPoint(40, 0));
        QTest::mouseRelease(&desk.canvas, Qt::LeftButton, {}, from + QPoint(40, 0));
        QTest::keyRelease(&desk.canvas, Qt::Key_Space);
        QCOMPARE(desk.canvas.camera().toCanvas({0, 0}), before + QPointF(40, 0));
        QVERIFY(!said.isEmpty() && said.filter(str("picked")).isEmpty());
        take();

        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(&desk.canvas, &leave);
        QCOMPARE(take(), QStringList{str("nowhere")});
        desk.show();
        QCOMPARE(take(), QStringList{});
        // Escape gives up the tool, not the selection.
        QTest::keyClick(&desk.canvas, Qt::Key_Escape);
        QCOMPARE(take(), QStringList{str("left")});
        QCOMPARE(desk.take(), QStringList{});

        desk.canvas.setPicking(false);
        desk.go({10, 50});
        desk.click({10, 20});
        QCOMPARE(take(), QStringList{});
        QCOMPARE(desk.take(), QStringList{str("select v3")});
    }

    void marksThePiece() {
        Desk desk(std::make_shared<proto::View>(*sample()));
        desk.view->sheets[0].layers[0].colour = {0, 0, 0};
        desk.show();
        const auto image = [&] { return desk.canvas.grab().toImage(); };
        const QPointF on = desk.at({100, 20});
        desk.canvas.setPicking(true);
        QTRY_VERIFY(!hasRed(image(), on));
        desk.canvas.setPiece(*geom::ContourBuilder({80, 20}).lineTo({120, 20}).open());
        QVERIFY(hasRed(image(), on));
        QVERIFY(!hasRed(image(), desk.at({60, 20})));
        desk.canvas.setPicking(false);
        QVERIFY(!desk.canvas.piece());
        QVERIFY(!hasRed(image(), on));
    }

    void picksWithSnapping() {
        Desk desk(several());
        std::vector<geom::Vec2> picked;
        QObject::connect(&desk.canvas, &Canvas::picked, [&](geom::Vec2 p) { picked.push_back(p); });
        const auto take = [&] { return std::exchange(picked, {}); };
        using Places = std::vector<geom::Vec2>;
        desk.canvas.setPicking(true, true);
        desk.go({30.5, 29.5}); // half a mm beside the corner of v3, and 5 pixels are 1.25
        QVERIFY(desk.canvas.snap());
        QCOMPARE(desk.canvas.snap()->point, geom::Vec2(30, 30));
        desk.click({30.5, 29.5});
        QCOMPARE(take(), Places{geom::Vec2(30, 30)});
        // Ctrl means the other, for a click as well as for what is shown.
        QTest::keyPress(&desk.canvas, Qt::Key_Control);
        QVERIFY(!desk.canvas.snap());
        desk.click({30.5, 29.5}, Qt::ControlModifier);
        QCOMPARE(take(), Places{geom::Vec2(30.5, 29.5)});
        QTest::keyRelease(&desk.canvas, Qt::Key_Control);
        QVERIFY(desk.canvas.snap());
        desk.canvas.setSnapping(false);
        desk.click({30.5, 29.5});
        QCOMPARE(take(), Places{geom::Vec2(30.5, 29.5)});
        desk.canvas.setSnapping(true);
        // Where nothing is, a round number, whatever the scale.
        desk.canvas.zoomBy(1.37);
        desk.click({100, 40});
        const Places round = take();
        QCOMPARE(round.size(), std::size_t(1));
        const double steps = desk.canvas.camera().stepsPerMm();
        QCOMPARE(round[0], geom::Vec2(roundedTo(round[0].x, steps), roundedTo(round[0].y, steps)));
        QVERIFY(geom::distance(round[0], {100, 40}) < 0.5);
        // The mark goes with the pointer, and with the picking.
        desk.go({30, 30});
        QVERIFY(desk.canvas.snap());
        QEvent leave(QEvent::Leave);
        QCoreApplication::sendEvent(&desk.canvas, &leave);
        QVERIFY(!desk.canvas.snap());
        desk.go({30, 29});
        QVERIFY(desk.canvas.snap());
        desk.canvas.setPicking(false);
        QVERIFY(!desk.canvas.snap());
        // Picking without it is as it was.
        desk.canvas.setPicking(true);
        desk.go({30, 30});
        QVERIFY(!desk.canvas.snap());
    }

    void marksTheReference() {
        Desk desk(std::make_shared<proto::View>(*sample()));
        const auto isMarked = [&](geom::Vec2 at) {
            const QImage image = desk.canvas.grab().toImage();
            const QPoint middle = (QPointF(desk.at(at)) * image.devicePixelRatio()).toPoint();
            const QColor colour = image.pixelColor(middle);
            return colour.red() > 150 && colour.green() < 120 && colour.blue() > 110;
        };
        QVERIFY(!isMarked({100, 50}));
        desk.canvas.setReference(geom::Vec2(100, 50));
        QVERIFY(isMarked({100, 50}));
        // It goes along with what is dragged, before anyone else knows of that.
        desk.click({50, 50});
        desk.press({50, 50}, Qt::ControlModifier);
        desk.go({60, 50});
        desk.go({70, 50});
        QVERIFY(isMarked({120, 50}));
        QVERIFY(!isMarked({100, 50}));
        QTest::keyClick(&desk.canvas, Qt::Key_Escape);
        QVERIFY(isMarked({100, 50}));
        desk.release({70, 50});
        desk.canvas.setReference({});
        QVERIFY(!isMarked({100, 50}));
    }
};

HOBEL_WIDGET_TEST_MAIN(CanvasTest)
#include "tst_canvas.moc"
