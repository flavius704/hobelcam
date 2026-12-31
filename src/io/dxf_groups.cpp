// SPDX-License-Identifier: EUPL-1.2
#include "io/dxf_groups.h"

#include "geom/compare.h"
#include "geom/number.h"

#include <cmath>
#include <limits>
#include <string_view>

namespace hobel::io {

namespace {

constexpr int kStart = 0;
constexpr int kEmbedded = 101;
constexpr int kAttached = 102;
constexpr int kComment = 999;
constexpr int kFirstExtended = 1000;

} // namespace

QByteArrayView DxfGroups::line() {
    const qint64 start = m_next;
    while (m_next < m_text.size() && m_text[m_next] != '\n' && m_text[m_next] != '\r')
        ++m_next;
    const QByteArrayView result = m_text.sliced(start, m_next - start);
    if (m_next < m_text.size()) {
        const bool both =
            m_text[m_next] == '\r' && m_next + 1 < m_text.size() && m_text[m_next + 1] == '\n';
        m_next += both ? 2 : 1;
    }
    return result;
}

bool DxfGroups::next(DxfGroup& group) {
    if (m_failed || m_next >= m_text.size())
        return false;
    const qint64 start = m_next;
    const QByteArrayView code = line().trimmed();
    // Blank lines at the end are no fault. A code without a value is a file cut short.
    if (m_next >= m_text.size())
        return false;
    const std::optional<int> number = dxfInteger(code);
    if (!number) {
        const QByteArrayView rest = m_text.sliced(m_next);
        if (code.isEmpty() && rest.trimmed().isEmpty()) {
            m_next = m_text.size();
            return false;
        }
        m_next = start;
        m_failed = true;
        return false;
    }
    group.code = *number;
    group.value = line();
    return true;
}

bool DxfRecords::next(DxfRecord& record) {
    DxfGroup group;
    if (!m_started) {
        m_started = true;
        while (!m_kind && m_groups.next(group))
            if (group.code == kStart)
                m_kind = group.value.trimmed();
    }
    if (!m_kind)
        return false;
    record.kind = *m_kind;
    record.groups.clear();
    m_kind.reset();
    bool attached = false;
    bool skipRest = false;
    while (m_groups.next(group)) {
        if (group.code == kStart) {
            m_kind = group.value.trimmed();
            break;
        }
        if (group.code == kAttached)
            attached = group.value.trimmed().startsWith('{');
        else if (group.code == kEmbedded || group.code >= kFirstExtended)
            skipRest = true;
        else if (!attached && !skipRest && group.code != kComment) {
            if (record.groups.size() >= m_mostGroups) {
                m_isTooLong = true;
                return false;
            }
            record.groups.push_back(group);
        }
    }
    return true;
}

std::optional<double> dxfNumber(QByteArrayView value) {
    value = value.trimmed();
    return geom::parseNumber(
        std::string_view(value.data(), static_cast<std::size_t>(value.size())));
}

std::optional<int> dxfInteger(QByteArrayView value) {
    const std::optional<double> number = dxfNumber(value);
    if (!number || !geom::isExactly(*number, std::floor(*number)) ||
        *number < std::numeric_limits<int>::min() || *number > std::numeric_limits<int>::max())
        return std::nullopt;
    return static_cast<int>(*number);
}

} // namespace hobel::io
