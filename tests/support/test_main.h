// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

#include <clocale>
#include <cstdio>

namespace hobel::test {

// Fails loudly when the locale is not installed. Otherwise the Lithuanian run
// would silently repeat the C run and prove nothing.
inline bool applyTestLocale() {
    const QByteArray name = qgetenv("HOBEL_TEST_LOCALE");
    if (name.isEmpty())
        return true;
    if (std::setlocale(LC_ALL, name.constData()) == nullptr) {
        std::fprintf(stderr, "Locale %s is not installed on this system\n", name.constData());
        return false;
    }
    return true;
}

// Hosts write recovery journals and the record of what is open. Those of the tests, and of the
// hosts they start, must not go to the user's own, and what one test leaves there must not stop
// another.
class PrivateState {
public:
    PrivateState() {
        if (!m_folder.isValid() || !m_run.isValid())
            qFatal("There is no temporary folder.");
        qputenv("XDG_STATE_HOME", QFile::encodeName(m_folder.path()));
        // On Windows everybody has the one registry of the user, see Registry::open().
        qputenv("XDG_RUNTIME_DIR", QFile::encodeName(m_run.path()));
        // See proto/test_folder.h.
        qputenv("HOBEL_TEST_FOLDERS", "1");
    }

private:
    QTemporaryDir m_folder;
    // Short, or the sockets would not fit into it.
    QTemporaryDir m_run{QDir::tempPath() + QStringLiteral("/hr-XXXXXX")};
};

// On Windows a test program writes nothing to the log of ctest. With HOBEL_TEST_OUTPUT it writes to
// a file of its own in that folder. After a hang the end of it shows how far the test came.
inline QStringList withOutput(QStringList arguments) {
    const QString folder = qEnvironmentVariable("HOBEL_TEST_OUTPUT");
    if (folder.isEmpty())
        return arguments;
    QStringList name{QCoreApplication::applicationFilePath().section(u'/', -1)};
    for (const char* part : {"HOBEL_TEST_PART", "HOBEL_TEST_LOCALE"})
        if (qEnvironmentVariableIsSet(part))
            name << qEnvironmentVariable(part).replace(u'/', QStringLiteral("of"));
    name << QString::number(QCoreApplication::applicationPid());
    arguments << QStringLiteral("-o")
              << folder + u'/' + name.join(u'.') + QStringLiteral(".txt,txt");
    return arguments;
}

template <typename Test> int run(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (!applyTestLocale())
        return 1;
    const PrivateState state;
    Test test;
    return QTest::qExec(&test, withOutput(QCoreApplication::arguments()));
}

} // namespace hobel::test

#define HOBEL_TEST_MAIN(Test)                                                                      \
    int main(int argc, char** argv) {                                                              \
        return hobel::test::run<Test>(argc, argv);                                                 \
    }
