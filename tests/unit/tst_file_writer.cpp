// SPDX-License-Identifier: EUPL-1.2
// Real files that project.export writes. What is in them is tested with the writers.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "hobel/file_reader.h"
#include "hobel/file_writer.h"
#include "support/links.h"
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

using namespace hobel;
using namespace hobel::doc;
using hobel::test::canMakeLinks;
using hobel::test::layer;
using hobel::test::makeLink;
using hobel::test::sheet;
using hobel::test::square;
using namespace Qt::StringLiterals;

namespace {

Project sample() {
    Project p = hobel::test::emptyProject();
    p.sheets = {
        sheet(u"s1"_s, u"Front"_s,
              {layer(u"l1"_s, u"Cut"_s, {square(u"v1"_s, 10, 20, 5), square(u"v2"_s, 50, 20, 7)}),
               layer(u"l2"_s, u"Holes"_s, {square(u"v3"_s, 100, 200)})})};
    p.next = {2, 3, 4};
    return p;
}

struct Watch final : RunWatch {
    int stopAfter = 1000;
    mutable int asked = 0;
    bool isCancelled() const override { return ++asked > stopAfter; }
    void progress(std::optional<double>, const QString&) override {}
    std::optional<Error> admit(const Reply&, const Project*) override { return std::nullopt; }
};

} // namespace

class TestFileWriter : public QObject {
    Q_OBJECT

    Registry m_registry;
    std::optional<QTemporaryDir> m_dir;

    QString path(const QString& name) const { return m_dir->filePath(name); }
    QString write(const QString& name, const QByteArray& bytes) const {
        QFile file(path(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            qFatal("Cannot write into the temporary folder");
        return file.fileName();
    }
    static QByteArray content(const QString& name) {
        QFile file(name);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray("none");
    }
    QStringList names() const {
        return QDir(m_dir->path())
            .entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    }
    Result<Reply> run(const QString& file, QJsonObject more = {}, RunWatch* watch = nullptr) const {
        Session session(m_registry, sample());
        more.insert(u"sheet"_s, u"s1"_s);
        more.insert(u"file"_s, file);
        return session.run(u"project.export"_s, more, Author::Mcp, 0, watch);
    }
    // "code argument" or nothing.
    static QString refusal(const Result<Reply>& reply) {
        return reply ? QString() : reply.error().code + u' ' + reply.error().argument;
    }

private slots:
    void initTestCase() {
        QVERIFY(addImportCommand(m_registry, host::readDrawing));
        QVERIFY(addExportCommand(m_registry, host::writeDrawing));
    }
    void init() {
        m_dir.emplace();
        QVERIFY(m_dir->isValid());
    }

    void thereAndBack_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QByteArray>("start");
        QTest::newRow("svg") << u"\u0160onas \U0001fab5.svg"_s << QByteArray("<?xml");
        QTest::newRow("dxf") << u"\u0160onas.dxf"_s << QByteArray("  0\r\nSECTION");
    }
    void thereAndBack() {
        QFETCH(const QString, name);
        QFETCH(const QByteArray, start);
        const auto reply = run(path(name));
        QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
        QCOMPARE(names(), QStringList{name});
        const QByteArray bytes = content(path(name));
        QCOMPARE(bytes.first(start.size()), start);

        Session session(m_registry, hobel::test::emptyProject());
        QVERIFY(session.run(u"project.import"_s, {{u"sheet"_s, u"s1"_s}, {u"file"_s, path(name)}},
                            Author::Mcp));
        const auto& back = session.project().sheets[0]->layers;
        const Project original = sample();
        const auto& was = original.sheets[0]->layers;
        QCOMPARE(back.size(), was.size() + 1); // over the one of the new project
        for (std::size_t l = 0; l < was.size(); ++l) {
            QCOMPARE(back[l + 1]->name, was[l]->name);
            QCOMPARE(back[l + 1]->objects.size(), was[l]->objects.size());
            for (std::size_t i = 0; i < was[l]->objects.size(); ++i)
                QCOMPARE(std::get<Path>(back[l + 1]->objects[i]->content).contours,
                         std::get<Path>(was[l]->objects[i]->content).contours);
        }
    }

    // What view.render writes, under the same rules.
    void wholeFile() {
        Registry registry;
        const auto painter = [](const CommandContext&, const Sheet&,
                                const PictureRequest&) -> Result<SheetPicture> {
            return SheetPicture{"picture", 1, 1, {}, 0};
        };
        QVERIFY(addViewCommands(registry, painter, host::writeWholeFile));
        const auto draw = [&](const QString& file, bool mayOverwrite, RunWatch* watch = nullptr) {
            Session session(registry, sample());
            return refusal(session.run(
                u"view.render"_s,
                {{u"sheet"_s, u"s1"_s}, {u"file"_s, file}, {u"overwrite"_s, mayOverwrite}},
                Author::Mcp, 0, watch));
        };
        QCOMPARE(draw(path(u"new.png"_s), false), QString());
        QCOMPARE(content(path(u"new.png"_s)), "picture");
        const QString old = write(u"old.png"_s, "old");
        QCOMPARE(draw(old, false), u"already_exists file");
        QCOMPARE(content(old), "old");
        Watch watch;
        watch.stopAfter = 0;
        QCOMPARE(draw(old, true, &watch), CommandContext::cancelled().code + u' ');
        QCOMPARE(content(old), "old");
        QCOMPARE(draw(old, true), QString());
        QCOMPARE(content(old), "picture");
        QCOMPARE(draw(u"a.png"_s, false), u"invalid_format file");
#ifdef Q_OS_WIN
        // The drive, or the folder on it, would be the one the host works in.
        for (const QString& file : {u"/a.png"_s, u"\\a.png"_s, u"C:a.png"_s})
            QCOMPARE(draw(file, false), u"invalid_format file");
#endif
        QCOMPARE(draw(path(u"none/a.png"_s), false), u"write_failed file");
        QCOMPARE(names(), (QStringList{u"new.png"_s, u"old.png"_s}));
    }

    void existingFile() {
        const QString file = write(u"sign.svg"_s, "old");
        QCOMPARE(refusal(run(file)), u"already_exists file");
        QCOMPARE(content(file), "old");
        QCOMPARE(names(), QStringList{u"sign.svg"_s});
        QCOMPARE(refusal(run(file, {{u"overwrite"_s, true}})), QString());
        QVERIFY(content(file).startsWith("<?xml"));
        QCOMPARE(names(), QStringList{u"sign.svg"_s});
    }

    void places() {
        const QJsonObject overwrite{{u"overwrite"_s, true}};
        QCOMPARE(refusal(run(u"sign.svg"_s)), u"invalid_format file");
#ifdef Q_OS_WIN
        // The drive, or the folder on it, would be the one the host works in.
        for (const QString& file :
             {u"/"_s, u"/sign.svg"_s, u"\\sign.svg"_s, u"C:sign.svg"_s})
            QCOMPARE(refusal(run(file, {{u"format"_s, u"svg"_s}})), u"invalid_format file");
#endif
        QVERIFY(!QFileInfo::exists(u"sign.svg"_s));
        QCOMPARE(refusal(run(path(u"none/sign.svg"_s))), u"write_failed file");
        QVERIFY(QDir(m_dir->path()).mkdir(u"folder.svg"_s));
        QCOMPARE(refusal(run(path(u"folder.svg"_s), overwrite)), u"not_a_file file");
        // No name at all.
        for (const QString& root : {QDir::rootPath(), u"//"_s}) {
            const QJsonObject svg{{u"overwrite"_s, true}, {u"format"_s, u"svg"_s}};
            QCOMPARE(refusal(run(root, svg)), u"not_a_file file");
        }
        // A project somebody may have open.
        const QString project = write(u"job.HBL"_s, "project");
        QCOMPARE(refusal(run(project, {{u"overwrite"_s, true}, {u"format"_s, u"svg"_s}})),
                 u"not_allowed file");
        QCOMPARE(content(project), "project");
#ifdef Q_OS_UNIX
        QCOMPARE(refusal(run(u"/dev/null"_s, {{u"overwrite"_s, true}, {u"format"_s, u"svg"_s}})),
                 u"not_a_file file");
#endif
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        const QString target = write(u"target"_s, "target");
        QVERIFY(makeLink(target, path(u"link.svg"_s)));
        QCOMPARE(refusal(run(path(u"link.svg"_s), overwrite)), u"not_a_file file");
        QCOMPARE(content(target), "target");
        QVERIFY(makeLink(path(u"nothing"_s), path(u"broken.svg"_s)));
        QCOMPARE(refusal(run(path(u"broken.svg"_s), overwrite)), u"not_a_file file");
        QVERIFY(!QFileInfo::exists(path(u"nothing"_s)));
    }

    // Whenever it is, nothing is there afterwards and nothing is replaced.
    void cancelled() {
        const QString file = write(u"sign.dxf"_s, "old");
        int stopped = 0;
        for (int after = 0; after < 100; ++after, ++stopped) {
            Watch watch;
            watch.stopAfter = after;
            const auto reply = run(file, {{u"overwrite"_s, true}}, &watch);
            if (reply)
                break;
            QCOMPARE(refusal(reply), CommandContext::cancelled().code + u' ');
            QCOMPARE(content(file), "old");
            QCOMPARE(names(), QStringList{u"sign.dxf"_s});
        }
        QVERIFY(stopped >= 3);
        QVERIFY(content(file) != "old");
    }

    // Another program makes the file while this one is being written.
    void madeMeanwhile() {
        struct Intruder final : RunWatch {
            QString file;
            bool isCancelled() const override { return false; }
            void progress(std::optional<double>, const QString& message) override {
                if (message != u"Writing the file" || QFileInfo::exists(file))
                    return;
                QFile other(file);
                if (!other.open(QIODevice::WriteOnly) || other.write("other") != 5)
                    qFatal("Cannot write into the temporary folder");
            }
            std::optional<Error> admit(const Reply&, const Project*) override {
                return std::nullopt;
            }
        } intruder;
        intruder.file = path(u"sign.svg"_s);
        QCOMPARE(refusal(run(intruder.file, {}, &intruder)), u"already_exists file");
        QCOMPARE(content(intruder.file), "other");
        QCOMPARE(names(), QStringList{u"sign.svg"_s});
    }
};

HOBEL_TEST_MAIN(TestFileWriter)
#include "tst_file_writer.moc"
