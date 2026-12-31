// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "doc/selector.h"
#include "geom/check.h"
#include "geom/compare.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <utility>

namespace hobel::doc::detail {

namespace {

using geom::Finding;
using geom::Flaw;
using geom::Vec2;

constexpr const char* kOutside = "outside";

struct Named {
    Flaw flaw;
    const char* name;
};
constexpr Named kFlaws[]{{Flaw::Open, "open"},
                         {Flaw::Gap, "gap"},
                         {Flaw::Duplicate, "duplicate"},
                         {Flaw::Overlap, "overlap"},
                         {Flaw::SelfCrossing, "self_crossing"},
                         {Flaw::TinySegments, "tiny"}};

QStringList kindNames() {
    QStringList all;
    for (const Named& each : kFlaws)
        all << QString::fromLatin1(each.name);
    return all << QString::fromLatin1(kOutside);
}

QJsonArray point(Vec2 p) {
    return {p.x, p.y};
}

// Where a contour that geom::check() got comes from.
struct Origin {
    const Object* object; // on the layer
    const Object* path;   // the same, or a part of it
    std::size_t contour;  // in the path
};

QJsonObject findingJson(const char* kind, Vec2 at) {
    return {{QStringLiteral("kind"), QString::fromLatin1(kind)}, {QStringLiteral("at"), point(at)}};
}

QJsonObject findingJson(const char* kind, const Finding& finding,
                        const std::vector<Origin>& origins) {
    QJsonArray objects;
    QJsonArray contours;
    const auto add = [&](std::size_t i) {
        const Origin& origin = origins[i];
        if (!objects.contains(origin.object->id))
            objects.append(origin.object->id);
        contours.append(QJsonObject{{QStringLiteral("object"), origin.path->id},
                                    {QStringLiteral("contour"), qint64(origin.contour)}});
    };
    add(finding.first);
    if (finding.second != finding.first)
        add(finding.second);

    QJsonObject json = findingJson(kind, finding.at);
    json.insert(QStringLiteral("objects"), objects);
    json.insert(QStringLiteral("contours"), contours);
    switch (finding.flaw) {
    case Flaw::Open:
    case Flaw::Gap:
        json.insert(QStringLiteral("distance"), finding.size);
        break;
    case Flaw::Overlap:
        json.insert(QStringLiteral("length"), finding.size);
        break;
    case Flaw::SelfCrossing:
        json.insert(QStringLiteral("count"), qint64(finding.count));
        break;
    case Flaw::TinySegments:
        json.insert(QStringLiteral("count"), qint64(finding.count));
        json.insert(QStringLiteral("length"), finding.size);
        break;
    case Flaw::Duplicate:
        break;
    }
    return json;
}

// Counts what it is given, and keeps the first of each kind.
class Findings {
public:
    Findings(QStringList wanted, std::size_t limit)
        : m_wanted(std::move(wanted)), m_limit(limit), m_kinds(std::size_t(m_wanted.size())) {}

    bool wants(const char* kind) const { return m_wanted.contains(QLatin1String(kind)); }

    template <typename Describe> void add(const char* kind, Describe describe) {
        const auto k = m_wanted.indexOf(QLatin1String(kind));
        if (k < 0)
            return;
        Kind& all = m_kinds[std::size_t(k)];
        if (all.count++ < m_limit)
            all.first.push_back(describe());
    }

    QJsonObject json(bool isComplete) const {
        std::size_t total = 0;
        QJsonObject counts;
        QJsonArray first;
        for (std::size_t k = 0; k < m_kinds.size(); ++k) {
            total += m_kinds[k].count;
            counts.insert(m_wanted[qsizetype(k)], qint64(m_kinds[k].count));
            for (const QJsonObject& each : m_kinds[k].first)
                first.append(each);
        }
        return {{QStringLiteral("total"), qint64(total)},
                {QStringLiteral("counts"), counts},
                {QStringLiteral("findings"), first},
                {QStringLiteral("complete"), isComplete}};
    }

private:
    struct Kind {
        std::size_t count = 0;
        std::vector<QJsonObject> first;
    };
    QStringList m_wanted;
    std::size_t m_limit;
    std::vector<Kind> m_kinds;
};

// Whether an object reaches past the edges of its sheet, how far at most, and where.
void lookOutside(const ObjectPlace& place, Findings& findings) {
    const geom::Bounds box = objectBounds(*place.object);
    if (box.empty())
        return;
    const Size size = place.sheet->size;
    const Vec2 middle = midpoint(box.min, box.max);
    const std::array<std::pair<double, Vec2>, 4> edges{
        {{-box.min.x, {box.min.x, middle.y}},
         {box.max.x - size.width, {box.max.x, middle.y}},
         {-box.min.y, {middle.x, box.min.y}},
         {box.max.y - size.height, {middle.x, box.max.y}}}};
    const auto& furthest = *std::ranges::max_element(edges, {}, &std::pair<double, Vec2>::first);
    if (geom::isNothing(furthest.first))
        return;
    findings.add(kOutside, [&] {
        QJsonObject json = findingJson(kOutside, furthest.second);
        json.insert(QStringLiteral("objects"), QJsonArray{place.object->id});
        json.insert(QStringLiteral("distance"), furthest.first);
        json.insert(QStringLiteral("entirely"), geom::isAtMost(box.max.x, 0.0) ||
                                                    geom::isAtMost(box.max.y, 0.0) ||
                                                    geom::isAtLeast(box.min.x, size.width) ||
                                                    geom::isAtLeast(box.min.y, size.height));
        return json;
    });
}

QStringList wantedKinds(const Arguments& arguments) {
    const QStringList all = kindNames();
    if (!arguments.has("only"))
        return all;
    QStringList wanted;
    for (const QString& kind : all) // in this order, and each once
        if (arguments.list("only").contains(kind))
            wanted << kind;
    return wanted;
}

Result<QJsonObject> checkObjects(CommandContext& context, const Arguments& arguments) {
    const auto chosen = chosenObjects(context, arguments);
    if (!chosen)
        return chosen.error();
    const std::vector<ObjectPlace>& places = chosen.value();

    Findings findings(wantedKinds(arguments), std::size_t(arguments.integer("limit")));
    geom::CheckOptions options;
    options.gap = arguments.number("gap");
    options.smallest = arguments.number("smallest");
    options.overlapsAndCrossings = findings.wants("overlap") || findings.wants("self_crossing");

    bool isComplete = true;
    bool isCancelled = false;
    // What is on different sheets never meets. The places are in document order.
    for (std::size_t begin = 0; begin < places.size() && !isCancelled;) {
        const Sheet* sheet = places[begin].sheet;
        std::vector<const geom::Contour*> contours;
        std::vector<Origin> origins;
        std::size_t end = begin;
        for (; end < places.size() && places[end].sheet == sheet; ++end) {
            const Object& object = *places[end].object;
            lookOutside(places[end], findings);
            eachPath(object, [&](const Object& owner, const Path& path) {
                for (std::size_t c = 0; c < path.contours.size(); ++c) {
                    contours.push_back(&path.contours[c]);
                    origins.push_back({&object, &owner, c});
                }
            });
        }
        const auto report = geom::check(contours, options, [&](double part) {
            const double done =
                (double(begin) + part * double(end - begin)) / double(places.size());
            isCancelled = isCancelled || !context.goesOn(done, QStringLiteral("Checking"));
            return !isCancelled;
        });
        isComplete = isComplete && report.isComplete;
        for (const Finding& finding : report.findings) {
            const char* kind = std::ranges::find(kFlaws, finding.flaw, &Named::flaw)->name;
            findings.add(kind, [&] { return findingJson(kind, finding, origins); });
        }
        begin = end;
    }
    if (isCancelled)
        return CommandContext::cancelled();
    return findings.json(isComplete);
}

} // namespace

Command checkCommand() {
    Command command = declare(
        "project.check", "Look for what would go wrong when the drawing is cut.",
        Command::Effect::Reads,
        {Field::of(ValueType::Selector, "objects",
                   "Only these objects: ids, selected, or filters such as \"layer=Cut\".")
             .orElse(QStringLiteral("all")),
         Field::choice("only", "Look only for these kinds of findings.", kindNames()).many(),
         Field::number("gap", "Open ends up to this far apart are a gap.")
             .mm()
             .from(0)
             .orElse(geom::tol::kJoinGap),
         Field::number("smallest", "Segments shorter than this are tiny.")
             .mm()
             .from(0)
             .orElse(geom::tol::kJoinGap),
         Field::integer("limit", "The most findings of each kind in the result.")
             .from(1)
             .upTo(kMostPerPage)
             .orElse(100)},
        {Field::integer("total", "How many findings there are.").require(),
         Field::of(ValueType::Object, "counts", "How many there are of each kind.").require(),
         Field::of(ValueType::Object, "findings",
                   "By kind, the first of each: kind, at, objects, and what the kind has.")
             .many()
             .require(),
         Field::boolean("complete", "False if there was too much to look at everything.")
             .require()},
        checkObjects);
    command.details = QStringLiteral(
        "Nothing is changed. open is a contour that is not closed; distance is between its ends. "
        "gap is two open ends that touch or nearly touch. duplicate is two contours that are the "
        "same up to 0.001 mm, the second above the first, whichever way they run. overlap is "
        "contours that run along each other, or one along itself, for the length given. "
        "self_crossing is a contour that crosses or touches itself, count times. tiny is a "
        "contour with count segments shorter than smallest; length is the shortest. outside is "
        "an object that reaches past the edge of its sheet, by the distance given, or is "
        "entirely off it. at is the place, or the first or worst of several. objects are what "
        "other commands take; contours say where in them it is, as query.segments counts them. "
        "Hidden and locked layers are looked at too, and each sheet by itself. Contours that "
        "cross each other are not told of. path.remove-doubled removes duplicates and overlaps.");
    return command;
}

} // namespace hobel::doc::detail
