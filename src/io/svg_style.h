// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/svg_tree.h"
#include "io/svg_values.h"

#include <QHash>
#include <QString>
#include <QStringList>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// What decides whether an element is seen, its colour and where it is: from the style sheets
// in the file, its attribute "style" and its other attributes.
namespace hobel::io {

struct SvgLook {
    // Passed on to what is in the element.
    bool visible = true;
    bool transparent = false;
    doc::Colour current; // the property "color"
    SvgPaint fill{SvgPaint::Kind::Colour, {}};
    SvgPaint stroke;
    bool fillOpaque = true; // at least a little
    bool strokeOpaque = true;
    bool strokeWide = true; // its width is not 0
    bool dashed = false;
    bool markers = false;

    // Only of the element itself.
    bool displayed = true;
    bool clipped = false; // or masked
    bool overflows = false; // what reaches out of a view of its own is seen
    geom::Transform transform;
    bool transformWrong = false; // then it counts as none

    bool filled() const { return fillOpaque && fill.kind != SvgPaint::Kind::None; }
    bool stroked() const {
        return strokeOpaque && strokeWide && stroke.kind != SvgPaint::Kind::None;
    }
};

class SvgStyles {
public:
    // The tree must outlive this.
    explicit SvgStyles(const SvgTree& tree);

    SvgLook look(std::size_t node, const SvgLook& around);

    // About the number of rules looked at so far. A file can have many for each element.
    qint64 work() const { return m_work; }
    // Selectors and parts of style sheets that are not understood, and so have no effect.
    const QStringList& unread() const { return m_unread; }

private:
    enum class Property : std::uint8_t;
    static constexpr std::size_t kProperties = 20;
    struct Declaration {
        Property property;
        QString value;
        bool important;
    };
    // One element of a selector.
    struct Compound {
        QString type; // empty for any
        QString id;
        QStringList classes;
        bool parentOnly = false; // it is the parent of the one after it, and not further up
    };
    struct Rule {
        std::vector<Compound> compounds;
        int specificity;
        std::size_t block;
    };
    struct Winner { // of all that set a property
        int weight = -1;
        QStringView value;
        bool isFromSheet = false;
    };

    static std::optional<Property> propertyOf(QStringView name);
    static std::vector<Declaration> declarationsOf(QStringView block);
    void readSheet(const QString& sheet);
    std::optional<Rule> ruleOf(QStringView selector);
    bool matches(const Compound& compound, const SvgNode& node);
    bool matches(const Rule& rule, std::size_t node);

    const SvgTree& m_tree;
    std::vector<bool> m_isRead; // of each element, whether its look was asked for before
    std::vector<Rule> m_rules;
    std::vector<std::vector<Declaration>> m_blocks;
    // The rules by what their last element needs, each in one of them only.
    QHash<QString, std::vector<std::size_t>> m_byId;
    QHash<QString, std::vector<std::size_t>> m_byClass;
    QHash<QString, std::vector<std::size_t>> m_byType;
    std::vector<std::size_t> m_forAny;
    qint64 m_work = 0;
    QStringList m_unread;
};

} // namespace hobel::io
