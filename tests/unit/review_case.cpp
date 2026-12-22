// SPDX-License-Identifier: EUPL-1.2
// The reviewer's tests of M1-36: paths on disks that ignore case. No such disk can be mounted
// without rights, so the two questions that ProjectPath asks the system are answered here, as
// such a disk would. This works because the linker takes these before those of the library.
#include "proto/private_dir.h"
#include "proto/project_path.h"
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

using namespace hobel;
using namespace hobel::proto;
using For = ProjectPath::For;

namespace {

// Linux compares the names on a FAT stick byte by byte, so only A to Z have a second spelling
// if the names are UTF-8. NTFS and APFS know more letters, each with a table of its own.
enum class Disk { EveryLetter, OnlyAscii };
Disk disk = Disk::EveryLetter;

QString asCompared(const QString& name) {
    QString result;
    for (const char32_t c : name.toUcs4()) {
        const char32_t upper = disk == Disk::OnlyAscii && c > 127 ? c : QChar::toUpper(c);
        result += QString::fromUcs4(&upper, 1);
    }
    return result;
}

QString onDisk(const QString& path) {
    QString at = QStringLiteral("/");
    for (const QString& name : path.split(u'/', Qt::SkipEmptyParts)) {
        const QStringList all = QDir(at).entryList(QDir::AllEntries | QDir::Hidden | QDir::System |
                                                   QDir::NoDotAndDotDot);
        const auto hit = std::ranges::find_if(
            all, [&](const QString& one) { return asCompared(one) == asCompared(name); });
        if (hit == all.end())
            return {};
        at += (at.endsWith(u'/') ? QString() : QStringLiteral("/")) + *hit;
    }
    return at;
}

} // namespace

#ifdef Q_OS_UNIX
namespace hobel::proto {

std::optional<FileFacts> fileFacts(const std::filesystem::path& path) {
    const QString found = onDisk(QFile::decodeName(path.c_str()));
    struct stat facts;
    if (found.isEmpty() || ::lstat(QFile::encodeName(found).constData(), &facts) != 0)
        return std::nullopt;
    using Kind = FileFacts::Kind;
    return FileFacts{S_ISREG(facts.st_mode)   ? Kind::File
                     : S_ISDIR(facts.st_mode) ? Kind::Folder
                                              : Kind::Other,
                     std::uint64_t(facts.st_dev), std::uint64_t(facts.st_ino),
                     std::uint64_t(facts.st_nlink)};
}

std::optional<bool> isAlsoFoundAs(const std::filesystem::path&, const std::string& name,
                                  const std::string& other) {
    return asCompared(QString::fromStdString(name)) == asCompared(QString::fromStdString(other));
}

} // namespace hobel::proto
#endif

class CaseReview : public QObject {
    Q_OBJECT

private slots:
#ifdef Q_OS_UNIX
    void newThenExisting_data() {
        QTest::addColumn<bool>("onlyAscii");
        QTest::addColumn<QString>("neighbour");
        QTest::newRow("every letter, plain") << false << QStringLiteral("other.hbl");
        QTest::newRow("every letter, Lithuanian") << false << QString::fromUtf8("Ąžuolas.hbl");
        QTest::newRow("ASCII, plain") << true << QStringLiteral("other.hbl");
        QTest::newRow("ASCII, empty folder") << true << QString();
        QTest::newRow("ASCII, Lithuanian") << true << QString::fromUtf8("Ąžuolas.hbl");
    }
    // The host that creates a file and a client that opens it later must agree on the path.
    void newThenExisting() {
        QFETCH(bool, onlyAscii);
        QFETCH(QString, neighbour);
        disk = onlyAscii ? Disk::OnlyAscii : Disk::EveryLetter;
        const QTemporaryDir dir;
        const auto create = [&](const QString& name) {
            QFile file(dir.filePath(name));
            QVERIFY(file.open(QIODevice::WriteOnly));
        };
        if (!neighbour.isEmpty())
            create(neighbour);
        const auto before = ProjectPath::of(dir.filePath(QStringLiteral("Job.hbl")), For::New);
        QVERIFY(before);
        const auto other = ProjectPath::of(dir.filePath(QStringLiteral("JOB.hbl")), For::New);
        QVERIFY(other);
        create(QStringLiteral("Job.hbl"));
        const auto after = ProjectPath::of(dir.filePath(QStringLiteral("Job.hbl")), For::Existing);
        QVERIFY(after);
        QCOMPARE(after.value().shared(), before.value().shared());
        QCOMPARE(other.value().shared(), before.value().shared());
    }

    // The author's, for the repairs.
    void spellingsOfOneFile() {
        disk = Disk::OnlyAscii;
        const QTemporaryDir dir;
        const auto create = [&](const QString& name) {
            QFile file(dir.filePath(name));
            QVERIFY(file.open(QIODevice::WriteOnly));
        };
        const auto of = [&](const char* name, For use) {
            return ProjectPath::of(dir.filePath(QString::fromUtf8(name)), use);
        };
        create(QString::fromUtf8("Ąžuolas.hbl"));
        const auto one = of("Ąžuolas.hbl", For::Existing);
        QVERIFY(one);
        // The disk under this test would not open it by another spelling, but it is taken.
        QVERIFY(one.value().shared().endsWith(QString::fromUtf8("/ąžuolas.hbl")));
        QCOMPARE(of("ĄžUOLAS.HBL", For::New).error().code, QStringLiteral("already_exists"));
        // Its path would be the one of the file that is there.
        QCOMPARE(of("ąŽuolas.hbl", For::New).error().code, QStringLiteral("several_names"));
        // Without a letter that this disk folds, only the neighbours tell.
        const auto before = of("Žą", For::New);
        QVERIFY(before);
        create(QString::fromUtf8("Žą"));
        const auto after = of("Žą", For::Existing);
        QVERIFY(after);
        QCOMPARE(after.value(), before.value());
    }
#endif
};

HOBEL_TEST_MAIN(CaseReview)
#include "review_case.moc"
