// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "support/test_parts.h"

#include <QApplication>
#include <QSettings>
#include <QTemporaryDir>

namespace hobel::test {

// Without a screen Qt finds no fonts on Windows unless it is told where they are.
inline void findFonts() {
#ifdef Q_OS_WIN
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR", qgetenv("SystemRoot") + "/Fonts");
#endif
}

} // namespace hobel::test

// As HOBEL_TEST_MAIN, for tests with widgets. They are painted into memory, not on the screen,
// and the settings of the person who runs the tests are left alone.
#define HOBEL_WIDGET_TEST_MAIN(Test)                                                               \
    int main(int argc, char** argv) {                                                              \
        if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))                                        \
            qputenv("QT_QPA_PLATFORM", "offscreen");                                               \
        hobel::test::findFonts();                                                                  \
        const QTemporaryDir settings;                                                              \
        QSettings::setDefaultFormat(QSettings::IniFormat);                                         \
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());           \
        QApplication app(argc, argv);                                                              \
        QApplication::setOrganizationName(QStringLiteral("HobelCAM"));                             \
        QApplication::setApplicationName(QStringLiteral("HobelCAM tests"));                        \
        if (!hobel::test::applyTestLocale())                                                       \
            return 1;                                                                              \
        const hobel::test::PrivateState state;                                                     \
        Test test;                                                                                 \
        return QTest::qExec(                                                                       \
            &test, hobel::test::withOutput(hobel::test::argumentsForPart(*test.metaObject())));    \
    }
