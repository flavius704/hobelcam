// SPDX-License-Identifier: EUPL-1.2
// The reviewer's own tests of M6-09: for every kind of file, what project.import says about
// layers_by has to be what it does with it, and the dialog has to offer just that.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "hobel/file_reader.h"
#include "proto/registry.h"
#include "shell/import_dialog.h"
#include "shell/project_client.h"
#include "support/peer.h"
#include "support/small_pdf.h"
#include "support/widget_test_main.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QLabel>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>

#include <memory>
#include <optional>

using namespace hobel;
using namespace hobel::doc;
using namespace Qt::StringLiterals;
using shell::ImportDialog;
using shell::ProjectClient;

namespace {

template <typename Condition> bool until(Condition condition) {
    return QTest::qWaitFor(condition, 20000);
}

QByteArray littleEndian(quint32 value) {
    QByteArray bytes;
    for (int i = 0; i < 4; ++i)
        bytes += char(value >> (8 * i) & 0xff);
    return bytes;
}

// With the header that says where the PostScript is, and a preview behind it.
QByteArray withPreview(const QByteArray& postScript) {
    const QByteArray preview(64, 'p');
    return "\xc5\xd0\xd3\xc6" + littleEndian(30) + littleEndian(quint32(postScript.size())) +
           littleEndian(0) + littleEndian(0) + littleEndian(30 + quint32(postScript.size())) +
           littleEndian(quint32(preview.size())) + "\xff\xff" + postScript + preview;
}

const QByteArray kSvg = "<svg xmlns='http://www.w3.org/2000/svg' width='90mm' height='90mm' "
                        "viewBox='0 0 90 90'><path d='M1 1H9' stroke='#ff0000'/>"
                        "<path d='M1 5H9' stroke='#00ff00'/></svg>";

QByteArray dxf(int units = 4) {
    return "0\nSECTION\n2\nHEADER\n9\n$INSUNITS\n70\n" + QByteArray::number(units) +
           "\n0\nENDSEC\n0\nSECTION\n2\nENTITIES\n"
           "0\nLINE\n8\nCut\n62\n1\n10\n1\n20\n2\n11\n4\n21\n6\n"
           "0\nLINE\n8\nCut\n62\n3\n10\n1\n20\n3\n11\n4\n21\n7\n0\nENDSEC\n0\nEOF\n";
}

// Two lines of different colours on the layer Panel, on each page.
QByteArray pdf(int pages) {
    QByteArray bytes =
        hobel::test::smallPdf(QList<QByteArray>(pages, "/OC /A BDC 1 0 0 RG 0 0 m 20 10 l S "
                                                       "0 0 1 RG 0 0 m 5 5 l S EMC"));
    // That nothing is where the table says is repaired.
    bytes.replace("/Resources << >>", "/Resources << /Properties << /A 90 0 R >> >>");
    bytes.replace("/Type /Catalog", "/Type /Catalog /OCProperties << /OCGs [90 0 R] "
                                    "/D << /Order [90 0 R] >> >>");
    return bytes.replace("xref\n0 ", "90 0 obj\n<< /Type /OCG /Name (Panel) >>\nendobj\nxref\n0 ");
}

QByteArray oldAi(const QByteArray& drawing) {
    return "%!PS-Adobe-3.0 EPSF-3.0\n%%Creator: Adobe Illustrator(TM) 5.0\n"
           "%%BoundingBox: 0 0 72 72\n%AI5_FileFormat 1.2\n%%EndSetup\n" +
           drawing + "%%Trailer\n%%EOF\n";
}
const QByteArray kAiLines = "1 0 0 XA\n0 0 m 72 0 L S\n0 1 0 XA\n0 72 m 72 72 L S\n";
QByteArray onLayer(const QByteArray& lines) {
    return "%AI5_BeginLayer\n1 1 1 1 0 0 0 79 128 255 Lb\n(Panel) Ln\n" + lines +
           "LB\n%AI5_EndLayer--\n";
}

QByteArray postScript(int pages, const char* start = "%!PS-Adobe-3.0\n") {
    QByteArray bytes = start;
    for (int i = 0; i < pages; ++i)
        bytes += "1 0 0 setrgbcolor 10 20 moveto 60 20 lineto stroke\n"
                 "0 0 1 setrgbcolor 10 30 moveto 60 30 lineto stroke\nshowpage\n";
    return bytes + "%%EOF\n";
}

QByteArray wmf() {
    return QByteArray::fromHex("D7CDC69A000000000000C000C0006000000000000000"
                               "0100090000030000000000000000000000000500000014"
                               "02C0006000050000001302"
                               "6000C000030000000000");
}

QByteArray cdr(int pages) {
    QByteArray bytes("RIFF\0\0\0\0CDRC", 12);
    for (int i = 0; i < pages; ++i)
        bytes += QByteArray(i > 0 ? "---\n" : "") +
                 "width='2in' height='1in' viewBox='0 0 144 72'>\n"
                 "<path d='M0,36 L72,36' style='' fill='none' stroke='#ff0000'/>\n"
                 "<path d='M0,50 L72,50' style='' fill='none' stroke='#00ff00'/>\n";
    return bytes;
}

} // namespace

class ReviewLayersBy : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    Registry m_registry;

    QString write(const QString& name, const QByteArray& bytes) const {
        QFile file(m_dir.filePath(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            qFatal("Cannot write into the temporary folder");
        return file.fileName();
    }
    Result<Reply> import(const QString& file, QJsonObject how = {}) const {
        Session session(m_registry, hobel::test::emptyProject());
        how.insert(u"sheet"_s, u"s1"_s);
        how.insert(u"file"_s, file);
        return session.run(u"project.import"_s, how, Author::Mcp, 0);
    }
    // "yes", "no", or what is wrong with the answer.
    static QString takes(const Result<Reply>& reply) {
        if (!reply)
            return reply.error().code + u' ' + reply.error().argument;
        const QJsonValue value = reply.value().value.value(u"takes_layers_by"_s);
        return !value.isBool() ? u"not said"_s : value.toBool() ? u"yes"_s : u"no"_s;
    }

    // The dialog on a project of its own.
    struct Import {
        std::unique_ptr<ProjectClient> client;
        std::unique_ptr<ImportDialog> dialog;

        explicit Import(const QString& file) {
            const auto registry = proto::Registry::open();
            client = std::make_unique<ProjectClient>(
                registry.value(), proto::ProjectPath::untitled(), proto::Mode::New,
                QStringLiteral(HOBEL_PROGRAM),
                shell::ClientTimes{.find = hobel::test::patientTimes()});
            client->start();
            if (!until([&] { return client->view() != nullptr; }))
                qFatal("No project");
            open(file);
        }
        void open(const QString& file) {
            dialog = std::make_unique<ImportDialog>(*client, file, u"s1"_s, Size{600, 400});
            dialog->show();
        }
        ~Import() {
            dialog.reset();
            client->close({{u"discard"_s, true}}, [](const auto&) {});
            (void)until([&] { return client->state() == ProjectClient::State::Ended; });
        }
        // Blocks until it was carried out.
        QString run(const QString& name, const QJsonObject& args) const {
            std::optional<QString> code;
            client->command(name, args, [&](const ProjectClient::Outcome& outcome) {
                const auto* error = std::get_if<proto::RpcError>(&outcome);
                code = error ? error->code() : QString();
            });
            return until([&] { return code.has_value(); }) ? *code : u"no reply"_s;
        }
        template <typename Widget> Widget& part(const char* name) const {
            return *dialog->findChild<Widget*>(QLatin1String(name));
        }
        QPushButton& button() const {
            for (QPushButton* one : dialog->findChildren<QPushButton*>())
                if (one->text().remove(u'&') == u"Import")
                    return *one;
            qFatal("no button");
        }
        QString warning() const { return part<QLabel>("warning").text(); }
        QComboBox& layersBy() const { return part<QComboBox>("layersBy"); }
        void byColour() const { layersBy().setCurrentIndex(layersBy().findData(u"colour"_s)); }
        int layers() const { return part<QTreeWidget>("layers").topLevelItemCount(); }
        // Until there is an answer. Whether it can be imported.
        bool answers() const {
            return until([&] { return button().isEnabled() || !warning().isEmpty(); }) &&
                   button().isEnabled();
        }
    };

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        QVERIFY(addImportCommand(m_registry, host::readDrawing));
        // The host inherits it.
        const QString bin = m_dir.filePath(u"bin"_s);
        QVERIFY(QDir().mkpath(bin));
        QVERIFY(QFile::copy(QStringLiteral(HOBEL_STUB_CDR), bin + u"/cdr2xhtml"_s));
        QVERIFY(QFile::copy(QStringLiteral(HOBEL_STUB_DWG2DXF), bin + u"/dwg2dxf"_s));
        qputenv("HOBEL_CONVERTERS", bin.toLocal8Bit());
    }
    void cleanupTestCase() { qunsetenv("HOBEL_CONVERTERS"); }

    void kinds_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<bool>("canSort");
        QTest::addColumn<int>("pages");
        QTest::addColumn<bool>("isEmpty");
        const auto row = [](const char* name, const QByteArray& bytes, bool canSort, int pages = 0,
                            bool isEmpty = false) {
            QTest::newRow(name) << bytes << canSort << pages << isEmpty;
        };
        row("svg", kSvg, false);
        row("svg empty",
            "<svg xmlns='http://www.w3.org/2000/svg' width='9mm' height='9mm' "
            "viewBox='0 0 9 9'/>",
            false, 0, true);
        row("dxf", dxf(), false);
        row("dwg", QByteArray("AC1032\0", 7) + dxf(), false);
        row("cdr", cdr(1), false, 1);
        row("cdr of 2 pages", cdr(2), false, 2);
        row("wmf", wmf(), false);
        row("pdf", pdf(1), true, 1);
        row("pdf of 2 pages", pdf(2), true, 2);
        row("pdf empty", hobel::test::smallPdf({""}), true, 1, true);
        row("old ai", oldAi(onLayer(kAiLines)), true);
        row("old ai no layers", oldAi(kAiLines), true);
        row("old ai with preview", withPreview(oldAi(onLayer(kAiLines))), true);
        row("old ai empty", oldAi(""), true, 0, true);
        row("eps",
            postScript(1, "%!PS-Adobe-3.0 EPSF-3.0\n%%BoundingBox: 0 0 100 100\n"
                          "%%EndComments\n"),
            true, 1);
        row("ps of 2 pages", postScript(2), true, 2);
    }

    void kinds() {
        QFETCH(const QByteArray, bytes);
        QFETCH(const bool, canSort);
        QFETCH(const int, pages);
        const QString kind = QString::fromLatin1(QTest::currentDataTag());
        const QString file = write(u"in"_s, bytes);
        const QString wanted = canSort ? u"yes"_s : u"no"_s;
        const auto plain = import(file);
        if (!plain && plain.error().code == u"missing_converter")
            QSKIP("Ghostscript is not installed");
        QCOMPARE(takes(plain), wanted);
        QCOMPARE(plain.value().value.value(u"pages"_s).toInt(), pages);
        QCOMPARE(takes(import(file, {{u"layers_by"_s, u"file"_s}})), wanted);
        // It is not said in vain, and only of WMF files it is not said that they can be sorted
        // though nobody refuses it.
        const auto sorted = import(file, {{u"layers_by"_s, u"colour"_s}});
        QCOMPARE(takes(sorted), canSort          ? u"yes"_s
                                : kind == u"wmf" ? u"no"_s
                                                 : u"unsupported_option layers_by"_s);
        if (kind == u"wmf")
            QCOMPARE(sorted.value().value.value(u"layers"_s),
                     plain.value().value.value(u"layers"_s));
        if (pages > 1)
            QCOMPARE(takes(import(file, {{u"page"_s, 2}})), wanted);
    }

    void dialogs_data() { kinds_data(); }
    void dialogs() {
        QFETCH(const QByteArray, bytes);
        QFETCH(const bool, canSort);
        QFETCH(const int, pages);
        QFETCH(const bool, isEmpty);
        Import import(write(u"in"_s, bytes));
        // Nobody knows yet.
        QVERIFY(!import.layersBy().isVisible());
        const bool isShown = import.answers();
        if (import.warning().contains(u"needs Ghostscript"))
            QSKIP("Ghostscript is not installed");
        QVERIFY2(isShown != isEmpty, qPrintable(import.warning()));
        QCOMPARE(import.layersBy().isVisible(), canSort);
        QCOMPARE(import.part<QSpinBox>("page").isVisible(), pages > 1);
        if (isEmpty)
            return;
        if (pages > 1) {
            import.part<QSpinBox>("page").setValue(2);
            QVERIFY2(import.answers(), qPrintable(import.warning()));
            QCOMPARE(import.layersBy().isVisible(), canSort);
        }
        if (canSort) {
            import.byColour();
            QVERIFY2(import.answers(), qPrintable(import.warning()));
            QVERIFY(import.layersBy().isVisible());
            QCOMPARE(import.layers(), 2);
            // The choice holds when something else is chosen.
            auto& units = import.part<QComboBox>("units");
            units.setCurrentIndex(units.findData(u"inch"_s));
            QVERIFY2(import.answers(), qPrintable(import.warning()));
            QCOMPARE(import.layers(), 2);
        }
        const int shown = import.layers();
        const std::size_t before = import.client->view()->sheets[0].layers.size();
        QSignalSpy imported(import.dialog.get(), &ImportDialog::imported);
        import.button().click();
        QVERIFY(until([&] { return !imported.isEmpty() || !import.warning().isEmpty(); }));
        QVERIFY2(!imported.isEmpty(), qPrintable(import.warning()));
        QVERIFY(until([&] {
            return import.client->view()->sheets[0].layers.size() == before + std::size_t(shown);
        }));
    }

    // Refused at first, so nothing is known of the file before the second look.
    void refusedAtFirst() {
        Import import(write(u"in"_s, dxf(0)));
        QVERIFY(!import.answers());
        QVERIFY(!import.layersBy().isVisible());
        auto& units = import.part<QComboBox>("units");
        units.setCurrentIndex(units.findData(u"mm"_s));
        QVERIFY2(import.answers(), qPrintable(import.warning()));
        QVERIFY(!import.layersBy().isVisible());

        QCOMPARE(import.run(u"layer.add"_s, {{u"sheet"_s, u"s1"_s}, {u"name"_s, u"Panel"_s}}),
                 QString());
        QVERIFY(until([&] { return import.client->view()->sheets[0].layers.size() == 2; }));
        QCOMPARE(
            import.run(u"layer.lock"_s, {{u"id"_s, import.client->view()->sheets[0].layers[1].id}}),
            QString());
        for (const QByteArray& bytes : {oldAi(onLayer(kAiLines)), pdf(1)}) {
            import.open(write(u"in"_s, bytes));
            QVERIFY(!import.answers());
            QVERIFY2(import.warning().contains(u"locked"), qPrintable(import.warning()));
            import.part<QCheckBox>("merge").click();
            QVERIFY2(import.answers(), qPrintable(import.warning()));
            QVERIFY(import.layersBy().isVisible());
        }
    }

    // Somebody saves the drawing again in another format while the dialog is open.
    void fileBecomesAnother() {
        const QString file = write(u"in"_s, oldAi(onLayer(kAiLines)));
        Import import(file);
        QVERIFY(import.answers());
        import.byColour();
        QVERIFY(import.answers());
        write(u"in"_s, dxf());
        auto& units = import.part<QComboBox>("units");
        units.setCurrentIndex(units.findData(u"mm"_s));
        // It is refused, but there is a way out.
        QVERIFY(!import.answers());
        QVERIFY(import.layersBy().isVisible() && import.layersBy().isEnabled());
        import.layersBy().setCurrentIndex(import.layersBy().findData(u"file"_s));
        QVERIFY2(import.answers(), qPrintable(import.warning()));
    }

    // The same with a file that had pages, or was said to have one. Older than M6-09.
    void fileLosesItsPages() {
        Import import(write(u"in"_s, pdf(1)));
        QVERIFY(import.answers());
        write(u"in"_s, oldAi(onLayer(kAiLines)));
        auto& units = import.part<QComboBox>("units");
        units.setCurrentIndex(units.findData(u"mm"_s));
        QVERIFY2(import.answers(), qPrintable(import.warning()));
    }

    // With another page chosen, and again with nothing touched before the button.
    void fileLosesTheChosenPage() {
        for (const bool isLate : {false, true}) {
            Import import(write(u"in"_s, pdf(3)));
            QVERIFY(import.answers());
            auto& page = import.part<QSpinBox>("page");
            page.setValue(3);
            QVERIFY2(import.answers(), qPrintable(import.warning()));
            write(u"in"_s, oldAi(onLayer(kAiLines)));
            QSignalSpy imported(import.dialog.get(), &ImportDialog::imported);
            if (isLate) {
                import.button().click();
            } else {
                auto& units = import.part<QComboBox>("units");
                units.setCurrentIndex(units.findData(u"mm"_s));
            }
            QVERIFY2(import.answers(), qPrintable(import.warning()));
            QVERIFY(!page.isVisible());
            QCOMPARE(import.layers(), 1);
            QVERIFY(imported.isEmpty());
            import.button().click();
            QVERIFY(until([&] { return !imported.isEmpty(); }));
            // And a file with pages has them again.
            import.open(write(u"in"_s, pdf(2)));
            QVERIFY(import.answers());
            QVERIFY(import.part<QSpinBox>("page").isVisible());
        }
    }

    // By the reviewer of M6-11, all in the same dialog: the pages go and come back, and a file
    // that has pages keeps the chosen one.
    void pagesGoAndComeBack() {
        Import import(write(u"in"_s, pdf(3)));
        QVERIFY(import.answers());
        auto& page = import.part<QSpinBox>("page");
        auto& units = import.part<QComboBox>("units");
        const auto look = [&](const char16_t* unit) {
            units.setCurrentIndex(units.findData(QString(unit)));
            return import.answers();
        };
        page.setValue(3);
        QVERIFY(import.answers());
        QVERIFY2(look(u"mm"), qPrintable(import.warning()));
        QCOMPARE(page.value(), 3);
        for (const QByteArray& pageless : {dxf(), kSvg, wmf(), oldAi(onLayer(kAiLines))}) {
            write(u"in"_s, pageless);
            QVERIFY2(look(u"in"), qPrintable(import.warning()));
            QVERIFY(!page.isVisible());
            write(u"in"_s, pdf(2));
            QVERIFY2(look(u"mm"), qPrintable(import.warning()));
            QVERIFY(page.isVisible());
            QCOMPARE(page.maximum(), 2);
            QCOMPARE(page.value(), 1);
            page.setValue(2);
            QVERIFY2(import.answers(), qPrintable(import.warning()));
        }
    }

    // Two things of the old file do not fit the new one, which must not go round in circles.
    void neitherPagesNorColours() {
        Import import(write(u"in"_s, pdf(2)));
        QVERIFY(import.answers());
        import.byColour();
        QVERIFY(import.answers());
        write(u"in"_s, dxf());
        auto& units = import.part<QComboBox>("units");
        units.setCurrentIndex(units.findData(u"mm"_s));
        QVERIFY(!import.answers());
        QVERIFY2(import.warning().contains(u"colour"), qPrintable(import.warning()));
        QVERIFY(!import.part<QSpinBox>("page").isVisible());
        import.layersBy().setCurrentIndex(import.layersBy().findData(u"file"_s));
        QVERIFY2(import.answers(), qPrintable(import.warning()));
        QSignalSpy imported(import.dialog.get(), &ImportDialog::imported);
        import.button().click();
        QVERIFY(until([&] { return !imported.isEmpty(); }));
    }

    // Fewer pages than the chosen one: that is no reason to forget them.
    void fewerPages() {
        Import import(write(u"in"_s, pdf(3)));
        QVERIFY(import.answers());
        auto& page = import.part<QSpinBox>("page");
        page.setValue(3);
        QVERIFY(import.answers());
        write(u"in"_s, pdf(2));
        auto& units = import.part<QComboBox>("units");
        units.setCurrentIndex(units.findData(u"mm"_s));
        QVERIFY(!import.answers());
        QVERIFY(page.isVisible() && page.isEnabled());
        page.setValue(2);
        QVERIFY2(import.answers(), qPrintable(import.warning()));
        QCOMPARE(page.maximum(), 2);
    }
};

HOBEL_WIDGET_TEST_MAIN(ReviewLayersBy)
#include "review_layers_by.moc"
