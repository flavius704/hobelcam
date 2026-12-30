// SPDX-License-Identifier: EUPL-1.2
// What an agent may reach, with links that lead in and out.
#include "hobel/mcp_roots.h"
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
        const QString real = QFileInfo(file("w")).canonicalFilePath();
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
};

HOBEL_TEST_MAIN(McpRootsTest)
#include "tst_mcp_roots.moc"
