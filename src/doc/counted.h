// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/commands_common.h"
#include "geom/nodes.h"

#include <algorithm>

namespace hobel::doc::detail {

// What is counted through a whole path, contour by contour: its nodes or its segments.
class Counted {
public:
    Counted(const Object& path, std::size_t (*count)(const geom::Contour&), const char* what)
        : m_id(path.id), m_what(QString::fromLatin1(what)) {
        for (const geom::Contour& contour : contoursOf(path)) {
            m_firsts.push_back(m_total);
            m_total += count(contour);
        }
    }

    std::size_t total() const { return m_total; }
    std::size_t first(std::size_t contour) const { return m_firsts[contour]; }

    struct Place {
        std::size_t contour = 0;
        std::size_t index = 0; // in it
    };
    Result<Place> place(qint64 number, const char* argument) const {
        if (number < 0 || std::size_t(number) >= m_total)
            return refusal("out_of_range",
                           QStringLiteral("Object %1 has no %2 %3, only 0 to %4.")
                               .arg(m_id, m_what)
                               .arg(number)
                               .arg(m_total - 1),
                           QStringLiteral("query.nodes and query.segments list them."), argument);
        const auto after = std::ranges::upper_bound(m_firsts, std::size_t(number));
        const std::size_t contour = std::size_t(after - m_firsts.begin()) - 1;
        return Place{contour, std::size_t(number) - m_firsts[contour]};
    }

    // For each contour which of them the argument, a list of numbers, names. Empty for a contour
    // with none.
    Result<std::vector<geom::Chosen>> chosen(const Arguments& arguments,
                                             const char* argument) const {
        std::vector<geom::Chosen> all(m_firsts.size());
        for (const QJsonValue& number : arguments.list(argument)) {
            const auto found = place(number.toInteger(), argument);
            if (!found)
                return found.error();
            const auto [contour, index] = found.value();
            if (all[contour].empty())
                all[contour].resize(
                    (contour + 1 < m_firsts.size() ? m_firsts[contour + 1] : m_total) -
                    m_firsts[contour]);
            all[contour][index] = true;
        }
        return all;
    }

private:
    Id m_id;
    QString m_what;
    std::vector<std::size_t> m_firsts;
    std::size_t m_total = 0;
};

inline Counted nodesIn(const Object& path) {
    return {path, geom::nodeCount, "node"};
}

inline Counted segmentsIn(const Object& path) {
    return {path, [](const geom::Contour& contour) { return contour.segments().size(); },
            "segment"};
}

} // namespace hobel::doc::detail
