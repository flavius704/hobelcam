// SPDX-License-Identifier: EUPL-1.2
// Camera, painter, canvas and the numbers people type.
#include "geom/shapes.h"
#include "shell/canvas.h"
#include "shell/new_project_dialog.h"
#include "shell/number_text.h"
#include "support/widget_test_main.h"

#include <QElapsedTimer>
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
};

HOBEL_WIDGET_TEST_MAIN(CanvasTest)
#include "tst_canvas.moc"
