// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QList>

namespace hobel::test {

// A PDF file of pages of 100 by 100 mm with these instructions, where one unit is 1 mm. For
// tests of what is around the reader. Its own tests have files with more in them.
inline QByteArray smallPdf(const QList<QByteArray>& pages) {
    QByteArray bytes = "%PDF-1.7\n";
    QList<qsizetype> places;
    const auto object = [&](const QByteArray& text) {
        places << bytes.size();
        bytes += QByteArray::number(places.size()) + " 0 obj\n" + text + "\nendobj\n";
    };
    // 1 is the catalogue and 2 the list of pages. Then each page has two, itself and its content.
    QByteArray kids;
    for (qsizetype i = 0; i < pages.size(); ++i)
        kids += QByteArray::number(3 + 2 * i) + " 0 R ";
    object("<< /Type /Catalog /Pages 2 0 R >>");
    object("<< /Type /Pages /Count " + QByteArray::number(pages.size()) + " /Kids [" + kids +
           "] /MediaBox [0 0 100 100] /Resources << >> >>");
    for (const QByteArray& content : pages) {
        object("<< /Type /Page /Parent 2 0 R /UserUnit 2.834645669291339 /Contents " +
               QByteArray::number(places.size() + 2) + " 0 R >>");
        object("<< /Length " + QByteArray::number(content.size()) + " >>\nstream\n" + content +
               "\nendstream");
    }
    const QByteArray size = QByteArray::number(places.size() + 1);
    const QByteArray at = QByteArray::number(bytes.size());
    bytes += "xref\n0 " + size + "\n0000000000 65535 f \n";
    for (const qsizetype place : places)
        bytes += QByteArray::number(place).rightJustified(10, '0') + " 00000 n \n";
    return bytes + "trailer\n<< /Size " + size + " /Root 1 0 R >>\nstartxref\n" + at + "\n%%EOF\n";
}

} // namespace hobel::test
