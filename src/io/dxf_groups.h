// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArrayView>

#include <cstddef>
#include <optional>
#include <vector>

// The text of an ASCII DXF file as records. Written from Autodesk's DXF Reference (2014).
namespace hobel::io {

// Two lines of the file: a number that says what the value is, and the value.
struct DxfGroup {
    int code = 0;
    QByteArrayView value; // without the line end; spaces around it are kept
};

class DxfGroups {
public:
    explicit DxfGroups(QByteArrayView text, qint64 offset = 0) : m_text(text), m_next(offset) {}

    // False at the end of the text and at a line that should be a group code and is not.
    bool next(DxfGroup& group);
    // Where the reader is, or the offset of the line at fault.
    qint64 offset() const { return m_next; }
    bool failed() const { return m_failed; }

private:
    QByteArrayView line();

    QByteArrayView m_text;
    qint64 m_next;
    bool m_failed = false;
};

// Everything in a DXF file starts with a group 0 that names it.
struct DxfRecord {
    QByteArrayView kind;
    // Without comments, without what other programs attached (groups 102 and from 1000 up)
    // and without embedded objects (group 101), whose codes mean something else.
    std::vector<DxfGroup> groups;
};

class DxfRecords {
public:
    // A record of more than `mostGroups` ends the reading.
    DxfRecords(QByteArrayView text, qint64 offset, std::size_t mostGroups)
        : m_groups(text, offset), m_mostGroups(mostGroups) {}

    bool next(DxfRecord& record);
    bool isTooLong() const { return m_isTooLong; }

private:
    DxfGroups m_groups;
    std::size_t m_mostGroups;
    bool m_isTooLong = false;
    std::optional<QByteArrayView> m_kind; // of the next record, already read
    bool m_started = false;
};

// Numbers in DXF may have spaces around them and a plus sign.
std::optional<double> dxfNumber(QByteArrayView value);
std::optional<int> dxfInteger(QByteArrayView value);

} // namespace hobel::io
