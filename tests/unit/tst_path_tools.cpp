// SPDX-License-Identifier: EUPL-1.2
// What the window says about the result of a path command.
#include "doc/commands.h"
#include "shell/number_text.h"
#include "shell/path_tools.h"
#include "support/peer.h"
#include "support/widget_test_main.h"

#include <QJsonArray>
#include <QKeySequence>
#include <QTest>

using namespace hobel;
using namespace hobel::shell;
using hobel::test::obj;
using hobel::test::str;

class PathToolsTest : public QObject {
    Q_OBJECT

    static QJsonObject skipped(const char* reason, double x) {
        return obj({{"reason", str(reason)}, {"at", QJsonArray{x, 2.5}}});
    }

    static const PathTool* toolFor(const QString& command) {
        for (const auto tools : {pathTools(), shapeTools(), transformTools(), arrangeTools()})
            for (const PathTool& tool : tools)
                if (command == str(tool.command))
                    return &tool;
        return nullptr;
    }

private slots:
    void init() { QLocale::setDefault(QLocale::c()); }

    void tellsWhatANumberMustBe() {
        using Range = PathField::Range;
        const auto needs = [](Range range) {
            PathField field{};
            field.range = range;
            field.least = 1.0;
            field.most = 2.5;
            return whatItNeeds(field);
        };
        QCOMPARE(needs(Range::Any), str("This needs a number."));
        QCOMPARE(needs(Range::Positive), str("This needs a number above 0."));
        QCOMPARE(needs(Range::NotNegative), str("This needs a number that is not below 0."));
        QCOMPARE(needs(Range::Between), str("This needs a number from 1 to 2.5."));
    }

    void tellsWhatChanged_data() {
        QTest::addColumn<QString>("command");
        QTest::addColumn<QJsonObject>("value");
        QTest::addColumn<QString>("said");
        const QJsonArray one{str("v1")};
        const auto row = [](const char* name, const char* command, const QJsonObject& value,
                            const char* said) {
            QTest::newRow(name) << str(command) << value << str(said);
        };
        row("nothing", "path.join", obj({{"ids", QJsonArray{}}, {"joined", 0}, {"open", 3}}), "");
        row("joined", "path.join", obj({{"ids", one}, {"joined", 45}, {"closed", 10}, {"open", 3}}),
            "Pairs of ends joined: 45. Outlines closed: 10. Outlines that are open: 3.");
        row("all closed", "path.join",
            obj({{"ids", one}, {"joined", 1}, {"closed", 0}, {"open", 0}}),
            "Pairs of ends joined: 1. Outlines that are open: 0.");
        row("closed", "path.close", obj({{"ids", one}, {"closed", 2}}), "Outlines closed: 2.");
        row("all gone", "path.remove-doubled",
            obj({{"ids", QJsonArray{}},
                 {"gone", one},
                 {"removed", 1},
                 {"shortened", 0},
                 {"opened", 0},
                 {"length", 160.004}}),
            "Outlines removed: 1. Less to cut: 160 mm.");
        row("shortened", "path.remove-doubled",
            obj({{"ids", one},
                 {"gone", QJsonArray{}},
                 {"removed", 0},
                 {"shortened", 3},
                 {"opened", 2},
                 {"length", 12.346}}),
            "Outlines shortened: 3. Of these, no longer closed: 2. Less to cut: 12.35 mm.");
        row("simpler", "path.simplify", obj({{"ids", one}, {"before", 200}, {"after", 12}}),
            "Lines and curves: 200 before, 12 after.");
        const QJsonArray two{str("v1"), str("v2")};
        row("broken", "path.break-apart", obj({{"ids", two}}), "Objects from it: 2.");
        row("united", "boolean.union", obj({{"id", str("v1")}}), "They are one path now.");
        row("in common", "boolean.intersect", obj({{"id", str("v1")}}), "They are one path now.");
        row("cut", "boolean.subtract", obj({{"cut", 3}, {"removed", 0}}), "Objects cut: 3.");
        row("cut away", "boolean.subtract", obj({{"cut", 3}, {"removed", 2}}),
            "Objects cut: 3. Objects of which nothing is left: 2.");
        row("all cut away", "boolean.subtract", obj({{"cut", 0}, {"removed", 2}}),
            "Objects of which nothing is left: 2.");
        row("not cut", "boolean.subtract", obj({{"cut", 0}, {"removed", 0}}), "");
        row("corners", "corner.fillet", obj({{"treated", 8}, {"skipped_total", 1}}),
            "Corners changed: 8.");
        row("no corners", "corner.fillet", obj({{"treated", 0}, {"skipped_total", 4}}), "");
        row("around", "path.offset", obj({{"ids", one}, {"vanished", QJsonArray{}}}),
            "New outlines: 1.");
        row("too narrow", "path.offset", obj({{"ids", QJsonArray{}}, {"vanished", one}}), "");
        // That it was turned can be seen.
        row("turned", "transform.rotate", {}, "");
        row("copied", "arrange.copy", obj({{"ids", two}}), "New objects: 2.");
        row("in a grid", "transform.array", obj({{"ids", one}}), "New objects: 1.");
        row("grouped", "arrange.group", obj({{"id", str("v3")}}), "They are one group now.");
        row("ungrouped", "arrange.ungroup", obj({{"ids", two}}), "Objects from it: 2.");
        row("made paths", "arrange.convert-to-path", obj({{"converted", 3}}),
            "Shapes and texts made into paths: 3.");
        row("were paths", "arrange.convert-to-path", obj({{"converted", 0}}), "");
    }
    void tellsWhatChanged() {
        QFETCH(QString, command);
        QFETCH(QJsonObject, value);
        const PathTool* tool = toolFor(command);
        QVERIFY(tool);
        QTEST(pathResult(*tool, obj({{"value", value}})), "said");
    }

    void measures() {
        const PathTool& turn = *toolFor(str("transform.rotate"));
        const PathTool& align = *toolFor(str("transform.align"));
        const QJsonObject args = obj({{"objects", str("v1 v2")}, {"angle", 30}});
        const PathPreview plain = pathPreview(align, args);
        QCOMPARE(plain.command, str("transform.align"));
        QCOMPARE(plain.args, args);
        const QJsonObject untouched = obj({{"value", obj({{"results", 1}})}});
        QCOMPARE(previewed(align, untouched), untouched);

        const PathPreview both = pathPreview(turn, args);
        QCOMPARE(both.command, str("project.batch"));
        const QJsonObject first = obj({{"name", str("transform.rotate")}, {"args", args}});
        const QJsonObject second =
            obj({{"name", str("query.bounds")}, {"args", obj({{"objects", str("v1 v2")}})}});
        QCOMPARE(both.args, obj({{"steps", QJsonArray{first, second}}}));
        const QJsonObject box =
            obj({{"count", 2}, {"min", QJsonArray{-10, 5}}, {"max", QJsonArray{110.004, 7.5}}});
        const auto answer = [&](const QJsonArray& changed) {
            return obj({{"changed", changed},
                        {"value", obj({{"results", QJsonArray{QJsonObject(), box}}})}});
        };
        QCOMPARE(pathResult(turn, previewed(turn, answer({str("v1")}))),
                 str("Together they will measure 120 \xd7 2.5 mm."));
        QCOMPARE(pathResult(turn, previewed(turn, answer({}))), QString());
    }

    void tellsWhatItLeft() {
        QCOMPARE(pathLeft({}), QString());
        QCOMPARE(pathLeft(obj({{"skipped", QJsonArray{}}, {"skipped_total", 0}})), QString());
        const QJsonArray some{skipped("doubled", 1), skipped("several_ends", 2),
                              skipped("doubled", 3), skipped("straight", 4)};
        QCOMPARE(pathLeft(obj({{"skipped", some}, {"skipped_total", 4}})),
                 str("Places left alone, as more than two ends meet: 1. "
                     "Places left alone, as a line seems to be drawn twice: 2. Remove what is "
                     "doubled first. Left open, as they would enclose nothing: 1."));
        // More than are named, and a reason that this window does not know.
        const QJsonArray other{skipped("straight", 1), skipped("new", 2)};
        QCOMPARE(pathLeft(obj({{"skipped", other}, {"skipped_total", 1500}})),
                 str("Left open, as they would enclose nothing: 1. "
                     "Left as they were besides these: 1499."));
        QCOMPARE(
            pathLeft(obj({{"skipped", QJsonArray{skipped("no_curve", 1)}}, {"skipped_total", 1}})),
            str("Left as they are, as no smooth curve leads from one end to the other: 1."));
        QCOMPARE(pathLeft(obj(
                     {{"skipped", QJsonArray{skipped("equally_near", 1)}}, {"skipped_total", 1}})),
                 str("Left apart, as an end has two others equally near: 1."));
        const QJsonArray corners{skipped("edge_too_short", 1), skipped("cuts_contour", 2),
                                 skipped("no_fit", 3), skipped("not_right_angle", 4),
                                 skipped("unclear_side", 5)};
        QCOMPARE(pathLeft(obj({{"skipped", corners}, {"skipped_total", 5}})),
                 str("Corners left alone, as an edge is too short: 1. "
                     "Corners left alone, as the cut would meet another part, or the outline "
                     "crosses itself there: 1. "
                     "Corners left alone, as no such arc fits: 1. "
                     "Corners left alone, as they are not at a right angle: 1. "
                     "Outlines left alone, as others cross them: 1."));
        QCOMPARE(
            pathLeft(obj({{"ids", QJsonArray{}}, {"vanished", QJsonArray{str("v1"), str("v2")}}})),
            str("Too narrow for this distance: 2."));
        QCOMPARE(pathLeft(obj({{"vanished", QJsonArray{str("v1")}}, {"vanished_total", 700000}})),
                 str("Too narrow for this distance: 700000."));
    }

    void findsThePlaces() {
        QVERIFY(pathPlaces({}).empty());
        const auto places = pathPlaces(
            obj({{"skipped", QJsonArray{skipped("doubled", 1), obj({{"reason", str("straight")}})}},
                 {"cuts", QJsonArray{QJsonValue(obj({{"at", QJsonArray{7, 8}}}))}}}));
        QCOMPARE(places, (std::vector<geom::Vec2>{{1, 2.5}, {7, 8}}));
    }

    // Each is a command of the project, with arguments that it has, and the usual ones are taken.
    void tellsAboutTheLeftover_data() {
        QTest::addColumn<QJsonObject>("value");
        QTest::addColumn<bool>("isChange");
        QTest::addColumn<QString>("said");
        const auto sides = [](double x, double y) { return QJsonArray{x, y}; };
        QTest::newRow("a line")
            << obj({{"all_free", false}, {"id", str("v2")}, {"kept", sides(1680, 1250)}}) << true
            << QStringLiteral("Leftover up to the line: 1680 \u00d7 1250 mm.");
        QTest::newRow("more with a corner")
            << obj({{"all_free", false},
                    {"id", str("v2")},
                    {"kept", sides(490, 1250)},
                    {"with_corner", sides(2000, 1000)}})
            << true
            << QStringLiteral("Leftover up to the line: 490 \u00d7 1250 mm. An L-shaped line would "
                              "keep 2000 \u00d7 1000 mm.");
        QTest::newRow("the same line")
            << obj({{"all_free", false}, {"id", str("v2")}, {"kept", sides(1680, 1250)}}) << false
            << QStringLiteral("The line is there already. Leftover up to "
                              "the line: 1680 \u00d7 1250 mm.");
        QTest::newRow("only with a corner")
            << obj({{"all_free", false}, {"with_corner", sides(2000, 1000)}}) << false
            << QStringLiteral("No straight line keeps this distance and leaves a rectangle. An "
                              "L-shaped line would keep 2000 \u00d7 1000 mm.");
        QTest::newRow("none") << obj({{"all_free", false}}) << false
                              << str("No line keeps this distance and leaves a rectangle.");
        QTest::newRow("empty") << obj({{"all_free", true}}) << false
                               << str("Nothing is drawn on this sheet, so there is nothing to cut "
                                      "off.");
        QTest::newRow("gone") << obj({{"all_free", false}, {"removed", str("v2")}}) << true
                              << str("No leftover is possible any more, so the earlier line goes.");
        QTest::newRow("gone from an empty sheet")
            << obj({{"all_free", true}, {"removed", str("v2")}}) << true
            << str("Nothing has to be cut off any more, so the earlier line goes.");
        QTest::newRow("gone with its corner")
            << obj({{"all_free", false},
                    {"removed", str("v2")},
                    {"with_corner", sides(2000, 1000)}})
            << true
            << QStringLiteral("No straight line is possible any more, so the earlier line goes. An "
                              "L-shaped line would keep 2000 \u00d7 1000 mm.");
    }
    void tellsAboutTheLeftover() {
        QFETCH(QJsonObject, value);
        QFETCH(bool, isChange);
        const PathTool& tool = *toolFor(str("path.cut-leftover"));
        QTEST(isChange ? pathResult(tool, obj({{"value", value}})) : pathNothing(tool, value),
              "said");
        QCOMPARE(pathLeft(value), QString());
        QCOMPARE(pathLeft(obj({{"hidden", 3}})),
                 str("Objects on hidden layers, which do not count: 3."));
        QCOMPARE(pathLeft(obj({{"unseen", 2}})),
                 str("Objects on the hidden layer of the line, which count: 2."));
    }

    void tellsAboutTheChops_data() {
        QTest::addColumn<QJsonObject>("value");
        QTest::addColumn<bool>("isChange");
        QTest::addColumn<QString>("said");
        QTest::addColumn<QString>("left");
        const auto value = [](int lines, int interrupted, int near, int removed) {
            return obj({{"ids", lines > 0 ? QJsonArray{str("v2")} : QJsonArray{}},
                        {"lines", lines},
                        {"interrupted", interrupted},
                        {"open_near", near},
                        {"removed", removed},
                        {"hidden", 0}});
        };
        QTest::newRow("lines") << value(3, 0, 0, 0) << true << str("Lines: 3.") << QString();
        QTest::newRow("interrupted")
            << value(3, 1, 0, 2) << true
            << str("Lines: 3. Lines that stop at a part, where the waste may still hang together: "
                   "1.")
            << QString();
        QTest::newRow("open ones")
            << value(3, 0, 2, 0) << true << str("Lines: 3.")
            << str("Open outlines that a line crosses or comes too near to, as only closed ones "
                   "are parts: 2.");
        QJsonObject beside = value(1, 0, 0, 0);
        beside.insert(str("leftover"), str("v1"));
        QTest::newRow("beside a leftover")
            << beside << true << str("Lines: 1. The rectangle of Cut Leftover stays whole.")
            << QString();
        QTest::newRow("the same") << value(3, 0, 0, 0) << false
                                  << str("The lines are there already. Lines: 3.") << QString();
        QTest::newRow("gone") << value(0, 0, 0, 3) << true << str("The earlier lines go.")
                              << QString();
        QTest::newRow("none") << value(0, 0, 0, 0) << false << str("There are no lines to draw.")
                              << QString();
    }
    void tellsAboutTheChops() {
        QFETCH(QJsonObject, value);
        QFETCH(bool, isChange);
        const PathTool& tool = *toolFor(str("path.chop-contour"));
        QTEST(isChange ? pathResult(tool, obj({{"value", value}})) : pathNothing(tool, value),
              "said");
        QTEST(pathLeft(value), "left");
    }

    void toolsAreComplete() {
        QCOMPARE(pathTools().size(), std::size_t(15));
        QCOMPARE(shapeTools().size(), std::size_t(8));
        QCOMPARE(transformTools().size(), std::size_t(10));
        QCOMPARE(arrangeTools().size(), std::size_t(6));
        doc::Registry registry;
        QVERIFY(doc::addShapeCommands(registry));
        QVERIFY(doc::addTransformCommands(registry));
        QVERIFY(doc::addArrangeCommands(registry));
        for (const auto tools : {pathTools(), shapeTools(), transformTools(), arrangeTools()})
            for (const PathTool& tool : tools) {
                QVERIFY(tool.title && tool.command && tool.failed && tool.nothing);
                const doc::Command* command = registry.find(str(tool.command));
                QVERIFY2(command, tool.command);
                QJsonObject args = fixedArguments(tool);
                QCOMPARE(args.isEmpty(), tool.fixed == nullptr);
                QCOMPARE(QKeySequence::fromString(str(tool.keys)).isEmpty(), tool.keys == nullptr);
                for (const PathField& field : tool.fields) {
                    QVERIFY(field.name && field.label);
                    const QString name = str(field.argument);
                    if (field.kind == PathField::Kind::Flag)
                        args.insert(name, true);
                    else if (field.kind != PathField::Kind::Choice) {
                        if (field.range == PathField::Range::Between)
                            QVERIFY(field.least < field.most);
                        QJsonArray point = args.value(name).toArray();
                        point.append(field.usual);
                        if (field.part != PathField::Part::Whole)
                            args.insert(name, point);
                        else if (!field.isOptional)
                            args.insert(name, field.usual);
                    }
                    for (const PathChoice& choice : field.choices) {
                        args.insert(name, str(choice.value));
                        const auto all = pathArguments(args, {str("v1"), str("v2")});
                        // The choices that follow in the tool have no value yet.
                        if (&field == &tool.fields.back())
                            QVERIFY2(registry.check(*command, *all), choice.value);
                    }
                }
                const auto all = tool.isAboutSheet
                                     ? toolArguments(tool, args, {str("s1")})
                                     : toolArguments(tool, args, {str("v1"), str("v2")});
                QVERIFY2(all && registry.check(*command, *all), tool.command);
                // The ends of what may be typed are values that the command takes.
                for (const PathField& field : tool.fields)
                    if (field.range == PathField::Range::Between)
                        for (const double end : {field.least, field.most}) {
                            QJsonObject typed = *all;
                            typed.insert(str(field.argument), end);
                            QVERIFY2(registry.check(*command, typed), field.name);
                        }
            }
    }

    // An order right behind such a tool must not be about objects that are gone by then.
    void knowsWhichLeaveFewer() {
        const QStringList leaveFewer{str("path.join"), str("path.remove-doubled"),
                                     str("boolean.union"), str("boolean.subtract"),
                                     str("boolean.intersect")};
        QStringList found;
        for (const auto tools : {pathTools(), shapeTools(), transformTools(), arrangeTools()})
            for (const PathTool& tool : tools) {
                const QString command = str(tool.command);
                QVERIFY2(leaveFewer.contains(command) ==
                             (tool.selects == PathTool::Selects::WhatIsLeft),
                         tool.command);
                if (leaveFewer.contains(command) && !found.contains(command))
                    found.append(command);
            }
        QCOMPARE(found.size(), leaveFewer.size());
    }

    void sharesOut() {
        const std::vector<doc::Id> three{str("v3"), str("v1"), str("v2")};
        QCOMPARE(pathArguments(obj({{"gap", 1}}), three),
                 obj({{"gap", 1}, {"objects", str("v3 v1 v2")}}));
        QCOMPARE(pathArguments(obj({{"cutters", str(kTopmost)}}), three),
                 obj({{"objects", str("v3 v1")}, {"cutters", str("v2")}}));
        QCOMPARE(pathArguments(obj({{"cutters", str(kAllButLowest)}}), three),
                 obj({{"objects", str("v3")}, {"cutters", str("v1 v2")}}));
        QVERIFY(!pathArguments(obj({{"cutters", str(kTopmost)}}), {str("v1")}));
        QVERIFY(!pathArguments(obj({{"cutters", str(kAllButLowest)}}), {}));
    }

    void writesLengths() {
        QCOMPARE(lengthText(1234.5678), str("1234.57"));
        QCOMPARE(lengthText(0.1), str("0.1"));
        QCOMPARE(lengthText(0.0123), str("0.012"));
        QCOMPARE(lengthText(0.0), str("0"));
        QCOMPARE(lengthText(-0.0), str("0"));
        QCOMPARE(lengthText(-3.999), str("-4"));
        QLocale::setDefault(QLocale(QLocale::Lithuanian));
        QCOMPARE(lengthText(2.5), str("2,5"));
    }
};

HOBEL_WIDGET_TEST_MAIN(PathToolsTest)
#include "tst_path_tools.moc"
