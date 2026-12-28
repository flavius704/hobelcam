// SPDX-License-Identifier: EUPL-1.2
// The same text gives the same contours whatever language the system is set to. Runs the program
// itself, since a process asks for its language once.
#include "support/test_main.h"

#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

namespace {

struct Ran {
    int code = -1;
    QByteArray printed;
};

Ran run(const QString& program, const QStringList& words, const QProcessEnvironment& environment) {
    QProcess process;
    process.setProcessEnvironment(environment);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, words);
    process.closeWriteChannel();
    const bool isDone = process.waitForFinished(60000);
    return {isDone && process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1,
            process.readAll()};
}

} // namespace

class TestTextLanguages : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void sameLetters_data();
    void sameLetters();

private:
    QTemporaryDir m_folder;
    QProcessEnvironment m_environment;
    QString m_localedef;
};

void TestTextLanguages::initTestCase() {
    QVERIFY(m_folder.isValid());
    m_localedef = QStandardPaths::findExecutable(QStringLiteral("localedef"));
    if (m_localedef.isEmpty())
        QSKIP("Without localedef there are no languages to try");
    m_environment = QProcessEnvironment::systemEnvironment();
    for (const char* name : {"XDG_RUNTIME_DIR", "XDG_STATE_HOME"}) {
        const QString folder = m_folder.filePath(QString::fromLatin1(name));
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(
            QFile::setPermissions(folder, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        m_environment.insert(QString::fromLatin1(name), folder);
    }
    m_environment.insert(QStringLiteral("LOCPATH"), m_folder.path());
    m_environment.remove(QStringLiteral("LANGUAGE"));
}

// These fonts have letters of their own for these languages.
void TestTextLanguages::sameLetters_data() {
    QTest::addColumn<QString>("language");
    QTest::addColumn<QString>("family");
    for (const char* language : {"sr_RS", "tr_TR", "ro_RO", "ca_ES"})
        for (const char* family : {"DejaVu Serif", "Noto Sans"})
            QTest::addRow("%s, %s", language, family)
                << QString::fromLatin1(language) << QString::fromLatin1(family);
}

void TestTextLanguages::sameLetters() {
    QFETCH(const QString, language);
    QFETCH(const QString, family);
    if (!QFontDatabase::families().contains(family))
        QSKIP("The font is not installed");
    const QString locale = language + QStringLiteral(".UTF-8");
    if (!QDir(m_folder.filePath(locale)).exists() &&
        run(m_localedef,
            {QStringLiteral("-i"), language, QStringLiteral("-f"), QStringLiteral("UTF-8"),
             m_folder.filePath(locale)},
            m_environment)
                .code != 0)
        QSKIP("The system does not describe this language");

    QByteArrayList drawings;
    for (const QString& set : {QStringLiteral("C"), locale}) {
        auto environment = m_environment;
        environment.insert(QStringLiteral("LC_ALL"), set);
        const QString name = m_folder.filePath(family.sliced(0, 4) + language + set);
        const QString project = name + QStringLiteral(".hbl");
        const QString drawing = name + QStringLiteral(".svg");
        const auto hobel = [&](const QStringList& words) {
            const Ran ran = run(QStringLiteral(HOBEL_PROGRAM), words, environment);
            if (ran.code != 0)
                qWarning("%s", ran.printed.constData());
            return ran.code == 0;
        };
        QVERIFY(hobel({QStringLiteral("project"), QStringLiteral("new"), project,
                       QStringLiteral("--size"), QStringLiteral("400x200")}));
        QVERIFY(hobel({QStringLiteral("draw"), QStringLiteral("text"), project,
                       QStringLiteral("--text"), QString::fromUtf8("fi col·la șţ Iaşi бгдпт"),
                       QStringLiteral("--family"), family, QStringLiteral("--on"),
                       QStringLiteral("l1"), QStringLiteral("--at"), QStringLiteral("10,50"),
                       QStringLiteral("--em"), QStringLiteral("20")}));
        QVERIFY(hobel({QStringLiteral("project"), QStringLiteral("export"), project,
                       QStringLiteral("--sheet"), QStringLiteral("s1"), QStringLiteral("--file"),
                       drawing}));
        QFile file(drawing);
        QVERIFY(file.open(QIODevice::ReadOnly));
        drawings << file.readAll();
        QVERIFY(drawings.last().size() > 1000);
        QVERIFY(hobel({QStringLiteral("project"), QStringLiteral("close"), project,
                       QStringLiteral("--discard"), QStringLiteral("true")}));
    }
    QVERIFY(drawings.at(0) == drawings.at(1));
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    // Only to see which fonts there are.
    QGuiApplication app(argc, argv);
    TestTextLanguages test;
    return QTest::qExec(&test, hobel::test::withOutput(QCoreApplication::arguments()));
}

#include "tst_text_languages.moc"
