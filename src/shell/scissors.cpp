// SPDX-License-Identifier: EUPL-1.2
#include "shell/scissors.h"

#include <utility>

namespace hobel::shell {

Scissors::Cut Scissors::at(const proto::ViewPtr& view, const SheetIndex& index, geom::Vec2 point,
                           double reach) {
    using Kind = Cut::Kind;
    const std::optional<SheetIndex::Outline> outline = index.outlineAt(point, reach);
    if (!outline)
        return {index.isLockedAt(point, reach) ? Kind::Locked : Kind::Nothing, {}, {}};
    if (!m_target || m_target->view != view || m_target->outline != *outline) {
        std::vector<doc::Id> objects{outline->drawable->id};
        std::vector<geom::Contour> others;
        for (const SheetIndex::Outline& other : index.around(*outline)) {
            others.push_back(*other);
            // Those of one object come one after the other.
            if (other.drawable != outline->drawable && other.drawable->id != objects.back())
                objects.push_back(other.drawable->id);
        }
        m_target.emplace(
            Target{view, *outline, std::move(objects), geom::Trimmer(**outline, others)});
    }
    geom::PathOutcome removed = m_target->trimmer.removed(point);
    Cut cut{Kind::NoMeeting, {}, m_target->objects};
    switch (removed.result) {
    case geom::PathResult::Done:
        cut.kind = Kind::Piece;
        break;
    case geom::PathResult::WouldVanish:
        cut.kind = outline->drawable->contours.size() == 1 ? Kind::Object : Kind::Contour;
        break;
    case geom::PathResult::AtIntersection:
        cut.kind = Kind::AtMeeting;
        break;
    default:
        break;
    }
    if (!removed.contours.empty() && cut.kind != Kind::Contour)
        cut.piece = std::move(removed.contours.front());
    return cut;
}

} // namespace hobel::shell
