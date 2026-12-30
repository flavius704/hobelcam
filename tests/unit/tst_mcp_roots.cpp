// SPDX-License-Identifier: EUPL-1.2
// What an agent may reach, with links that lead in and out.
#include "hobel/mcp_roots.h"
#include "proto/project_path.h"
#include "support/links.h"
#include "support/test_main.h"

#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>

using namespace hobel::mcp;
using namespace hobel::test;

class McpRootsTest : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;

    static QString str(const char* text) { return QString::fromUtf8(text); }
    QString file(const char* name) const { return m_dir.filePath(str(name)); }
    static bool write(const QString& path, const QByteArray& bytes) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    }

private slots:
    void directories() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        for (const char* name : {"w", "w/sub", "w2", "wide"})
            QVERIFY(QDir(m_dir.path()).mkdir(str(name)));
        QVERIFY(makeLink(file("wide"), file("w/out")));
        QVERIFY(makeLink(file("w/sub"), file("w/in")));
        QVERIFY(makeLink(file("wide/none"), file("w/dangling")));
        QVERIFY(makeLink(file("w"), file("alias")));
        QVERIFY(write(file("wide/there"), "x"));
        QVERIFY(makeLink(file("wide/there"), file("w/there")));
        const QString real = hobel::proto::withoutLinks(file("w")).value();
        const Roots roots = Roots::of({file("alias"), file("w/sub")}).value();
        QCOMPARE(roots.folders(), (QStringList{real, real + str("/sub")}));
        const auto inside = [&](const QString& path) {
            const auto got = roots.inside(path);
            return got ? got.value() : got.error().code;
        };
        QCOMPARE(inside(str("a.hbl")), real + str("/a.hbl"));
        QCOMPARE(inside(str("./sub/../a.hbl")), real + str("/a.hbl"));
        QCOMPARE(inside(file("w/new/deep/a.hbl")), real + str("/new/deep/a.hbl"));
        QCOMPARE(inside(file("alias/a.hbl")), real + str("/a.hbl"));
        QCOMPARE(inside(str("in/a.hbl")), real + str("/sub/a.hbl"));
        QCOMPARE(inside(file("w/\u0160onas \U0001fab5.hbl")),
                 real + QString::fromUtf8("/\u0160onas \U0001fab5.hbl"));
        for (const QString& outside :
             {str("../a.hbl"), file("a.hbl"), file("wide/a.hbl"), str("out/a.hbl"),
              str("out/new/a.hbl"), str("there"), str("dangling"), str("dangling/a.hbl"),
              str("sub/../../a.hbl"), str("/etc/passwd"), str("/"), file("w2")})
            QCOMPARE(inside(outside), str("outside_roots"));
        QCOMPARE(inside({}), str("invalid_path"));
        QCOMPARE(inside(str("a") + QChar(u'\0') + str("b")), str("invalid_path"));

        QCOMPARE(Roots::of({}).error().code, str("missing_argument"));
        QCOMPARE(Roots::of({file("none")}).error().code, str("not_found"));
        QCOMPARE(Roots::of({file("w"), QString()}).error().code, str("not_found"));
        QCOMPARE(Roots::of({file("wide/there")}).error().code, str("not_found"));
        QCOMPARE(Roots::of({str("/")}).value().inside(str("etc/x")).value().endsWith(str("/x")),
                 true);
    }

    // Anybody may make one, and Qt takes it for a folder like others.
    void junctions() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has junctions.");
#else
        for (const char* name : {"j", "j/root", "j/root/sub", "j/wide", "j/gone"})
            QVERIFY(QDir(m_dir.path()).mkdir(str(name)));
        QVERIFY(write(file("j/wide/there"), "x"));
        QVERIFY(makeJunction(file("j/wide"), file("j/root/out")));
        QVERIFY(makeJunction(file("j/root/sub"), file("j/root/in")));
        QVERIFY(makeJunction(file("j/gone"), file("j/root/dangling")));
        QVERIFY(QDir(m_dir.path()).rmdir(str("j/gone")));
        QVERIFY(makeJunction(file("j/root"), file("j/alias")));
        QVERIFY(write(file("j/root/out/there"), "y"));
        const QString real = hobel::proto::withoutLinks(file("j/root")).value();
        for (const char* given : {"j/root", "j/alias"}) {
            const Roots roots = Roots::of({file(given)}).value();
            QCOMPARE(roots.folders(), QStringList(real));
            const auto inside = [&](const QString& path) {
                const auto got = roots.inside(path);
                return got ? got.value() : got.error().code;
            };
            QCOMPARE(inside(str("a.hbl")), real + str("/a.hbl"));
            QCOMPARE(inside(file("j/root/new/a.hbl")), real + str("/new/a.hbl"));
            QCOMPARE(inside(file("j/alias/a.hbl")), real + str("/a.hbl"));
            QCOMPARE(inside(str("in/a.hbl")), real + str("/sub/a.hbl"));
            for (const char* outside :
                 {"out", "out/there", "out/a.hbl", "out/new/a.hbl", "dangling", "dangling/a.hbl",
                  // The first one is another name of the folder "out".
                  "out::$INDEX_ALLOCATION/a.hbl", "new:x/a.hbl", "new/x:y/z/a.hbl"})
                QCOMPARE(inside(str(outside)), str("outside_roots"));
        }
        // Windows still calls it a folder, but does not say where it leads.
        QCOMPARE(Roots::of({file("j/root/dangling")}).error().code, str("invalid_path"));
#endif
    }
};

HOBEL_TEST_MAIN(McpRootsTest)
#include "tst_mcp_roots.moc"
