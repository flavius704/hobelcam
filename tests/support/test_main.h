// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QCoreApplication>
#include <QFile>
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

// Hosts write recovery journals. Those of the tests, and of the hosts they start, must not go
// to the user's own.
class PrivateState {
public:
    PrivateState() {
        if (!m_folder.isValid())
            qFatal("There is no temporary folder.");
        qputenv("XDG_STATE_HOME", QFile::encodeName(m_folder.path()));
    }

private:
    QTemporaryDir m_folder;
};

template <typename Test> int run(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (!applyTestLocale())
        return 1;
    const PrivateState state;
    Test test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace hobel::test

#define HOBEL_TEST_MAIN(Test)                                                                      \
    int main(int argc, char** argv) {                                                              \
        return hobel::test::run<Test>(argc, argv);                                                 \
    }
