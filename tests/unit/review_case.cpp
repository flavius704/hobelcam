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
#include <functional>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

using namespace hobel;
using namespace hobel::proto;
using For = ProjectPath::For;

namespace {
#ifdef Q_OS_UNIX

// Linux compares the names on a FAT stick byte by byte, so only A to Z have a second spelling
// if the names are UTF-8. NTFS and APFS know more letters, each with a table of its own.
enum class Disk { EveryLetter, OnlyAscii };
Disk disk = Disk::EveryLetter;
// Called after each question about a file, to change the disk between two of them.
std::function<void()> afterFacts;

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
#endif

} // namespace

#ifdef Q_OS_UNIX
namespace hobel::proto {

std::optional<FileFacts> fileFacts(const std::filesystem::path& path) {
    const QString found = onDisk(QFile::decodeName(path.c_str()));
    struct stat facts;
    const bool isThere =
        !found.isEmpty() && ::lstat(QFile::encodeName(found).constData(), &facts) == 0;
    if (afterFacts)
        afterFacts();
    if (!isThere)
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

    // Two files for the disk that would share one path here: neither is opened.
    void twoFilesOnePath() {
        disk = Disk::OnlyAscii;
        const QTemporaryDir dir;
        for (const char* name : {"aĄ.hbl", "aą.hbl"}) {
            QFile file(dir.filePath(QString::fromUtf8(name)));
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        if (QDir(dir.path()).entryList(QDir::Files).size() < 2)
            QSKIP("This disk knows more letters, so both are one file");
        for (const char* name : {"aĄ.hbl", "aą.hbl"}) {
            const auto made = ProjectPath::of(dir.filePath(QString::fromUtf8(name)), For::Existing);
            QVERIFY(!made);
            QCOMPARE(made.error().code, QStringLiteral("several_names"));
        }
    }

    // However often it is saved, the search ends, and with the same path.
    void savedAllTheTime() {
        disk = Disk::EveryLetter;
        const QTemporaryDir dir;
        const QString name = dir.filePath(QStringLiteral("Job.hbl"));
        int saves = 0;
        const auto save = [&] {
            // Kept, so that no file gets the number of an earlier one.
            const QString old = dir.filePath(QStringLiteral("old%1").arg(++saves));
            QFile::rename(name, old);
            QFile file(name);
            QVERIFY(file.open(QIODevice::WriteOnly));
        };
        save();
        const auto before = ProjectPath::of(name, For::Existing);
        QVERIFY(before);
        afterFacts = save;
        const auto made = ProjectPath::of(name, For::Existing);
        afterFacts = nullptr;
        QVERIFY(made);
        QCOMPARE(made.value(), before.value());
        QVERIFY(saves > 20);
        QVERIFY(saves < 500);
    }

    void savedMeanwhile_data() {
        QTest::addColumn<bool>("isNew");
        QTest::addColumn<QString>("saved");
        QTest::newRow("the project") << false << QStringLiteral("Job.hbl");
        QTest::newRow("the neighbour of a new one") << true << QStringLiteral("Other.hbl");
    }
    // A host saves, which puts another file in place of the old one, at any moment while a
    // client looks at the path. The client still has to find the same path as before.
    void savedMeanwhile() {
        QFETCH(bool, isNew);
        QFETCH(QString, saved);
        disk = Disk::EveryLetter;
        const QTemporaryDir dir;
        const auto save = [&] {
            const QString fresh = dir.filePath(QStringLiteral("fresh"));
            QFile file(fresh);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.close();
            QCOMPARE(::rename(QFile::encodeName(fresh).constData(),
                              QFile::encodeName(dir.filePath(saved)).constData()),
                     0);
        };
        const auto look = [&] {
            return ProjectPath::of(dir.filePath(QStringLiteral("Job.hbl")),
                                   isNew ? For::New : For::Existing);
        };
        save();
        const auto before = look();
        QVERIFY(before);
        int asked = 0;
        int moment = 0;
        afterFacts = [&] {
            if (++asked == moment)
                save();
        };
        QStringList other;
        do {
            ++moment;
            asked = 0;
            const auto made = look();
            if (!made || made.value() != before.value())
                other << QStringLiteral("at %1: %2")
                             .arg(moment)
                             .arg(made ? made.value().shared() : made.error().code);
        } while (asked >= moment);
        afterFacts = nullptr;
        QVERIFY(moment > 4);
        QVERIFY2(other.isEmpty(), qPrintable(other.join(u'\n')));
    }

    void madeMeanwhile_data() {
        QTest::addColumn<QString>("made");
        QTest::newRow("as asked for") << QStringLiteral("Job.hbl");
        QTest::newRow("in other letters") << QStringLiteral("JOB.HBL");
    }
    // Another program makes the file at any moment while somebody asks for it as a new one. Then it
    // is new or it is there. It has no second name.
    void madeMeanwhile() {
        QFETCH(QString, made);
        disk = Disk::EveryLetter;
        const QTemporaryDir dir;
        const auto look = [&] {
            return ProjectPath::of(dir.filePath(QStringLiteral("Job.hbl")), For::New);
        };
        const auto before = look();
        QVERIFY(before);
        int asked = 0;
        int moment = 0;
        int refused = 0;
        afterFacts = [&] {
            if (++asked == moment)
                QVERIFY(QFile(dir.filePath(made)).open(QIODevice::WriteOnly));
        };
        QStringList other;
        do {
            ++moment;
            asked = 0;
            const auto found = look();
            if (found ? found.value() != before.value() : found.error().code != u"already_exists")
                other << QStringLiteral("at %1: %2")
                             .arg(moment)
                             .arg(found ? found.value().shared() : found.error().code);
            refused += found ? 0 : 1;
            QFile::remove(dir.filePath(made));
        } while (asked >= moment);
        afterFacts = nullptr;
        QVERIFY(refused > 0);
        QVERIFY2(other.isEmpty(), qPrintable(other.join(u'\n')));
    }
#endif
};

HOBEL_TEST_MAIN(CaseReview)
#include "review_case.moc"
