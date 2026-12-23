// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/pdf_file.h"

#include <QHash>
#include <QString>

#include <optional>
#include <vector>

// The layers of PDF files, which these call optional content groups (ISO 32000-1, 8.11).
namespace hobel::io::pdf {

// The text of a title, a name of a layer and the like (7.9.2.2).
QString textFrom(const QByteArray& bytes);

struct Group {
    QString name;
    bool visible = true;
    bool locked = false;
};

class Groups {
public:
    explicit Groups(File& file);

    // Bottom to top: the file lists them the other way round.
    const std::vector<Group>& all() const { return m_all; }

    struct Membership {
        std::size_t group = 0;
        bool byRule = false; // it depends on several groups, and this is the first
    };
    // Nothing if it is no group, nor something that depends on groups. Slow for long rules, so
    // the answer should be kept.
    std::optional<Membership> of(File& file, const Value& reference) const;

private:
    std::vector<Group> m_all;
    QHash<qint64, std::size_t> m_byNumber;
};

} // namespace hobel::io::pdf
