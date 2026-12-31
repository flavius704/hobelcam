// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "doc/counted.h"

#include "geom/fit.h"
#include "geom/path.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <numeric>

namespace hobel::doc::detail {

Result<QJsonArray> putBack(CommandContext& context, const std::vector<ObjectPlace>& places,
                           Results results) {
    // All that is left to do, so nothing of it counts as a part of the work any more.
    Work work(context, QStringLiteral("Putting the objects back"));
    std::size_t done = 0;
    const auto goesOn = [&] { return ++done % kObjectsAtOnce != 0 || work.goesOn(1.0); };
    Totals more;
    QJsonArray ids;
    for (std::size_t i = 0; i < places.size(); ++i) {
        if (!goesOn())
            return CommandContext::cancelled();
        if (results[i] == std::vector{places[i].object})
            continue;
        const Totals before = totals(*places[i].object);
        more.objects -= before.objects;
        more.segments -= before.segments;
        for (const ObjectPtr& object : results[i]) {
            if (!goesOn())
                return CommandContext::cancelled();
            const Totals after = totals(*object);
            more.objects += after.objects;
            more.segments += after.segments;
            ids.append(object->id);
        }
    }
    if (const auto room = roomFor(context.project(), more, "objects"); !room)
        return room.error();
    for (std::size_t i = 0; i < places.size();) {
        const Layer& layer = *places[i].layer;
        std::vector<ObjectPtr> objects;
        bool changed = false;
        for (std::size_t at = 0; at < layer.objects.size(); ++at) {
            if (!goesOn())
                return CommandContext::cancelled();
            if (i < places.size() && places[i].layer == &layer && places[i].position == at) {
                changed = changed || results[i] != std::vector{places[i].object};
                std::ranges::move(results[i], std::back_inserter(objects));
                ++i;
            } else {
                objects.push_back(layer.objects[at]);
            }
        }
        if (changed)
            replaceLayer(context.project(),
                         edited(layer, [&](Layer& l) { l.objects = std::move(objects); }));
    }
    return ids;
}

namespace {

using geom::Contour;
using geom::PathOutcome;
using geom::PathResult;
using geom::Vec2;

constexpr auto kModifies = Command::Effect::Modifies;
constexpr double kUsualRadius = 1.0; // mm, about what a pointer hits in a whole sheet's view

Vec2 vec2(const QJsonValue& value) {
    const QJsonArray pair = value.toArray();
    return {pair[0].toDouble(), pair[1].toDouble()};
}

// The same object as an ordinary path with these contours.
Result<ObjectPtr> withContours(const Object& object, std::vector<Contour> contours) {
    if (const auto fits = storableContours(contours, object.id); !fits)
        return fits.error();
    auto copy = std::make_shared<Object>(object);
    copy->content = Path{std::move(contours), {}, {}, {}};
    return ObjectPtr(std::move(copy));
}

Result<ObjectPtr> newPath(CommandContext& context, std::vector<Contour> contours) {
    auto id = context.newId(IdKind::Object);
    if (!id)
        return id.error();
    return withContours(Object{std::move(id).value(), Group{}, {}}, std::move(contours));
}

// Places where something was left as it was.
class Skipped {
public:
    void add(Vec2 at, const char* reason, const Id& object = {}) {
        ++m_total;
        if (m_list.size() >= kMostPerPage)
            return;
        QJsonObject one{{QStringLiteral("at"), json(at)},
                        {QStringLiteral("reason"), QString::fromLatin1(reason)}};
        if (!object.isEmpty())
            one.insert(QStringLiteral("object"), object);
        m_list.append(one);
    }
    qint64 total() const { return m_total; }
    void addTo(QJsonObject& result) const {
        result.insert(QStringLiteral("skipped"), m_list);
        result.insert(QStringLiteral("skipped_total"), m_total);
    }

private:
    QJsonArray m_list;
    qint64 m_total = 0;
};

// How far a command is, by the segments it has done, as one path can be most of a drawing.
class Pace {
public:
    Pace(const CommandContext& context, QString message, const std::vector<ObjectPlace>& places)
        : m_work(context, std::move(message)) {
        for (const ObjectPlace& place : places)
            m_all += double(totals(*place.object).segments);
    }

    // Asks, and takes the next so many segments as begun. False when the command is cancelled.
    bool begins(std::size_t segments) {
        m_from = m_to;
        m_to += double(segments);
        return m_work.goesOn(at(m_from));
    }
    bool begins(const Contour& contour) { return begins(contour.segments().size()); }
    // Asks now and then in work on so many objects or contours that is no part of its own.
    bool goesOn(std::size_t count = 1) {
        m_since += count;
        if (m_since < kObjectsAtOnce)
            return true;
        m_since = 0;
        return m_work.goesOn(at(m_to));
    }
    // For a calculation with what was begun last.
    geom::GoesOn during() { return m_work.during({at(m_from), at(m_to)}); }

private:
    double at(double segments) const { return m_all > 0.0 ? std::min(segments / m_all, 1.0) : 0.0; }

    Work m_work;
    double m_all = 0.0;
    double m_from = 0.0;
    double m_to = 0.0;
    std::size_t m_since = 0;
};

// ---- Joining and closing

geom::Bridge bridge(const Arguments& arguments) {
    const QString with = arguments.text("with");
    return with == QLatin1String("line")    ? geom::Bridge::Line
           : with == QLatin1String("curve") ? geom::Bridge::Curve
                                            : geom::Bridge::Move;
}

// Joins the open contours of objects that lie next to each other, on a layer or in a group.
class Joining {
public:
    // `pace` has to live as long as this.
    Joining(double gap, geom::JoinRule rule, geom::Bridge bridge, Pace& pace)
        : m_gap(gap), m_rule(rule), m_bridge(bridge), m_pace(pace) {}

    // What each of them becomes: null when its contours all went to others.
    Result<std::vector<ObjectPtr>> among(const std::vector<ObjectPtr>& siblings) {
        std::vector<ObjectPtr> results = siblings;
        struct Origin {
            std::size_t sibling;
            std::size_t contour;
        };
        std::vector<Contour> open;
        std::vector<Origin> origins;
        std::size_t segments = 0;
        for (std::size_t i = 0; i < siblings.size(); ++i) {
            if (const auto* group = std::get_if<Group>(&siblings[i]->content)) {
                auto children = among(group->children);
                if (!children)
                    return children;
                if (children.value() == group->children)
                    continue;
                Group changed{std::move(children).value()};
                std::erase(changed.children, nullptr);
                changed.children.shrink_to_fit(); // undo keeps it
                auto copy = std::make_shared<Object>(*siblings[i]);
                copy->content = std::move(changed);
                results[i] = std::move(copy);
                continue;
            }
            const std::vector<Contour>& contours = contoursOf(*siblings[i]);
            for (std::size_t k = 0; k < contours.size(); ++k) {
                if (!m_pace.goesOn())
                    return CommandContext::cancelled();
                segments += contours[k].segments().size();
                if (!contours[k].closed()) {
                    open.push_back(contours[k]);
                    origins.push_back({i, k});
                }
            }
        }

        if (!m_pace.begins(segments))
            return CommandContext::cancelled();
        geom::JoinOutcome outcome = geom::join(open, m_gap, m_rule, m_bridge, m_pace.during());
        if (outcome.isStopped)
            return CommandContext::cancelled();
        for (const Vec2 at : outcome.crowded)
            m_skipped.add(at,
                          m_rule == geom::JoinRule::NearestOfTwo ? "equally_near" : "several_ends");
        for (const Vec2 at : outcome.doubled)
            m_skipped.add(at, "doubled");
        for (const Vec2 at : outcome.straight)
            m_skipped.add(at, "no_curve");

        // New contours by the object and the contour they replace; nothing for one that went.
        std::map<std::size_t, std::map<std::size_t, std::optional<Contour>>> changes;
        for (std::size_t i = 0; i < outcome.contours.size(); ++i) {
            const std::vector<std::size_t>& sources = outcome.sources[i];
            if (!m_pace.goesOn())
                return CommandContext::cancelled();
            const bool isClosed = outcome.contours[i].closed();
            ++(isClosed ? m_closed : m_open);
            m_joined += qint64(sources.size()) - (isClosed ? 0 : 1);
            if (sources.size() == 1 && !isClosed)
                continue;
            for (const std::size_t source : sources) {
                if (!m_pace.goesOn())
                    return CommandContext::cancelled();
                changes[origins[source].sibling][origins[source].contour] = std::nullopt;
            }
            const Origin& lowest = origins[std::ranges::min(sources)];
            changes[lowest.sibling][lowest.contour] = std::move(outcome.contours[i]);
        }
        for (auto& [sibling, changed] : changes) {
            const std::vector<Contour>& before = contoursOf(*siblings[sibling]);
            std::vector<Contour> after;
            for (std::size_t k = 0; k < before.size(); ++k) {
                if (!m_pace.goesOn())
                    return CommandContext::cancelled();
                const auto found = changed.find(k);
                if (found == changed.end())
                    after.push_back(before[k]);
                else if (found->second)
                    after.push_back(*std::move(found->second));
            }
            if (after.empty()) {
                results[sibling] = nullptr;
                continue;
            }
            auto made = withContours(*siblings[sibling], std::move(after));
            if (!made)
                return made.error();
            results[sibling] = std::move(made).value();
        }
        return results;
    }

    bool hasFoundEnds() const { return m_joined > 0 || m_skipped.total() > 0; }

    QJsonObject report(QJsonArray ids) const {
        QJsonObject result{{QStringLiteral("ids"), std::move(ids)},
                           {QStringLiteral("joined"), m_joined},
                           {QStringLiteral("closed"), m_closed},
                           {QStringLiteral("open"), m_open}};
        m_skipped.addTo(result);
        return result;
    }

private:
    double m_gap;
    geom::JoinRule m_rule;
    geom::Bridge m_bridge;
    Pace& m_pace;
    qint64 m_joined = 0;
    qint64 m_closed = 0;
    qint64 m_open = 0;
    Skipped m_skipped;
};

qint64 openContours(const Object& object) {
    if (const auto* group = std::get_if<Group>(&object.content))
        return std::accumulate(
            group->children.begin(), group->children.end(), qint64{0},
            [](qint64 sum, const ObjectPtr& child) { return sum + openContours(*child); });
    return std::ranges::count_if(contoursOf(object), [](const Contour& c) { return !c.closed(); });
}

Result<QJsonObject> join(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    const std::vector<ObjectPlace>& all = places.value();
    const bool nearest = arguments.boolean("nearest");
    if (nearest) {
        qint64 open = 0;
        for (const ObjectPlace& place : all)
            open += openContours(*place.object);
        if (open != 2)
            return refusal("not_two",
                           QStringLiteral("The nearest ends can be joined of two open contours "
                                          "only, and there are %1.")
                               .arg(open),
                           QStringLiteral("Choose two, or join ends within a gap."), "objects");
    }
    Pace pace(context, QStringLiteral("Joining"), all);
    Joining joining(arguments.number("gap"),
                    nearest ? geom::JoinRule::NearestOfTwo : geom::JoinRule::OnlyPairs,
                    bridge(arguments), pace);
    Results results;
    for (std::size_t i = 0; i < all.size();) {
        const Layer* layer = all[i].layer;
        std::vector<ObjectPtr> siblings;
        for (; i < all.size() && all[i].layer == layer; ++i)
            siblings.push_back(all[i].object);
        auto joined = joining.among(siblings);
        if (!joined)
            return joined.error();
        for (const ObjectPtr& object : joined.value())
            results.push_back(object ? std::vector{object} : std::vector<ObjectPtr>());
    }
    if (nearest && !joining.hasFoundEnds())
        return refusal("not_together",
                       QStringLiteral("The two contours are on different layers or not in the "
                                      "same group."),
                       {}, "objects");
    auto ids = putBack(context, all, std::move(results));
    if (!ids)
        return ids.error();
    return joining.report(std::move(ids).value());
}

// Edits every chosen object by itself. `make` is as for withPaths(), and begins each contour with
// the pace it is given.
Result<QJsonArray> editEach(
    CommandContext& context, const Arguments& arguments, QString message,
    const std::function<Result<std::optional<std::vector<Contour>>>(const Object&, Pace&)>& make) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    Pace pace(context, std::move(message), places.value());
    Results results;
    for (const ObjectPlace& place : places.value()) {
        auto made =
            withPaths(place.object, [&](const Object& object) { return make(object, pace); });
        if (!made)
            return made.error();
        results.push_back({std::move(made).value()});
    }
    return putBack(context, places.value(), std::move(results));
}

Result<QJsonObject> close(CommandContext& context, const Arguments& arguments) {
    const double gap = arguments.number("gap");
    const geom::Bridge with = bridge(arguments);
    const bool onlyNear = arguments.text("with") == u"none";
    Skipped skipped;
    qint64 closed = 0;
    auto ids = editEach(context, arguments, QStringLiteral("Closing"),
                        [&](const Object& object,
                            Pace& pace) -> Result<std::optional<std::vector<Contour>>> {
                            std::vector<Contour> contours = contoursOf(object);
                            bool changed = false;
                            for (Contour& contour : contours) {
                                if (!pace.begins(contour))
                                    return CommandContext::cancelled();
                                if (contour.closed())
                                    continue;
                                if (geom::isStraight(contour)) {
                                    skipped.add(contour.start(), "straight", object.id);
                                    continue;
                                }
                                if (onlyNear && geom::distance(contour.start(), contour.end()) >
                                                    std::max(gap, geom::tol::kSamePoint)) {
                                    skipped.add(contour.start(), "too_far", object.id);
                                    continue;
                                }
                                PathOutcome made = geom::close(contour, gap, with);
                                if (made.result != PathResult::Done) {
                                    skipped.add(contour.start(), "no_curve", object.id);
                                    continue;
                                }
                                // Two edges whose far ends are moved together can fall on each
                                // other.
                                if (geom::enclosesNothing(made.contours.front())) {
                                    skipped.add(contour.start(), "straight", object.id);
                                    continue;
                                }
                                contour = std::move(made.contours.front());
                                changed = true;
                                ++closed;
                            }
                            if (!changed)
                                return std::optional<std::vector<Contour>>();
                            return std::optional(std::move(contours));
                        });
    if (!ids)
        return ids.error();
    QJsonObject result{{QStringLiteral("ids"), std::move(ids).value()},
                       {QStringLiteral("closed"), closed}};
    skipped.addTo(result);
    return result;
}

// ---- Fewer or simpler segments

using Fit = std::optional<Contour> (*)(const Contour&, double, const geom::GoesOn&);

CommandHandler refit(Fit fit, const char* message) {
    return [fit, message](CommandContext& context,
                          const Arguments& arguments) -> Result<QJsonObject> {
        const double tolerance = arguments.number("tolerance");
        qint64 before = 0;
        qint64 after = 0;
        auto ids = editEach(
            context, arguments, QString::fromLatin1(message),
            [&](const Object& object, Pace& pace) -> Result<std::optional<std::vector<Contour>>> {
                std::vector<Contour> contours;
                for (const Contour& contour : contoursOf(object)) {
                    if (!pace.begins(contour))
                        return CommandContext::cancelled();
                    auto fitted = fit(contour, tolerance, pace.during());
                    if (!fitted)
                        return CommandContext::cancelled();
                    contours.push_back(*std::move(fitted));
                    before += qint64(contour.segments().size());
                    after += qint64(contours.back().segments().size());
                }
                if (contours == contoursOf(object))
                    return std::optional<std::vector<Contour>>();
                return std::optional(std::move(contours));
            });
        if (!ids)
            return ids.error();
        return QJsonObject{{QStringLiteral("ids"), std::move(ids).value()},
                           {QStringLiteral("before"), before},
                           {QStringLiteral("after"), after}};
    };
}

// ---- Taking apart

// How many objects a path becomes.
std::size_t partsOf(const Object& path, bool intoSegments) {
    const std::vector<Contour>& contours = contoursOf(path);
    if (!intoSegments)
        return contours.size();
    std::size_t count = 0;
    for (const Contour& contour : contours)
        count += contour.segments().size();
    return count;
}

Result<std::vector<ObjectPtr>> apart(CommandContext& context, const ObjectPtr& object,
                                     bool intoSegments, Pace& pace) {
    if (const auto* group = std::get_if<Group>(&object->content)) {
        Group changed;
        for (const ObjectPtr& child : group->children) {
            auto made = apart(context, child, intoSegments, pace);
            if (!made)
                return made;
            std::ranges::move(made.value(), std::back_inserter(changed.children));
        }
        if (changed.children == group->children)
            return std::vector{object};
        changed.children.shrink_to_fit(); // undo keeps it
        auto copy = std::make_shared<Object>(*object);
        copy->content = std::move(changed);
        return std::vector<ObjectPtr>{std::move(copy)};
    }
    if (partsOf(*object, intoSegments) == 1)
        return std::vector{object};
    std::vector<ObjectPtr> parts;
    const auto add = [&](Contour contour) -> Result<bool> {
        if (!pace.begins(contour))
            return CommandContext::cancelled();
        auto part = parts.empty() ? withContours(*object, {std::move(contour)})
                                  : newPath(context, {std::move(contour)});
        if (!part)
            return part.error();
        parts.push_back(std::move(part).value());
        return true;
    };
    for (const Contour& contour : contoursOf(*object)) {
        if (!intoSegments) {
            if (const auto added = add(contour); !added)
                return added.error();
            continue;
        }
        for (const geom::Segment& segment : contour.segments())
            if (const auto added = add(*Contour::fromSegments({segment}, false)); !added)
                return added.error();
    }
    return parts;
}

Result<QJsonObject> breakApart(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    const bool intoSegments = arguments.text("into") == u"segments";
    // Asked before they are all made, which could take far more memory than the project.
    std::int64_t more = 0;
    for (const ObjectPlace& place : places.value()) {
        std::vector<ObjectPtr> paths;
        collectPaths(place.object, paths);
        for (const ObjectPtr& path : paths)
            more += std::int64_t(partsOf(*path, intoSegments)) - 1;
    }
    if (const auto room = roomFor(context.project(), {more, 0}, "objects"); !room)
        return room.error();
    Pace pace(context, QStringLiteral("Taking apart"), places.value());
    Results results;
    for (const ObjectPlace& place : places.value()) {
        auto parts = apart(context, place.object, intoSegments, pace);
        if (!parts)
            return parts.error();
        results.push_back(std::move(parts).value());
    }
    auto ids = putBack(context, places.value(), std::move(results));
    if (!ids)
        return ids.error();
    return QJsonObject{{QStringLiteral("ids"), std::move(ids).value()}};
}

// ---- One contour at a point

// Every path on the layer or in the object with its place, bottom to top.
template <typename Visit>
void eachPlace(const std::vector<ObjectPtr>& objects, ObjectPlace in, const Visit& visit) {
    for (std::size_t i = 0; i < objects.size(); ++i) {
        in.object = objects[i];
        in.position = i;
        if (const auto* group = std::get_if<Group>(&objects[i]->content)) {
            ObjectPlace inside = in;
            inside.group = objects[i].get();
            eachPlace(group->children, inside, visit);
        } else {
            visit(in);
        }
    }
}

struct Target {
    ObjectPlace place;
    std::size_t contour = 0;
};

bool isNear(const geom::Bounds& bounds, Vec2 p, double radius) {
    return p.x >= bounds.min.x - radius && p.x <= bounds.max.x + radius &&
           p.y >= bounds.min.y - radius && p.y <= bounds.max.y + radius;
}

bool areNear(const geom::Bounds& a, const geom::Bounds& b, double distance) {
    return a.min.x <= b.max.x + distance && b.min.x <= a.max.x + distance &&
           a.min.y <= b.max.y + distance && b.min.y <= a.max.y + distance;
}

// The contour nearest to "at": of the path "object" names, or of all that is visible and not
// locked on the sheet "sheet" names. `distanceTo` says how far a contour is, or infinity for
// one that does not count.
Result<Target> targetArgument(const CommandContext& context, const Arguments& arguments,
                              const std::function<double(const Contour&, Vec2)>& distanceTo,
                              const char* what) {
    const bool byObject = arguments.has("object");
    if (byObject == arguments.has("sheet"))
        return refusal(byObject ? "invalid_format" : "missing_argument",
                       byObject ? QStringLiteral("Give the object or the sheet, not both.")
                                : QStringLiteral("Say which object, or on which sheet to look."),
                       {}, byObject ? "sheet" : "object");
    const geom::Vec2 at = arguments.pair("at");
    const double radius = arguments.number("radius");
    std::optional<Target> nearest;
    double least = radius;
    const auto look = [&](const ObjectPlace& place) {
        const std::vector<Contour>& contours = contoursOf(*place.object);
        for (std::size_t i = 0; i < contours.size(); ++i) {
            const double reach = least + geom::tol::kSamePoint;
            if (!isNear(contours[i].bounds(), at, reach))
                continue;
            // Of equally near ones the topmost, which is the one that is seen.
            if (const double distance = distanceTo(contours[i], at); distance <= reach) {
                least = std::min(least, distance);
                nearest = Target{place, i};
            }
        }
    };
    if (byObject) {
        const auto place = editablePath(context.project(), arguments);
        if (!place)
            return place.error();
        look(place.value());
    } else {
        const auto sheet = sheetArgument(context.project(), arguments, "sheet");
        if (!sheet)
            return sheet.error();
        for (const LayerPtr& layer : sheet.value()->layers)
            if (layer->visible && !layer->locked)
                eachPlace(layer->objects, {sheet.value(), layer.get(), nullptr, nullptr, 0}, look);
    }
    if (nearest)
        return *nearest;
    return refusal("not_found",
                   QStringLiteral("There is no %1 within %2 mm of %3,%4%5.")
                       .arg(QString::fromLatin1(what))
                       .arg(radius)
                       .arg(at.x)
                       .arg(at.y)
                       .arg(byObject
                                ? QString()
                                : QStringLiteral(" on a layer that is visible and not locked")),
                   QStringLiteral("query.segments gives the points of an object."), "at");
}

// About how many simple steps it takes to look at a contour and copy it.
constexpr std::size_t kCopyWork = 50;

// The contours the target can meet: those of the objects `name` chooses, or all that are
// visible on its sheet and the others of its own path. Without the target itself, and only what
// `counts`, as they are copied. Only some of them once `goesOn` says no.
Result<std::vector<Contour>> othersThan(const CommandContext& context, const Arguments& arguments,
                                        const Target& target, const char* name,
                                        const std::function<bool(const Contour&)>& counts,
                                        const geom::GoesOn& goesOn = {}) {
    std::vector<Contour> others;
    geom::detail::Asking asking(goesOn);
    std::size_t all = 0;
    std::size_t begun = 0;
    const auto add = [&](const ObjectPtr& object) {
        const double part = double(begun++) / double(std::max<std::size_t>(all, 1));
        std::vector<ObjectPtr> paths;
        collectPaths(object, paths);
        for (const ObjectPtr& path : paths) {
            const std::vector<Contour>& contours = contoursOf(*path);
            for (std::size_t i = 0; i < contours.size() && asking.mayGoOn(part, kCopyWork); ++i)
                if ((path != target.place.object || i != target.contour) && counts(contours[i]))
                    others.push_back(contours[i]);
        }
    };
    if (arguments.has(name)) {
        const auto places = chosenObjects(context, arguments, name);
        if (!places)
            return places.error();
        all = places.value().size();
        for (const ObjectPlace& place : places.value()) {
            if (place.sheet != target.place.sheet)
                return refusal("other_sheet",
                               QStringLiteral("Object %1 is on sheet %2, and the path is on sheet "
                                              "%3.")
                                   .arg(place.object->id, place.sheet->id, target.place.sheet->id),
                               {}, name);
            add(place.object);
        }
        return others;
    }
    for (const LayerPtr& layer : target.place.sheet->layers)
        if (layer->visible)
            all += layer->objects.size();
    for (const LayerPtr& layer : target.place.sheet->layers)
        if (layer->visible)
            for (const ObjectPtr& object : layer->objects)
                add(object);
    if (!target.place.layer->visible)
        add(target.place.object);
    return others;
}

// Gives the path these contours and puts one new path directly above it for each of `rest`.
// Returns the ids, its own first.
Result<QJsonArray> replaceWith(CommandContext& context, const ObjectPlace& place,
                               std::vector<Contour> contours, std::vector<Contour> rest) {
    std::int64_t more = -totals(*place.object).segments;
    for (const auto* all : {&contours, &rest})
        for (const Contour& contour : *all)
            more += std::int64_t(contour.segments().size());
    if (const auto room = roomFor(context.project(), {std::int64_t(rest.size()), more}, "at");
        !room)
        return room.error();
    auto first = withContours(*place.object, std::move(contours));
    if (!first)
        return first.error();
    std::vector<ObjectPtr> made{std::move(first).value()};
    for (Contour& contour : rest) {
        auto next = newPath(context, {std::move(contour)});
        if (!next)
            return next.error();
        made.push_back(std::move(next).value());
    }
    QJsonArray ids;
    for (const ObjectPtr& object : made)
        ids.append(object->id);
    const auto put = [&](std::vector<ObjectPtr>& list) {
        const auto at = list.begin() + std::ptrdiff_t(place.position);
        *at = made.front();
        list.insert(at + 1, made.begin() + 1, made.end());
        list.shrink_to_fit(); // undo keeps it
    };
    if (place.group)
        replaceObject(context.project(), edited(*place.group, [&](Object& group) {
                          put(std::get<Group>(group.content).children);
                      }));
    else
        replaceLayer(context.project(),
                     edited(*place.layer, [&](Layer& layer) { put(layer.objects); }));
    return ids;
}

double howFar(const Contour& contour, Vec2 p) {
    const geom::ContourPlace place = geom::nearestPlace(contour, p);
    return geom::distance(contour.segments()[place.segment].pointAt(place.t), p);
}

Result<QJsonObject> split(CommandContext& context, const Arguments& arguments) {
    const auto place = editablePath(context.project(), arguments);
    if (!place)
        return place.error();
    const bool hasNodes = arguments.has("nodes");
    if (!hasNodes && !arguments.has("at"))
        return refusal("missing_argument", QStringLiteral("Say at which points or nodes."), {},
                       "at");
    const std::vector<Contour>& contours = contoursOf(*place.value().object);
    const double radius = arguments.number("radius");
    std::vector<std::vector<geom::ContourPlace>> cuts(contours.size());
    if (hasNodes) {
        const Counted nodes = nodesIn(*place.value().object);
        for (const QJsonValue& number : arguments.list("nodes")) {
            const auto node = nodes.place(number.toInteger(), "nodes");
            if (!node)
                return node.error();
            const auto [contour, index] = node.value();
            const std::size_t segments = contours[contour].segments().size();
            // The last node of an open contour starts nothing.
            cuts[contour].push_back(index < segments ? geom::ContourPlace{index, 0.0}
                                                     : geom::ContourPlace{segments - 1, 1.0});
        }
    }
    // Finding the points is what takes long, as each is looked for on the whole path.
    Work work(context, QStringLiteral("Splitting"));
    const QJsonArray points = arguments.has("at") ? arguments.list("at") : QJsonArray{};
    for (qsizetype point = 0; point < points.size(); ++point) {
        if (!work.goesOn(double(point) / double(points.size())))
            return CommandContext::cancelled();
        const Vec2 at = vec2(points[point]);
        double least = std::numeric_limits<double>::infinity();
        std::size_t nearest = 0;
        for (std::size_t i = 0; i < contours.size(); ++i)
            if (const double distance = howFar(contours[i], at);
                distance < least - geom::tol::kSamePoint) {
                least = distance;
                nearest = i;
            }
        if (!(least <= radius + geom::tol::kSamePoint))
            return refusal("not_found",
                           QStringLiteral("Object %1 does not come within %2 mm of %3,%4.")
                               .arg(place.value().object->id)
                               .arg(radius)
                               .arg(at.x)
                               .arg(at.y),
                           QStringLiteral("query.segments gives the points of an object."), "at");
        cuts[nearest].push_back(geom::nearestPlace(contours[nearest], at));
    }
    std::vector<Contour> kept;
    std::vector<Contour> rest;
    bool changed = false;
    for (std::size_t i = 0; i < contours.size(); ++i) {
        PathOutcome outcome = geom::split(contours[i], cuts[i]);
        if (outcome.result != PathResult::Done) {
            kept.push_back(contours[i]);
            continue;
        }
        changed = true;
        kept.push_back(std::move(outcome.contours.front()));
        std::move(outcome.contours.begin() + 1, outcome.contours.end(), std::back_inserter(rest));
    }
    if (!changed)
        return refusal("nothing_to_cut",
                       QStringLiteral("An open contour is not cut at its own ends."), {},
                       hasNodes ? "nodes" : "at");
    auto ids = replaceWith(context, place.value(), std::move(kept), std::move(rest));
    if (!ids)
        return ids.error();
    return QJsonObject{{QStringLiteral("ids"), std::move(ids).value()}};
}

Result<QJsonObject> trim(CommandContext& context, const Arguments& arguments) {
    const auto target = targetArgument(context, arguments, howFar, "contour");
    if (!target)
        return target.error();
    const ObjectPlace& place = target.value().place;
    const geom::Bounds reach = contoursOf(*place.object)[target.value().contour].bounds();
    Work work(context, QStringLiteral("Trimming"));
    const auto cutters = othersThan(
        context, arguments, target.value(), "cutters",
        [&](const Contour& other) { return areNear(other.bounds(), reach, geom::tol::kCurve); },
        work.during({0.0, 0.2}));
    if (!cutters)
        return cutters.error();
    if (work.isCancelled())
        return CommandContext::cancelled();
    std::vector<Contour> contours = contoursOf(*place.object);
    Contour& contour = contours[target.value().contour];
    PathOutcome outcome =
        geom::trim(contour, cutters.value(), arguments.pair("at"), work.during({0.2, 1.0}));
    const Id& id = place.object->id;
    switch (outcome.result) {
    case PathResult::Stopped:
        return CommandContext::cancelled();
    case PathResult::NoIntersection:
        return refusal("no_intersection",
                       QStringLiteral("This contour of object %1 meets nothing, so there is no "
                                      "piece to remove.")
                           .arg(id),
                       QStringLiteral("To remove all of it, use arrange.delete."), "at");
    case PathResult::AtIntersection:
        return refusal("at_intersection",
                       QStringLiteral("The point is where object %1 meets something, so it does "
                                      "not say which side to remove.")
                           .arg(id),
                       QStringLiteral("Give a point in the middle of the piece."), "at");
    case PathResult::WouldVanish:
        return refusal(
            "nothing_left",
            QStringLiteral("Nothing would be left of this contour of object %1.").arg(id),
            QStringLiteral("To remove all of it, use arrange.delete."), "at");
    default:
        break;
    }
    contour = std::move(outcome.contours.front());
    std::vector<Contour> rest(std::make_move_iterator(outcome.contours.begin() + 1),
                              std::make_move_iterator(outcome.contours.end()));
    auto ids = replaceWith(context, place, std::move(contours), std::move(rest));
    if (!ids)
        return ids.error();
    return QJsonObject{{QStringLiteral("ids"), std::move(ids).value()}};
}

Result<QJsonObject> extend(CommandContext& context, const Arguments& arguments) {
    const auto toNearerEnd = [](const Contour& contour, Vec2 p) {
        return contour.closed()
                   ? std::numeric_limits<double>::infinity()
                   : std::min(geom::distance(contour.start(), p), geom::distance(contour.end(), p));
    };
    const auto target = targetArgument(context, arguments, toNearerEnd, "end of an open contour");
    if (!target)
        return target.error();
    const ObjectPlace& place = target.value().place;
    const auto boundaries = othersThan(context, arguments, target.value(), "boundaries",
                                       [](const Contour&) { return true; });
    if (!boundaries)
        return boundaries.error();
    std::vector<Contour> contours = contoursOf(*place.object);
    Contour& contour = contours[target.value().contour];
    const Vec2 at = arguments.pair("at");
    const bool atStart = geom::distance(contour.start(), at) < geom::distance(contour.end(), at);
    PathOutcome outcome = geom::extend(
        contour, atStart ? geom::ContourEnd::Start : geom::ContourEnd::End, boundaries.value());
    const Id id = place.object->id;
    if (outcome.result == PathResult::CubicEnd)
        return refusal("cubic_edge",
                       QStringLiteral("Object %1 ends there in a Bézier curve, which has no "
                                      "natural way to go on.")
                           .arg(id),
                       QStringLiteral("path.fit-arcs turns it into arcs."), "at");
    if (outcome.result != PathResult::Done)
        return refusal("no_boundary",
                       QStringLiteral("Object %1 meets nothing on its way from there.").arg(id), {},
                       "at");
    contour = std::move(outcome.contours.front());
    const Vec2 to = atStart ? contour.start() : contour.end();
    auto ids = replaceWith(context, place, std::move(contours), {});
    if (!ids)
        return ids.error();
    return QJsonObject{{QStringLiteral("id"), id}, {QStringLiteral("to"), json(to)}};
}

} // namespace

std::vector<Command> pathCommands() {
    const auto withDetails = [](Command command, const QString& details) {
        command.details = details;
        return command;
    };
    const auto lengthField = [](const char* name, const char* summary, double usual) {
        return Field::number(name, summary).mm().from(0).orElse(usual);
    };
    const QStringList ways{QStringLiteral("move"), QStringLiteral("line"), QStringLiteral("curve")};
    const Field changed =
        Field::of(ValueType::Id, "ids", "The chosen objects that changed and are left.")
            .many()
            .require();
    const auto skipped = [](const char* summary) {
        return Field::of(ValueType::Object, "skipped", summary).many().require();
    };
    const Field skippedTotal =
        Field::integer("skipped_total", "How many places were left as they were.").require();
    const Field closed = Field::integer("closed", "How many contours were closed.").require();
    const Field tolerance =
        Field::number("tolerance", "How far the new outline may be from the old.")
            .mm()
            .above(geom::tol::kSamePoint)
            .orElse(0.01);
    const Field object =
        Field::of(ValueType::Id, "object", "A path. One in a group can be named too.");
    const Field sheet = Field::of(ValueType::Id, "sheet",
                                  "Instead of an object: take the nearest one on this sheet.");
    const Field radius = lengthField("radius", "How far from the point to look.", kUsualRadius);
    const Field pieces =
        Field::of(ValueType::Id, "ids", "The path, and the new ones directly above it.")
            .many()
            .require();
    const QString common = QStringLiteral(
        " Objects keep their ids; one that changes becomes an ordinary path. Refused with locked "
        "if an object is on a locked layer.");
    const QString byPoint = QStringLiteral(
        " Say which path with object, or give a sheet to take the nearest on its visible layers "
        "that are not locked. Refused with not_found if there is none within the radius");

    std::vector<Command> all;
    all.push_back(withDetails(
        declare("path.join", "Join open contours whose ends meet.", kModifies,
                {objectsField(),
                 lengthField("gap", "Ends this far apart are joined.", geom::tol::kJoinGap),
                 Field::choice("with", "What closes the gap.", ways).orElse(ways[0]),
                 Field::boolean("nearest", "Join exactly two open contours at the two ends that "
                                           "are nearest to each other, whatever gap is.")
                     .orElse(false)},
                {changed,
                 Field::integer("joined", "At how many places ends were joined.").require(), closed,
                 Field::integer("open", "How many contours of the objects are open now.").require(),
                 skipped("Ends that met but were left apart, each place with at and reason, at "
                         "most 1024."),
                 skippedTotal},
                join),
        QStringLiteral(
            "Two ends are joined only if no third one is near either of them, so that nothing is "
            "guessed. Where more meet, all stay apart, with the reason several_ends. Two that "
            "run back along each other from where they meet stay apart too, with the reason "
            "doubled, as they are most often the same line drawn twice. So does a chain that would "
            "close and enclose nothing, open where its gap is widest. Remove what is doubled "
            "and join again. A gap is closed by moving both ends to its middle, with a line, or "
            "with a curve that goes on in the direction of both ends. Ends within 0.01 mm of each "
            "other are always moved. Two ends that run along one line without pointing at each "
            "other have no such curve and stay apart, with the reason no_curve. With nearest, two "
            "pairs of ends can be equally near, as with two parallel lines: then the one further "
            "left is joined, or the lower one, but none with the reason equally_near if one end "
            "belongs to both. Refused with not_two if there are not two open contours, and with "
            "not_together if they are not on one layer and in one group. Contours are "
            "joined with others on the same layer, and in a group only with others of that group. "
            "The joined contour belongs to the lowest of the objects, and objects with nothing "
            "left go.") +
            common));
    all.push_back(withDetails(
        declare("path.close", "Close open contours.", kModifies,
                {objectsField(),
                 lengthField("gap", "Ends this far apart are moved together in any case.",
                             geom::tol::kJoinGap),
                 Field::choice("with", "What closes a larger gap.",
                               ways + QStringList{QStringLiteral("none")})
                     .orElse(ways[1])},
                {changed, closed,
                 skipped("Contours left open, each with object, at and reason, at most 1024."),
                 skippedTotal},
                close),
        QStringLiteral("Each by itself: by moving both ends to the middle between them, with a "
                       "line from its end to its start, or with a curve that goes on in the "
                       "direction of both. With none, only ends within gap are closed and the "
                       "others stay open, with the reason too_far. One that would enclose nothing, "
                       "as it runs along a straight line or back over all of its way, stays "
                       "open, with the reason straight. So does one whose ends run along one line "
                       "without pointing at each other, if a curve is asked for, with the reason "
                       "no_curve. To join contours with each other, use path.join.") +
            common));
    all.push_back(withDetails(
        declare(
            "path.break-apart", "Make every contour a path of its own.", kModifies,
            {objectsField(), Field::choice("into", "What becomes a path of its own.",
                                           {QStringLiteral("contours"), QStringLiteral("segments")})
                                 .orElse(QStringLiteral("contours"))},
            {Field::of(ValueType::Id, "ids",
                       "The top-level objects that changed or are new, in document order.")
                 .many()
                 .require()},
            breakApart),
        QStringLiteral("The first one keeps the id, and the others are put directly above it in "
                       "their order. In a group they stay in the group. A hole becomes an object "
                       "like any other.") +
            common));
    all.push_back(withDetails(
        declare("path.split", "Cut a path at points or nodes.", kModifies,
                {Field(object).require(),
                 Field::of(ValueType::Point, "at", "Cut where the path is nearest to these points.")
                     .mm()
                     .many(1, kMostPerPage),
                 radius,
                 Field::integer("nodes", "Cut at these nodes, by their numbers from query.nodes.")
                     .from(0)
                     .many(1, kMostPerPage)},
                {pieces}, split),
        QStringLiteral(
            "Every piece after the first becomes a path of its own. A closed contour cut at one "
            "point stays one piece, open there. Where several segments are at one place, a point "
            "does not say which of them is meant, but the number of a node does. Refused with "
            "not_found if the path is farther "
            "from a point than the radius, and with nothing_to_cut if all are at the ends of open "
            "contours.") +
            common));
    all.push_back(withDetails(
        declare(
            "path.trim", "Remove the piece of a contour between two crossings.", kModifies,
            {object, sheet,
             Field::of(ValueType::Point, "at", "A point on the piece to remove.").mm().require(),
             radius,
             Field::of(ValueType::Selector, "cutters",
                       "Only what meets these counts. Without it, everything visible on the "
                       "sheet does.")},
            {pieces}, trim),
        QStringLiteral(
            "The piece reaches to the nearest places on both sides where the contour meets "
            "something, itself included, or to its end. If two pieces are left, the second "
            "becomes a path of its own.") +
            byPoint +
            QStringLiteral(", with no_intersection if the contour meets nothing, with "
                           "at_intersection if the point is where it does, and with nothing_left "
                           "if all of it would go.") +
            common));
    all.push_back(withDetails(
        declare(
            "path.extend", "Lengthen the end of an open contour until it meets something.",
            kModifies,
            {object, sheet,
             Field::of(ValueType::Point, "at", "A point near the end to lengthen.").mm().require(),
             radius,
             Field::of(ValueType::Selector, "boundaries",
                       "Stop only at these and at the contour itself. Without it, "
                       "everything visible on the sheet counts.")},
            {Field::of(ValueType::Id, "id", "The path.").require(),
             Field::of(ValueType::Point, "to", "Where it ends now.").mm().require()},
            extend),
        QStringLiteral("A line goes on straight and an arc along its circle. If something is met "
                       "right at the end already, it goes on to the next.") +
            byPoint +
            QStringLiteral(", with no_boundary if nothing is met, and with cubic_edge if the "
                           "contour ends in a Bézier curve.") +
            common));
    const std::vector<Field> counts{changed,
                                    Field::integer("before", "Segments the objects had.").require(),
                                    Field::integer("after", "Segments they have now.").require()};
    all.push_back(withDetails(
        declare("path.simplify", "Leave out points that lines hardly need.", kModifies,
                {objectsField(), tolerance}, counts, refit(&geom::simplify, "Simplifying")),
        QStringLiteral("Only runs of straight lines change; arcs and Bézier curves stay. For "
                       "curves drawn with many short lines, path.fit-arcs is better.") +
            common));
    all.push_back(withDetails(
        declare("path.fit-arcs", "Replace curves and runs of short lines with arcs and lines.",
                kModifies, {objectsField(), tolerance}, counts,
                refit(&geom::fitArcs, "Fitting arcs")),
        QStringLiteral("Bézier curves become arcs that meet smoothly, and runs of lines become "
                       "single lines and arcs. The new outline stays within the tolerance of the "
                       "old one.") +
            common));
    return all;
}

} // namespace hobel::doc::detail
