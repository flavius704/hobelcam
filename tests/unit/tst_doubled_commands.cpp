// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "geom/contour.h"
#include "support/test_main.h"

#include <QJsonArray>
#include <QTest>

#include <algorithm>
#include <cmath>

using namespace hobel;
using namespace hobel::doc;
using geom::Contour;
using geom::Segment;
using geom::Vec2;
using hobel::test::layer;
using hobel::test::sheet;

namespace {

QString str(const char* text) {
    return QString::fromLatin1(text);
}

const Registry& registry() {
    static const Registry r = [] {
        Registry made;
        for (const auto add : {addStructureCommands, addDrawCommands, addTransformCommands,
                               addArrangeCommands, addShapeCommands})
            if (const auto added = add(made); !added)
                qFatal("The commands do not follow the registry rules: %s",
                       qPrintable(added.error().message));
        return made;
    }();
    return r;
}

// s1 with l1 Cut and l2 Mark, s2 with l3. Objects drawn count from v1.
Project blank() {
    Project p;
    p.name = str("Doubled");
    p.defaultSize = {600.0, 400.0};
    p.next = {3, 4, 1};
    p.sheets = {sheet(str("s1"), str("Front"),
                      {layer(str("l1"), str("Cut")), layer(str("l2"), str("Mark"))}),
                sheet(str("s2"), str("Back"), {layer(str("l3"), str("Cut"))})};
    return p;
}

struct Drawing {
    Session session{registry(), blank()};

    // "accepted", or the code and the argument at fault.
    QString run(const char* name, const QJsonObject& args) {
        const auto reply = session.run(str(name), args, Author::Mcp);
        if (!reply) {
            value = {};
            return reply.error().argument.isEmpty()
                       ? reply.error().code
                       : reply.error().code + u'@' + reply.error().argument;
        }
        value = reply.value().value;
        const QStringList unsound = problems(session.project());
        return unsound.isEmpty() ? str("accepted") : unsound.join(u'\n');
    }
    QString on(const char* name, const char* objects, QJsonObject args = {}) {
        args[str("objects")] = str(objects);
        return run(name, args);
    }
    void rectangle(double x, double y, double width, double height, const char* on = "l1") {
        QCOMPARE(run("draw.rectangle", {{str("on"), str(on)},
                                        {str("corner"), QJsonArray{x, y}},
                                        {str("size"), QJsonArray{width, height}}}),
                 str("accepted"));
    }
    void circle(double x, double y, double radius) {
        QCOMPARE(run("draw.circle", {{str("on"), str("l1")},
                                     {str("centre"), QJsonArray{x, y}},
                                     {str("radius"), radius}}),
                 str("accepted"));
    }
    // "0,0 10,0 10,5"
    void line(const char* points, bool closed = false, const char* on = "l1") {
        QJsonArray all;
        for (const QString& point : str(points).split(u' '))
            all.append(QJsonArray{point.section(u',', 0, 0).toDouble(),
                                  point.section(u',', 1, 1).toDouble()});
        QCOMPARE(run("draw.polyline",
                     {{str("on"), str(on)}, {str("points"), all}, {str("closed"), closed}}),
                 str("accepted"));
    }
    // The ids on a layer, bottom to top, a group's in brackets.
    QString ids(const char* layerId = "l1") const {
        QStringList all;
        for (const ObjectPtr& o : findLayer(session.project(), str(layerId))->layer->objects) {
            QString text = o->id;
            if (const auto* g = std::get_if<Group>(&o->content)) {
                QStringList children;
                for (const ObjectPtr& child : g->children)
                    children << child->id;
                text += u'(' + children.join(u' ') + u')';
            }
            all << text;
        }
        return all.join(u' ');
    }
    const Path& path(const char* id) const {
        return std::get<Path>(findObject(session.project(), str(id))->object->content);
    }
    bool isLive(const char* id) const {
        return !std::holds_alternative<std::monostate>(path(id).live);
    }
    // "0,0 10,0 ~20,0 z | ...": the points of each contour, with ~ before the end of an arc, ^
    // before that of a Bézier curve, and z for the way back to the start.
    QString shape(const char* id) const {
        const auto point = [](Vec2 p) {
            const auto rounded = [](double x) { return std::round(x * 1e6) / 1e6 + 0.0; };
            return QStringLiteral("%1,%2")
                .arg(rounded(p.x), 0, 'g', 10)
                .arg(rounded(p.y), 0, 'g', 10);
        };
        QStringList all;
        for (const Contour& contour : path(id).contours) {
            QStringList points{point(contour.start())};
            for (const Segment& s : contour.segments())
                points << (s.kind() == Segment::Kind::Line  ? QString()
                           : s.kind() == Segment::Kind::Arc ? str("~")
                                                            : str("^")) +
                              point(s.end());
            if (contour.closed())
                points.back().replace(point(contour.start()), str("z"));
            all << points.join(u' ');
        }
        return all.join(str(" | "));
    }
    // What a result field with ids holds.
    QString made(const char* field = "ids") const {
        QStringList all;
        for (const QJsonValue& id : value.value(str(field)).toArray())
            all << id.toString();
        return all.join(u' ');
    }
    // Numbers of the result, in the order they are named.
    QString counts(const char* fields) const {
        QStringList all;
        for (const QString& field : str(fields).split(u' '))
            all << QString::number(value.value(field).toInt(-1));
        return all.join(u' ');
    }

    // "v1/0 5,0 10 gone; ...": what was taken away.
    QString cuts() const {
        QStringList all;
        for (const QJsonValue& one : value.value(str("cuts")).toArray()) {
            const QJsonArray at = one[str("at")].toArray();
            const auto rounded = [](const QJsonValue& x) {
                return QString::number(std::round(x.toDouble() * 1e6) / 1e6 + 0.0, 'g', 10);
            };
            all << QStringLiteral("%1/%2 %3,%4 %5%6")
                       .arg(one[str("object")].toString())
                       .arg(one[str("contour")].toInt(-1))
                       .arg(rounded(at[0]), rounded(at[1]), rounded(one[str("length")]),
                            one[str("gone")].toBool() ? str(" gone") : QString());
        }
        return all.join(str("; "));
    }

    QJsonObject value;
};

#define ACCEPTED(call) QCOMPARE(call, str("accepted"))

struct Watch : RunWatch {
    bool isCancelled() const override { return asked >= stop; }
    void progress(std::optional<double> fraction, const QString&) override {
        ++asked;
        rises = rises && fraction && *fraction >= last && *fraction <= 1.0;
        last = fraction.value_or(0.0);
    }
    std::optional<Error> admit(const Reply&, const Project*) override { return {}; }
    int stop = 1'000'000;
    int asked = 0;
    double last = 0.0;
    bool rises = true;
};

constexpr const char* kName = "path.remove-doubled";

Contour open(std::vector<Vec2> points) {
    std::vector<Segment> segments;
    for (std::size_t i = 1; i < points.size(); ++i)
        segments.push_back(Segment::line(points[i - 1], points[i]));
    return *Contour::fromSegments(std::move(segments), false);
}

} // namespace

class TestDoubledCommands : public QObject {
    Q_OBJECT

private slots:
    void sameTwice() {
        Drawing d;
        d.rectangle(0, 0, 40, 20);
        d.line("5,5 9,5");
        d.rectangle(0, 0, 40, 20);
        d.circle(100, 100, 10);
        d.circle(100, 100, 10);
        const Project before = d.session.project();
        ACCEPTED(d.on(kName, "all"));
        QCOMPARE(d.ids(), str("v2 v3 v5"));
        QVERIFY(d.isLive("v3"));
        QVERIFY(d.isLive("v5"));
        QCOMPARE(d.made("ids"), QString());
        QCOMPARE(d.made("gone"), str("v1 v4"));
        QCOMPARE(d.counts("removed shortened opened"), str("2 0 0"));
        QVERIFY(std::abs(d.value.value(str("length")).toDouble() - (120.0 + 62.831853)) < 1e-5);
        QCOMPARE(d.value.value(str("cuts")).toArray().size(), 2);
        QVERIFY(d.cuts().startsWith(str("v4/0 ")));
        QVERIFY(d.cuts().contains(str(" gone; v1/0 ")));
        QVERIFY(d.cuts().endsWith(str(" 120 gone")));

        // One contour that goes round twice stays closed.
        Drawing twice;
        twice.line("0,0 10,0 10,10 0,10 0,0 10,0 10,10 0,10", true);
        ACCEPTED(twice.on(kName, "all"));
        QCOMPARE(twice.shape("v1"), str("0,0 10,0 10,10 0,10 z"));
        QCOMPARE(twice.counts("removed shortened opened"), str("0 1 0"));

        // One step to undo, and nothing left to do afterwards.
        const qint64 revision = d.session.revision();
        ACCEPTED(d.on(kName, "all"));
        QCOMPARE(d.session.revision(), revision);
        QCOMPARE(d.counts("removed shortened opened"), str("0 0 0"));
        QCOMPARE(d.value.value(str("length")).toDouble(-1.0), 0.0);
        QCOMPARE(d.cuts(), QString());
        ACCEPTED(d.run("project.undo", {}));
        QCOMPARE(d.ids(), str("v1 v2 v3 v4 v5"));
        QCOMPARE(d.session.project().sheets, before.sheets);
    }

    void overlaps() {
        Drawing d;
        d.line("0,0 30,0");
        d.line("20,0 45,0 45,9");
        ACCEPTED(d.on(kName, "all"));
        QCOMPARE(d.ids(), str("v1 v2"));
        QCOMPARE(d.shape("v1"), str("0,0 20,0"));
        QCOMPARE(d.shape("v2"), str("20,0 45,0 45,9"));
        QCOMPARE(d.made("ids"), str("v1"));
        QCOMPARE(d.made("gone"), QString());
        QCOMPARE(d.counts("removed shortened opened"), str("0 1 0"));
        QCOMPARE(d.cuts(), str("v1/0 25,0 10"));

        // Equally long: the upper one stays whole.
        Drawing equal;
        equal.line("20,0 50,0");
        equal.line("0,0 30,0");
        ACCEPTED(equal.on(kName, "all"));
        QCOMPARE(equal.shape("v1"), str("30,0 50,0"));
        QCOMPARE(equal.shape("v2"), str("0,0 30,0"));
    }

    // Two parts side by side with a common edge.
    void commonEdge() {
        Drawing d;
        d.rectangle(0, 0, 40, 20);
        d.rectangle(40, 0, 30, 20);
        ACCEPTED(d.on(kName, "all", {{str("whole_only"), true}}));
        QCOMPARE(d.counts("removed shortened opened"), str("0 0 0"));
        QVERIFY(d.isLive("v2"));
        ACCEPTED(d.on(kName, "all"));
        QVERIFY(d.isLive("v1"));
        QVERIFY(!d.isLive("v2"));
        QCOMPARE(d.shape("v2"), str("40,0 70,0 70,20 40,20"));
        QCOMPARE(d.counts("removed shortened opened"), str("0 1 1"));
        QCOMPARE(d.cuts(), str("v2/0 40,10 20"));
    }

    void wholeOnly() {
        Drawing d;
        d.rectangle(0, 0, 40, 20);
        d.line("0,0 25,0");
        d.line("30,0 60,0");
        ACCEPTED(d.on(kName, "all", {{str("whole_only"), true}}));
        QCOMPARE(d.ids(), str("v1 v3"));
        QCOMPARE(d.made("gone"), str("v2"));
        QCOMPARE(d.shape("v3"), str("30,0 60,0"));
    }

    // The same line may be engraved on one layer and cut on another. If one has to go, it is the
    // one that cannot be seen under the other.
    void layersAndSheets() {
        Drawing d;
        d.line("0,0 30,0");
        d.line("0,0 30,0", false, "l2");
        d.line("0,0 30,0", false, "l3");
        d.line("10,0 20,0", false, "l3");
        ACCEPTED(d.on(kName, "all"));
        QCOMPARE(d.made("gone"), str("v4"));
        ACCEPTED(d.on(kName, "all", {{str("across_layers"), true}}));
        QCOMPARE(d.made("gone"), str("v1"));
        QCOMPARE(d.ids("l1"), QString());
        QCOMPARE(d.ids("l2"), str("v2"));
        QCOMPARE(d.ids("l3"), str("v3"));
    }

    void onlyWhatIsChosen() {
        Drawing d;
        d.line("0,0 30,0");
        d.line("0,0 30,0");
        d.line("0,0 30,0");
        ACCEPTED(d.on(kName, "v2"));
        QCOMPARE(d.made("gone"), QString());
        ACCEPTED(d.on(kName, "v3 v2"));
        QCOMPARE(d.made("gone"), str("v2"));
        QCOMPARE(d.ids(), str("v1 v3"));
        QCOMPARE(d.on(kName, "v9"), str("not_found@objects"));
        ACCEPTED(d.run("layer.lock", {{str("id"), str("l1")}}));
        QCOMPARE(d.on(kName, "v1 v3"), str("locked@objects"));
    }

    // Paths within groups, also of the same object, and a group of which nothing is left.
    void groups() {
        Drawing d;
        d.line("0,0 30,0");
        d.line("10,0 15,0");
        d.line("0,0 30,0");
        d.line("50,0 50,9");
        d.line("0,0 30,0");
        ACCEPTED(d.on("arrange.group", "v1 v2"));
        ACCEPTED(d.on("arrange.group", "v3 v4 v5"));
        QCOMPARE(d.ids(), str("v6(v1 v2) v7(v3 v4 v5)"));
        ACCEPTED(d.on(kName, "all"));
        QCOMPARE(d.ids(), str("v7(v4 v5)"));
        QCOMPARE(d.made("ids"), str("v7"));
        QCOMPARE(d.made("gone"), str("v6"));
        QCOMPARE(d.counts("removed shortened"), str("3 0"));
        QVERIFY(d.cuts().contains(str("v2/0 ")));
    }

    // The number of a contour is the one it had.
    void contoursOfOnePath() {
        const std::vector<Contour> contours{open({{0, 0}, {30, 0}}), open({{0, 0}, {30, 0}}),
                                            open({{0, 9}, {30, 9}}), open({{10, 9}, {50, 9}})};
        Project p = blank();
        p.next.object = 2;
        const Object object{str("v1"), Path{contours, {}, {}, {}}, {}};
        p.sheets[0] = sheet(str("s1"), str("Front"),
                            {layer(str("l1"), str("Cut"), {std::make_shared<Object>(object)})});
        Drawing d{Session{registry(), p}, {}};
        ACCEPTED(d.on(kName, "v1"));
        QCOMPARE(d.shape("v1"), str("0,0 30,0 | 0,9 10,9 | 10,9 50,9"));
        QCOMPARE(d.cuts(), str("v1/1 0,0 30 gone; v1/2 20,9 20"));
        QCOMPARE(d.made("ids"), str("v1"));
    }

    // On two layers, so that the progress has to go on from one to the other.
    void cancelled() {
        const auto drawn = [] {
            Drawing d;
            for (const char* on : {"l1", "l2"})
                for (int i = 0; i < 40; ++i)
                    d.line(i % 2 ? "0,0 30,0" : "0,5 30,5", false, on);
            return d;
        };
        const auto asked = [](Drawing& d, Watch& watch) {
            const auto reply =
                d.session.run(str(kName), {{str("objects"), str("all")}}, Author::Mcp, 0, &watch);
            return reply ? str("accepted") : reply.error().code;
        };
        Drawing whole = drawn();
        Watch watch;
        QCOMPARE(asked(whole, watch), str("accepted"));
        QVERIFY(watch.rises);
        QVERIFY2(watch.asked >= 2, QByteArray::number(watch.asked));
        QVERIFY2(watch.last > 0.5, QByteArray::number(watch.last));
        for (int stop = 1; stop <= watch.asked; ++stop) {
            Drawing d = drawn();
            Watch impatient;
            impatient.stop = stop;
            QCOMPARE(asked(d, impatient), str("cancelled"));
            QCOMPARE(d.ids("l1").split(u' ').size(), 40);
        }
    }

    // Nothing is half done when there is too much to look at.
    void limit() {
        std::vector<ObjectPtr> lines;
        for (int i = 0; i < 4000; ++i) {
            const double y = double(i) * 1e-6;
            const Object line{QStringLiteral("v%1").arg(i + 1),
                              Path{{open({{0, y}, {30, 5.0 + 0.01 * i}})}, {}, {}, {}},
                              {}};
            lines.push_back(std::make_shared<Object>(line));
        }
        Project p = blank();
        p.next.object = 4001;
        p.sheets[0] = sheet(str("s1"), str("Front"), {layer(str("l1"), str("Cut"), lines)});
        Drawing d{Session{registry(), p}, {}};
        QCOMPARE(d.on(kName, "all"), str("limit@objects"));
        QCOMPARE(d.ids().split(u' ').size(), 4000);
    }

    void tooMany() {
        Drawing d;
        QJsonArray steps;
        for (int i = 0; i < 1024; ++i)
            steps.append(QJsonObject{
                {str("name"), str("draw.line")},
                {str("args"), QJsonObject{{str("on"), str("l1")},
                                          {str("from"), QJsonArray{0, i % 512}},
                                          {str("to"), QJsonArray{9, i % 512}}}}});
        ACCEPTED(d.run("project.batch", {{str("steps"), steps}}));
        ACCEPTED(d.run("project.batch", {{str("steps"), steps}}));
        ACCEPTED(d.on(kName, "all"));
        QCOMPARE(d.counts("removed"), str("1536"));
        QCOMPARE(d.value.value(str("cuts")).toArray().size(), 1024);
        QCOMPARE(d.value.value(str("gone")).toArray().size(), 1536);
        QCOMPARE(d.ids().split(u' ').size(), 512);
    }
};

HOBEL_TEST_MAIN(TestDoubledCommands)
#include "tst_doubled_commands.moc"
