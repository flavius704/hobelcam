// SPDX-License-Identifier: EUPL-1.2
#include "geom/number.h"
#include "support/test_main.h"

#include <QScopeGuard>

#include <clocale>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <string>

using namespace hobel::geom;

class TestNumber : public QObject {
    Q_OBJECT

private slots:
    void localeIsReallyActive();
    void format_data();
    void format();
    void parse();
    void parseRefuses_data();
    void parseRefuses();
    void roundTrip();
    void languageOfTheSystem_data();
    void languageOfTheSystem();
};

// Guards the harness: under lt_LT the C library must print a comma.
void TestNumber::localeIsReallyActive() {
    char text[16];
    std::snprintf(text, sizeof text, "%.1f", 1.5);
    const bool lithuanian = qgetenv("HOBEL_TEST_LOCALE").startsWith("lt");
    QCOMPARE(text, lithuanian ? "1,5" : "1.5");
}

void TestNumber::format_data() {
    QTest::addColumn<double>("value");
    QTest::addColumn<QByteArray>("text");
    QTest::newRow("decimal point") << 1.5 << QByteArray("1.5");
    QTest::newRow("no thousands separator") << 1234567.25 << QByteArray("1234567.25");
    QTest::newRow("shortest") << 0.1 << QByteArray("0.1");
    QTest::newRow("whole") << 2500.0 << QByteArray("2500");
    QTest::newRow("negative") << -0.25 << QByteArray("-0.25");
    QTest::newRow("negative zero") << -0.0 << QByteArray("0");
}

void TestNumber::format() {
    QFETCH(double, value);
    QFETCH(QByteArray, text);
    QCOMPARE(QByteArray::fromStdString(formatNumber(value)), text);
}

void TestNumber::parse() {
    QCOMPARE(parseNumber("1.5"), std::optional(1.5));
    QCOMPARE(parseNumber("-.5"), std::optional(-0.5));
    QCOMPARE(parseNumber("+5"), std::optional(5.0));
    QCOMPARE(parseNumber("1e3"), std::optional(1000.0));
    QCOMPARE(parseNumber("1E-3"), std::optional(0.001));
    QCOMPARE(parseNumber("5."), std::optional(5.0));
    QCOMPARE(parseNumber("1e+3"), std::optional(1000.0));
    QCOMPARE(parseNumber("0e999"), std::optional(0.0));
    QCOMPARE(parseNumber("0.0e-999"), std::optional(0.0));
    // Each digit counts, also of a number that is longer than any a program writes.
    QCOMPARE(parseNumber("1" + std::string(60, '0')), std::optional(1e60));
    QCOMPARE(parseNumber("0." + std::string(60, '0') + "1"), std::optional(1e-61));
    // Halfway between two doubles, and just above it.
    QCOMPARE(parseNumber("9007199254740993"), std::optional(9007199254740992.0));
    QCOMPARE(parseNumber("9007199254740993." + std::string(60, '0') + "1"),
             std::optional(9007199254740994.0));
}

void TestNumber::parseRefuses_data() {
    QTest::addColumn<QByteArray>("text");
    for (const char* text :
         {"",    " 1",  "1 ",   "1,5",   "1.5mm",  "+",       "-",        "+-5",    "++5",
          "inf", "nan", "-inf", "1e999", "0x10",   "1.2.3",   ".",        "-.",     "e5",
          ".e5", "1e",  "1e+",  "1e5.0", "1e-999", "-1e-999", "infinity", "nan(1)", "0x1p3",
          "1f",  "\t1", "1\n",  "1 000", "- 1",    "--1"})
        QTest::newRow(text) << QByteArray(text);
}

void TestNumber::parseRefuses() {
    QFETCH(QByteArray, text);
    QVERIFY(!parseNumber(std::string_view(text.constData(), std::size_t(text.size()))));
}

void TestNumber::roundTrip() {
    std::mt19937_64 random(20261221);
    for (int i = 0; i < 200000; ++i) {
        const std::uint64_t bits = random();
        double value = 0.0;
        std::memcpy(&value, &bits, sizeof value);
        if (!std::isfinite(value))
            continue;
        const auto back = parseNumber(formatNumber(value));
        QVERIFY2(back && *back == value, formatNumber(value).c_str());
    }
    for (double value : {std::numeric_limits<double>::max(), std::numeric_limits<double>::min(),
                         std::numeric_limits<double>::denorm_min()})
        QCOMPARE(parseNumber(formatNumber(value)), std::optional(value));
}

void TestNumber::languageOfTheSystem_data() {
    QTest::addColumn<QByteArray>("locale");
    QTest::newRow("Lithuanian") << QByteArray("lt_LT.UTF-8");
    QTest::newRow("German") << QByteArray("de_DE.UTF-8");
}

// Whoever writes 2,5 in letters must not get 2 out of a file that says 2.5. The program for macOS
// reads numbers with a function of Apple's library, so only a run there proves it.
void TestNumber::languageOfTheSystem() {
    QFETCH(QByteArray, locale);
    const std::string before = std::setlocale(LC_ALL, nullptr);
    const auto back = qScopeGuard([&] { std::setlocale(LC_ALL, before.c_str()); });
    if (std::setlocale(LC_ALL, locale.constData()) == nullptr) {
#ifndef Q_OS_MACOS
        if (locale.startsWith("de"))
            QSKIP("German is not installed on this system.");
#endif
        QFAIL("The language is not installed on this system.");
    }
    char written[16];
    std::snprintf(written, sizeof written, "%.1f", 2.5);
    QCOMPARE(written, "2,5");

    QCOMPARE(parseNumber("2.5"), std::optional(2.5));
    QCOMPARE(parseNumber("-1234.5e-1"), std::optional(-123.45));
    QCOMPARE(parseNumber("2,5"), std::optional<double>());
    QCOMPARE(parseNumber("1.234,5"), std::optional<double>());
    QCOMPARE(formatNumber(2.5), std::string("2.5"));
    QCOMPARE(formatNumber(1234567.25), std::string("1234567.25"));
}

HOBEL_TEST_MAIN(TestNumber)
#include "tst_number.moc"
