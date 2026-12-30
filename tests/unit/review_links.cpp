// SPDX-License-Identifier: EUPL-1.2
// The links that other tests are made with, and what an agent reaches through a junction. That is
// a folder on Windows that stands for another one, and anybody may make it.
#include "hobel/mcp_roots.h"
#include "support/links.h"
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <memory>

using namespace hobel::test;

namespace {

bool write(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
QByteArray bytesOf(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

class LinksReview : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    QString file(const char* name) const { return m_dir->filePath(QString::fromLatin1(name)); }

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        const QDir dir(m_dir->path());
        QVERIFY(dir.mkdir(QStringLiteral("root")) && dir.mkdir(QStringLiteral("wide")));
        QVERIFY(write(file("wide/there"), "1"));
    }

    // A shortcut or a copy would let the other tests pass without a link.
    void theyAreReal() {
        if (!canMakeLinks())
            QSKIP("This user may not make links.");
        QVERIFY(makeLink(file("wide/there"), file("whole")));
        QVERIFY(makeLink(QStringLiteral("../wide/there"), file("root/near")));
        QVERIFY(makeLink(QStringLiteral("../wide"), file("root/folder")));
        QVERIFY(makeLink(file("none"), file("nothing")));
        for (const char* link : {"whole", "root/near", "root/folder", "nothing"})
            QVERIFY2(QFileInfo(file(link)).isSymLink(), link);
        QVERIFY(QFileInfo(file("root/folder")).isDir());
        // Whether QFileInfo finds it there depends on the system.
        QVERIFY(!QFile(file("nothing")).open(QIODevice::ReadOnly));
        for (const char* text : {"22", "333"}) {
            QVERIFY(write(file("wide/there"), text));
            for (const char* link : {"whole", "root/near", "root/folder/there"})
                QCOMPARE(bytesOf(file(link)), QByteArray(text));
        }
        // The link goes, and not what it leads to.
        QVERIFY(QFile::remove(file("whole")));
        QCOMPARE(bytesOf(file("wide/there")), QByteArray("333"));
        // Not over something that is there.
        QVERIFY(!makeLink(file("wide/there"), file("root/near")));
    }

    void secondName() {
        QVERIFY(addName(file("wide/there"), file("second")));
        QVERIFY(!QFileInfo(file("second")).isSymLink());
        QVERIFY(write(file("second"), "22"));
        QCOMPARE(bytesOf(file("wide/there")), QByteArray("22"));
        QVERIFY(!addName(file("none"), file("third")));
    }

    void agentAtAJunction() {
#ifndef Q_OS_WIN
        QSKIP("Only Windows has junctions.");
#else
        QVERIFY(makeJunction(file("wide"), file("root/out")));
        QCOMPARE(bytesOf(file("root/out/there")), QByteArray("1"));
        const auto roots = hobel::mcp::Roots::of({file("root")});
        QVERIFY(roots);
        const auto got = roots.value().inside(QStringLiteral("out/there"));
        QVERIFY(!got);
#endif
    }
};

HOBEL_TEST_MAIN(LinksReview)
#include "review_links.moc"
