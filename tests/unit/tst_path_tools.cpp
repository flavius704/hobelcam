// SPDX-License-Identifier: EUPL-1.2
// What the window says about the result of a path command.
#include "doc/commands.h"
#include "shell/number_text.h"
#include "shell/path_tools.h"
#include "support/peer.h"
#include "support/widget_test_main.h"

#include <QJsonArray>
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

private slots:
    void init() { QLocale::setDefault(QLocale::c()); }

    void tellsWhatChanged_data() {
        QTest::addColumn<QJsonObject>("value");
        QTest::addColumn<QString>("said");
        const QJsonArray one{str("v1")};
        QTest::newRow("nothing") << obj({{"ids", QJsonArray{}}, {"joined", 0}, {"open", 3}})
                                 << QString();
        QTest::newRow("joined") << obj({{"ids", one}, {"joined", 45}, {"closed", 10}, {"open", 3}})
                                << str("Pairs of ends joined: 45. Outlines closed: 10. "
                                       "Outlines that are open: 3.");
        QTest::newRow("all closed")
            << obj({{"ids", one}, {"joined", 1}, {"closed", 0}, {"open", 0}})
            << str("Pairs of ends joined: 1. Outlines that are open: 0.");
        QTest::newRow("closed") << obj({{"ids", one}, {"closed", 2}}) << str("Outlines closed: 2.");
        QTest::newRow("all gone") << obj({{"ids", QJsonArray{}},
                                          {"gone", one},
                                          {"removed", 1},
                                          {"shortened", 0},
                                          {"opened", 0},
                                          {"length", 160.004}})
                                  << str("Outlines removed: 1. Less to cut: 160 mm.");
        QTest::newRow("shortened") << obj({{"ids", one},
                                           {"gone", QJsonArray{}},
                                           {"removed", 0},
                                           {"shortened", 3},
                                           {"opened", 2},
                                           {"length", 12.346}})
                                   << str("Outlines shortened: 3. Of these, no longer closed: 2. "
                                          "Less to cut: 12.35 mm.");
        QTest::newRow("simpler") << obj({{"ids", one}, {"before", 200}, {"after", 12}})
                                 << str("Lines and curves: 200 before, 12 after.");
        QTest::newRow("broken") << obj({{"ids", QJsonArray{str("v1"), str("v2")}}})
                                << str("Objects from it: 2.");
        QTest::newRow("united") << obj({{"id", str("v1")}}) << str("They are one path now.");
        QTest::newRow("cut") << obj({{"cut", 3}, {"removed", 0}}) << str("Objects cut: 3.");
        QTest::newRow("cut away") << obj({{"cut", 3}, {"removed", 2}})
                                  << str("Objects cut: 3. Objects of which nothing is left: 2.");
        QTest::newRow("all cut away")
            << obj({{"cut", 0}, {"removed", 2}}) << str("Objects of which nothing is left: 2.");
        QTest::newRow("not cut") << obj({{"cut", 0}, {"removed", 0}}) << QString();
        QTest::newRow("corners") << obj({{"treated", 8}, {"skipped_total", 1}})
                                 << str("Corners changed: 8.");
        QTest::newRow("no corners") << obj({{"treated", 0}, {"skipped_total", 4}}) << QString();
        QTest::newRow("around") << obj({{"ids", one}, {"vanished", QJsonArray{}}})
                                << str("New outlines: 1.");
        QTest::newRow("too narrow") << obj({{"ids", QJsonArray{}}, {"vanished", one}}) << QString();
    }
    void tellsWhatChanged() {
        QFETCH(QJsonObject, value);
        QTEST(pathResult(value), "said");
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
        const QJsonArray corners{skipped("edge_too_short", 1),  skipped("cuts_contour", 2),
                                 skipped("no_fit", 3),          skipped("cubic_edge", 4),
                                 skipped("not_right_angle", 5), skipped("unclear_side", 6)};
        QCOMPARE(pathLeft(obj({{"skipped", corners}, {"skipped_total", 6}})),
                 str("Corners left alone, as an edge is too short: 1. "
                     "Corners left alone, as the cut would meet another part: 1. "
                     "Corners left alone, as no such arc fits: 1. "
                     "Corners left alone, as a free curve ends there: 1. "
                     "Corners left alone, as they are not at a right angle: 1. "
                     "Outlines left alone, as others cross them: 1."));
        QCOMPARE(
            pathLeft(obj({{"ids", QJsonArray{}}, {"vanished", QJsonArray{str("v1"), str("v2")}}})),
            str("Too narrow for this distance: 2."));
    }

    void findsThePlaces() {
        QVERIFY(pathPlaces({}).empty());
        const auto places = pathPlaces(
            obj({{"skipped", QJsonArray{skipped("doubled", 1), obj({{"reason", str("straight")}})}},
                 {"cuts", QJsonArray{QJsonValue(obj({{"at", QJsonArray{7, 8}}}))}}}));
        QCOMPARE(places, (std::vector<geom::Vec2>{{1, 2.5}, {7, 8}}));
    }

    // Each is a command of the project, with arguments that it has, and the usual ones are taken.
    void toolsAreComplete() {
        QCOMPARE(pathTools().size(), std::size_t(7));
        QCOMPARE(shapeTools().size(), std::size_t(8));
        doc::Registry registry;
        QVERIFY(doc::addShapeCommands(registry));
        for (const auto tools : {pathTools(), shapeTools()})
            for (const PathTool& tool : tools) {
                QVERIFY(tool.title && tool.command && tool.failed && tool.nothing);
                const doc::Command* command = registry.find(str(tool.command));
                QVERIFY2(command, tool.command);
                QJsonObject args;
                if (tool.into)
                    args.insert(str("into"), str(tool.into));
                for (const PathField& field : tool.fields) {
                    QVERIFY(field.name && field.label);
                    const QString name = str(field.argument);
                    if (field.kind == PathField::Kind::Flag)
                        args.insert(name, true);
                    else if (field.kind == PathField::Kind::Number)
                        args.insert(name, field.usual);
                    for (const PathChoice& choice : field.choices) {
                        args.insert(name, str(choice.value));
                        const auto all = pathArguments(args, {str("v1"), str("v2")});
                        // The choices that follow in the tool have no value yet.
                        if (&field == &tool.fields.back())
                            QVERIFY2(registry.check(*command, *all), choice.value);
                    }
                }
                const auto all = pathArguments(args, {str("v1"), str("v2")});
                QVERIFY2(all && registry.check(*command, *all), tool.command);
            }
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
