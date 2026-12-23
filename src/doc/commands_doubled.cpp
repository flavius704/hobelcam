// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "geom/doubled.h"

#include <map>
#include <utility>

namespace hobel::doc::detail {

namespace {

using geom::Contour;
using geom::Vec2;

// What is left of the contours of a path.
using Left = std::map<const Object*, std::vector<Contour>>;

// The contours that are compared with each other, and where they come from.
struct Heap {
    std::vector<const Contour*> contours;
    std::vector<std::pair<const Object*, std::size_t>> origins; // the path, and which in it
};

// The topmost come first, because the first stays: it is the one that is seen. Drawings from
// other programs often have the filling of a shape on one layer and its outline on another above.
Heap heapOf(const std::vector<ObjectPlace>& places, std::size_t begin, std::size_t end) {
    std::vector<std::pair<const Object*, const Path*>> paths;
    for (std::size_t i = begin; i < end; ++i)
        eachPath(*places[i].object,
                 [&](const Object& owner, const Path& path) { paths.push_back({&owner, &path}); });
    Heap heap;
    for (auto it = paths.rbegin(); it != paths.rend(); ++it)
        for (std::size_t c = 0; c < it->second->contours.size(); ++c) {
            heap.contours.push_back(&it->second->contours[c]);
            heap.origins.push_back({it->first, c});
        }
    return heap;
}

class Report {
public:
    void add(const Heap& heap, const geom::DoubledOutcome& outcome) {
        for (const geom::DoubledCut& cut : outcome.cuts) {
            const auto& [object, contour] = heap.origins[cut.contour];
            const std::vector<Contour>& left = *outcome.contours[cut.contour];
            m_length += cut.length;
            ++(left.empty() ? m_removed : m_shortened);
            if (heap.contours[cut.contour]->closed() && !left.empty() && !left.front().closed())
                ++m_opened;
            if (m_cuts.size() >= kMostPerPage)
                continue;
            m_cuts.append(
                QJsonObject{{QStringLiteral("object"), object->id},
                            {QStringLiteral("contour"), qint64(contour)},
                            {QStringLiteral("at"), QJsonArray{cut.at.x, cut.at.y}},
                            {QStringLiteral("length"), cut.length},
                            {QStringLiteral("gone"), left.empty()}});
        }
    }

    QJsonObject json(QJsonArray changed, QJsonArray gone) const {
        return {{QStringLiteral("ids"), std::move(changed)},
                {QStringLiteral("gone"), std::move(gone)},
                {QStringLiteral("removed"), m_removed},
                {QStringLiteral("shortened"), m_shortened},
                {QStringLiteral("opened"), m_opened},
                {QStringLiteral("length"), m_length},
                {QStringLiteral("cuts"), m_cuts}};
    }

private:
    QJsonArray m_cuts;
    qint64 m_removed = 0;
    qint64 m_shortened = 0;
    qint64 m_opened = 0;
    double m_length = 0.0;
};

void note(const Heap& heap, geom::DoubledOutcome outcome, Left& left) {
    for (std::size_t i = 0; i < heap.contours.size();) {
        const Object* object = heap.origins[i].first;
        std::vector<Contour> contours;
        bool isChanged = false;
        for (; i < heap.contours.size() && heap.origins[i].first == object; ++i) {
            isChanged = isChanged || outcome.contours[i];
            if (outcome.contours[i])
                std::ranges::move(*outcome.contours[i], std::back_inserter(contours));
            else
                contours.push_back(*heap.contours[i]);
        }
        if (isChanged)
            left.emplace(object, std::move(contours));
    }
}

Result<QJsonObject> removeDoubled(CommandContext& context, const Arguments& arguments) {
    const auto chosen = editableObjects(context, arguments);
    if (!chosen)
        return chosen.error();
    const std::vector<ObjectPlace>& places = chosen.value();
    const bool acrossLayers = arguments.boolean("across_layers");
    geom::DoubledOptions options;
    options.wholeOnly = arguments.boolean("whole_only");

    Left left;
    Report report;
    for (std::size_t begin = 0; begin < places.size();) {
        std::size_t end = begin;
        while (end < places.size() && (acrossLayers ? places[end].sheet == places[begin].sheet
                                                    : places[end].layer == places[begin].layer))
            ++end;
        const Heap heap = heapOf(places, begin, end);
        bool isCancelled = false;
        geom::DoubledOutcome outcome =
            geom::removeDoubled(heap.contours, options, [&](double part) {
                const double done =
                    (double(begin) + part * double(end - begin)) / double(places.size());
                isCancelled = !context.goesOn(done, QStringLiteral("Comparing"));
                return !isCancelled;
            });
        if (isCancelled)
            return CommandContext::cancelled();
        if (!outcome.isComplete)
            return refusal("limit",
                           QStringLiteral("Too much of the drawing lies close together."),
                           QStringLiteral("Take fewer objects at once."), "objects");
        report.add(heap, outcome);
        note(heap, std::move(outcome), left);
        begin = end;
    }

    Results results;
    QJsonArray gone;
    for (const ObjectPlace& place : places) {
        auto edited = withPaths(
            place.object, [&](const Object& path) -> Result<std::optional<std::vector<Contour>>> {
                const auto found = left.find(&path);
                if (found == left.end())
                    return std::optional<std::vector<Contour>>();
                return std::optional(std::move(found->second));
            });
        if (!edited)
            return edited.error();
        if (edited.value()) {
            results.push_back({edited.value()});
        } else {
            results.emplace_back();
            gone.append(place.object->id);
        }
    }
    auto ids = putBack(context, places, std::move(results));
    if (!ids)
        return ids.error();
    return report.json(std::move(ids).value(), std::move(gone));
}

} // namespace

Command removeDoubledCommand() {
    Command command =
        declare(
            "path.remove-doubled", "Remove what is drawn twice, so that it is cut once.",
            Command::Effect::Modifies,
            {objectsField(),
             Field::boolean("whole_only",
                            "Only remove contours that lie on others for all of their length, "
                            "and leave the rest as it is.")
                 .orElse(false),
             Field::boolean("across_layers",
                            "Compare the layers of a sheet with each other too, not only what "
                            "is on the same layer.")
                 .orElse(false)},
            {Field::of(ValueType::Id, "ids", "The chosen objects that changed and are left.")
                 .many()
                 .require(),
             Field::of(ValueType::Id, "gone", "The chosen objects of which nothing is left.")
                 .many()
                 .require(),
             Field::integer("removed", "How many contours are gone.").require(),
             Field::integer("shortened", "How many lost a part.").require(),
             Field::integer("opened", "How many of these were closed and are open now.").require(),
             Field::number("length", "How much is cut less, in all.").mm().require(),
             Field::of(ValueType::Object, "cuts",
                       "What was taken away: the path, which contour of it counted from 0 before "
                       "the change, at, length, and gone if nothing is left. At most 1024.")
                 .many()
                 .require()},
            removeDoubled);
    command.details = QStringLiteral(
        "Lines, arcs and curves count as one up to 0.001 mm apart. Of contours that are the "
        "same the topmost stays. Of others that run along each other, closed ones stay before "
        "open ones, then the longer ones, then the topmost. The other one loses the stretch they "
        "have in "
        "common, and what is left of it stays in the same path as one or more open contours. "
        "So two closed outlines with a common edge become one closed and one open; with "
        "whole_only they stay. Stretches up to 0.01 mm stay doubled, and rests as short as "
        "that go too. Only the chosen objects are compared, and sheets never with each other. "
        "The same line on two layers can be meant, once to engrave and once to cut, so look "
        "with dry_run before using across_layers. Live shapes and text that lose something "
        "become ordinary paths. Refused with limit if there is too much to compare.");
    return command;
}

} // namespace hobel::doc::detail
