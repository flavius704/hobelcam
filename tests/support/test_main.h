// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QCoreApplication>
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

template <typename Test> int run(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (!applyTestLocale())
        return 1;
    Test test;
    return QTest::qExec(&test, argc, argv);
}

} // namespace hobel::test

#define HOBEL_TEST_MAIN(Test)                                                                      \
    int main(int argc, char** argv) {                                                              \
        return hobel::test::run<Test>(argc, argv);                                                 \
    }
