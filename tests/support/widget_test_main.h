// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "support/test_main.h"

#include <QApplication>
#include <QMetaMethod>
#include <QSettings>
#include <QTemporaryDir>

namespace hobel::test {

// The arguments, and with HOBEL_TEST_PART=2/4 every fourth test function from the second on. Taken
// from the class itself, so that no function can be forgotten.
inline QStringList argumentsForPart(const QMetaObject& test) {
    QStringList all = QCoreApplication::arguments();
    if (!qEnvironmentVariableIsSet("HOBEL_TEST_PART"))
        return all;
    const QStringList part = qEnvironmentVariable("HOBEL_TEST_PART").split(u'/');
    const int which = part.value(0).toInt();
    const int parts = part.value(1).toInt();
    if (which < 1 || which > parts)
        qFatal("HOBEL_TEST_PART is not like 2/4");
    int n = 0;
    for (int i = test.methodOffset(); i < test.methodCount(); ++i) {
        const QMetaMethod method = test.method(i);
        const QByteArray name = method.name();
        // As QTest chooses them.
        if (method.methodType() != QMetaMethod::Slot || method.access() != QMetaMethod::Private ||
            method.parameterCount() > 0 || method.returnType() != QMetaType::Void ||
            name.endsWith("_data") || name == "initTestCase" || name == "cleanupTestCase" ||
            name == "init" || name == "cleanup")
            continue;
        if (n++ % parts == which - 1)
            all.append(QString::fromLatin1(name));
    }
    return all;
}

} // namespace hobel::test

// As HOBEL_TEST_MAIN, for tests with widgets. They are painted into memory, not on the screen,
// and the settings of the person who runs the tests are left alone.
#define HOBEL_WIDGET_TEST_MAIN(Test)                                                               \
    int main(int argc, char** argv) {                                                              \
        if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))                                        \
            qputenv("QT_QPA_PLATFORM", "offscreen");                                               \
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
        return QTest::qExec(&test, hobel::test::argumentsForPart(*test.metaObject()));             \
    }
