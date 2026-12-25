// SPDX-License-Identifier: EUPL-1.2
#include "io/doc_bytes.h"

#include <QtEndian>

#include <array>
#include <bit>
#include <cmath>
#include <concepts>
#include <limits>
#include <type_traits>
#include <utility>

namespace hobel::io {
namespace {

using namespace doc;
using geom::Contour;
using geom::Segment;
using geom::Transform;
using geom::Vec2;

// Out writes a value and In reads it, both with the same list of its fields below: `T` is
// const for Out. The lists name every member of a structure, so that they stop compiling if
// one is added.
template <class T, class Of>
concept Is = std::same_as<std::remove_const_t<T>, Of>;

// Numbers are little-endian. Lists and texts begin with their length.
class Out {
public:
    static constexpr bool kReads = false;

    template <class... T> void operator()(const T&... values) { (put(values), ...); }

    void number(std::integral auto value) {
        std::array<char, sizeof(value)> bytes{};
        qToLittleEndian(value, bytes.data());
        m_bytes.append(bytes.data(), bytes.size());
    }
    void count(qsizetype n) { number(qint64(n)); }
    void raw(QByteArrayView bytes) { m_bytes.append(bytes); }

    QByteArray take() { return std::move(m_bytes); }

    // What a container holds is written as its ids only, as Delta wants it.
    bool idsOnly = false;

private:
    template <class T> void put(const T& value) { fields(*this, value); }
    QByteArray m_bytes;
};

class In {
public:
    static constexpr bool kReads = true;

    explicit In(QByteArrayView bytes) : m_left(bytes) {}

    template <class... T> void operator()(T&... values) { (get(values), ...); }

    template <std::integral T> T number() {
        const QByteArrayView bytes = raw(sizeof(T));
        return isGood() ? qFromLittleEndian<T>(bytes.data()) : T();
    }
    // Everything takes a byte at least, so no more can be left.
    qsizetype count() {
        const auto n = number<qint64>();
        if (n < 0 || n > m_left.size())
            fail();
        return isGood() ? qsizetype(n) : 0;
    }
    QByteArrayView raw(qsizetype size) {
        if (size > m_left.size())
            fail();
        if (!isGood())
            return {};
        const QByteArrayView bytes = m_left.first(size);
        m_left = m_left.sliced(size);
        return bytes;
    }

    // From then on every number is 0 and every list empty.
    void fail() {
        m_isGood = false;
        m_left = {};
    }
    bool isGood() const { return m_isGood; }
    bool isDone() const { return m_isGood && m_left.isEmpty(); }

    bool idsOnly = false;
    int depth = 0; // of groups

private:
    template <class T> void get(T& value) {
        if (isGood())
            fields(*this, value);
    }
    QByteArrayView m_left;
    bool m_isGood = true;
};

// ---- Simple values

template <class S, class T>
    requires(std::integral<std::remove_const_t<T>> && !Is<T, bool>)
void fields(S& s, T& value) {
    if constexpr (S::kReads)
        value = s.template number<T>();
    else
        s.number(value);
}

template <class S> void fields(S& s, Is<bool> auto& value) {
    if constexpr (S::kReads) {
        const auto byte = s.template number<quint8>();
        if (byte > 1)
            s.fail();
        value = byte == 1;
    } else {
        s.number(quint8(value ? 1 : 0));
    }
}

template <class S> void fields(S& s, Is<double> auto& value) {
    if constexpr (S::kReads) {
        value = std::bit_cast<double>(s.template number<quint64>());
        if (!std::isfinite(value))
            s.fail();
    } else {
        s.number(std::bit_cast<quint64>(value));
    }
}

// `last` is the last of the values, which count from 0.
template <class S, class T> void choice(S& s, T& value, std::remove_const_t<T> last) {
    if constexpr (S::kReads) {
        const auto byte = s.template number<quint8>();
        if (byte > quint8(last))
            s.fail();
        else
            value = T(byte);
    } else {
        s.number(quint8(value));
    }
}
template <class S> void fields(S& s, Is<Units> auto& value) {
    choice(s, value, Units::Inches);
}
template <class S> void fields(S& s, Is<TextAlign> auto& value) {
    choice(s, value, TextAlign::Right);
}
template <class S> void fields(S& s, Is<Author> auto& value) {
    choice(s, value, Author::Mcp);
}
template <class S> void fields(S& s, Is<Commit::Kind> auto& value) {
    choice(s, value, Commit::Kind::Redo);
}
template <class S> void fields(S& s, Is<Segment::Kind> auto& value) {
    choice(s, value, Segment::Kind::Cubic);
}

template <class S> void fields(S& s, Is<QByteArray> auto& value) {
    if constexpr (S::kReads) {
        value = s.raw(s.count()).toByteArray();
    } else {
        s.count(value.size());
        s.raw(value);
    }
}

// In UTF-16, since not everything a QString can hold can be written in UTF-8.
template <class S> void fields(S& s, Is<QString> auto& value) {
    if constexpr (S::kReads) {
        const QByteArrayView bytes = s.raw(s.count());
        if (bytes.size() % 2 != 0)
            return s.fail();
        value = QString(bytes.size() / 2, Qt::Uninitialized);
        // An empty view may have no address, which not even a copy of nothing may be given.
        if (!bytes.isEmpty())
            qFromLittleEndian<char16_t>(bytes.data(), value.size(), value.data());
    } else {
        QByteArray bytes(value.size() * 2, Qt::Uninitialized);
        if (!bytes.isEmpty())
            qToLittleEndian<char16_t>(value.constData(), value.size(), bytes.data());
        s(std::as_const(bytes));
    }
}

template <class S, class T> void list(S& s, T& values) {
    if constexpr (S::kReads) {
        values.clear();
        const qsizetype n = s.count();
        for (qsizetype i = 0; i < n && s.isGood(); ++i) {
            typename T::value_type value{};
            s(value);
            values.push_back(std::move(value));
        }
    } else {
        s.count(qsizetype(values.size()));
        for (const auto& value : values)
            s(value);
    }
}

// ---- Shapes

template <class S> void fields(S& s, Is<Vec2> auto& v) {
    auto& [x, y] = v;
    s(x, y);
}
template <class S> void fields(S& s, Is<Transform> auto& t) {
    auto& [a, b, c, d, e, f] = t;
    s(a, b, c, d, e, f);
}

void fields(Out& s, const Contour& contour) {
    s(contour.closed(), contour.start());
    s.count(qsizetype(contour.segments().size()));
    for (const Segment& segment : contour.segments()) {
        s(segment.kind());
        if (segment.kind() == Segment::Kind::Arc)
            s(segment.bulge());
        if (segment.kind() == Segment::Kind::Cubic)
            s(segment.control1(), segment.control2());
        s(segment.end());
    }
}

void contours(Out& s, const std::vector<Contour>& all) {
    list(s, all);
}
// Nothing if it failed.
std::optional<Contour> contour(In& s) {
    bool closed = false;
    Vec2 at;
    s(closed, at);
    std::vector<Segment> segments;
    const qsizetype size = s.count();
    for (qsizetype i = 0; i < size && s.isGood(); ++i) {
        auto kind = Segment::Kind::Line;
        double bulge = 0.0;
        Vec2 control1, control2, end;
        s(kind);
        if (kind == Segment::Kind::Arc)
            s(bulge);
        if (kind == Segment::Kind::Cubic)
            s(control1, control2);
        s(end);
        segments.push_back(kind == Segment::Kind::Arc ? Segment::arc(at, end, bulge)
                           : kind == Segment::Kind::Cubic
                               ? Segment::cubic(at, control1, control2, end)
                               : Segment::line(at, end));
        // Makes a line of an arc that is too flat, which was none before.
        if (segments.back().kind() != kind)
            s.fail();
        at = end;
    }
    auto made = Contour::fromSegments(std::move(segments), closed);
    if (!made)
        s.fail();
    return s.isGood() ? made : std::nullopt;
}
void contours(In& s, std::vector<Contour>& all) {
    all.clear();
    const qsizetype n = s.count();
    for (qsizetype i = 0; i < n && s.isGood(); ++i)
        if (auto made = contour(s))
            all.push_back(std::move(*made));
}

template <class S> void fields(S& s, Is<Attribute> auto& attribute) {
    auto& [namespaceUri, name, value, prefix] = attribute;
    s(namespaceUri, name, value, prefix);
}
template <class S> void fields(S& s, Is<Attributes> auto& attributes) {
    list(s, attributes);
}
template <class S> void fields(S& s, Is<Member> auto& member) {
    auto& [name, json] = member;
    s(name, json);
}
template <class S> void fields(S& s, Is<Members> auto& members) {
    list(s, members);
}

template <class S> void fields(S&, Is<std::monostate> auto&) {}
template <class S> void fields(S& s, Is<RectangleShape> auto& shape) {
    auto& [x, y, width, height, radius] = shape;
    s(x, y, width, height, radius);
}
template <class S> void fields(S& s, Is<EllipseShape> auto& shape) {
    auto& [cx, cy, rx, ry] = shape;
    s(cx, cy, rx, ry);
}
template <class S> void fields(S& s, Is<PolygonShape> auto& shape) {
    auto& [cx, cy, radius, vertices, angle] = shape;
    s(cx, cy, radius, vertices, angle);
}
template <class S> void fields(S& s, Is<StarShape> auto& shape) {
    auto& [cx, cy, outer, inner, tips, angle] = shape;
    s(cx, cy, outer, inner, tips, angle);
}
template <class S> void fields(S& s, Is<TextShape> auto& shape) {
    auto& [text, family, style, weight, italic, em, align, letterSpacing, lineSpacing, x, y] =
        shape;
    s(text, family, style, weight, italic, em, align, letterSpacing, lineSpacing, x, y);
}
template <class S> void fields(S& s, Is<CurveSide> auto& value) {
    choice(s, value, CurveSide::Right);
}
// Reading, the curve is there already: without one there is no such shape.
template <class S> void fields(S& s, Is<CurveTextShape> auto& shape) {
    auto& [curve, text, family, style, weight, italic, em, align, letterSpacing, offset, side,
           distance, unknownCurve] = shape;
    if constexpr (!S::kReads)
        s(curve);
    s(text, family, style, weight, italic, em, align, letterSpacing, offset, side, distance,
      unknownCurve);
}
template <class S> void fields(S& s, Is<UnknownShape> auto& shape) {
    auto& [kind, params, hasMatrix] = shape;
    s(kind, params, hasMatrix);
}

template <std::size_t I = 0> void liveOf(In& s, std::size_t index, Live& live) {
    if constexpr (I < std::variant_size_v<Live>) {
        if (index != I) {
            liveOf<I + 1>(s, index, live);
        } else if constexpr (std::is_same_v<std::variant_alternative_t<I, Live>, CurveTextShape>) {
            if (auto curve = contour(s))
                s(live.emplace<I>(CurveTextShape{std::move(*curve)}));
        } else {
            s(live.emplace<I>());
        }
    } else {
        s.fail();
    }
}
void fields(In& s, Live& live) {
    liveOf(s, s.number<quint8>(), live);
}
void fields(Out& s, const Live& live) {
    s.number(quint8(live.index()));
    std::visit([&](const auto& shape) { s(shape); }, live);
}

template <class S> void fields(S& s, Is<Path> auto& path) {
    auto& [outline, live, matrix, unknownParams] = path;
    contours(s, outline);
    s(live, matrix, unknownParams);
}

// ---- Containers

// With idsOnly, an item is only its id inside of another one.
template <class T> void inside(Out& s, const std::vector<std::shared_ptr<const T>>& items) {
    s.count(qsizetype(items.size()));
    for (const auto& item : items) {
        if (s.idsOnly)
            s(item->id);
        else
            s(*item);
    }
}
template <class T> void inside(In& s, std::vector<std::shared_ptr<const T>>& items) {
    items.clear();
    const qsizetype n = s.count();
    for (qsizetype i = 0; i < n && s.isGood(); ++i) {
        auto item = std::make_shared<T>();
        if (s.idsOnly)
            s(item->id);
        else
            s(*item);
        items.push_back(std::move(item));
    }
}

void fields(Out& s, const Object& object) {
    const auto& [id, content, unknown] = object;
    s(id, unknown, std::holds_alternative<Group>(content));
    if (const auto* group = std::get_if<Group>(&content))
        inside(s, group->children);
    else
        s(std::get<Path>(content));
}
void fields(In& s, Object& object) {
    auto& [id, content, unknown] = object;
    bool isGroup = false;
    s(id, unknown, isGroup);
    if (!isGroup)
        return s(content.emplace<Path>());
    if (++s.depth > kDeepestGroup)
        return s.fail();
    inside(s, content.emplace<Group>().children);
    --s.depth;
}

template <class S> void fields(S& s, Is<Colour> auto& colour) {
    auto& [red, green, blue] = colour;
    s(red, green, blue);
}
template <class S> void fields(S& s, Is<Size> auto& size) {
    auto& [width, height] = size;
    s(width, height);
}
template <class S> void fields(S& s, Is<NextIds> auto& next) {
    auto& [sheet, layer, object] = next;
    s(sheet, layer, object);
}

template <class S> void fields(S& s, Is<Layer> auto& layer) {
    auto& [id, name, colour, visible, locked, objects, unknown, unknownAttributes] = layer;
    s(id, name, colour, visible, locked, unknown, unknownAttributes);
    inside(s, objects);
}
template <class S> void fields(S& s, Is<Sheet> auto& sheet) {
    auto& [id, name, size, activeLayer, layers, unknown, rootAttributes, wrapperAttributes] = sheet;
    s(id, name, size, activeLayer, unknown, rootAttributes, wrapperAttributes);
    inside(s, layers);
}

void fields(Out& s, const std::map<QString, QByteArray>& entries) {
    s.count(qsizetype(entries.size()));
    for (const auto& [name, bytes] : entries)
        s(name, bytes);
}
void fields(In& s, std::map<QString, QByteArray>& entries) {
    entries.clear();
    const qsizetype n = s.count();
    for (qsizetype i = 0; i < n && s.isGood(); ++i) {
        QString name;
        QByteArray bytes;
        s(name, bytes);
        if (!entries.emplace(std::move(name), std::move(bytes)).second)
            s.fail();
    }
}

template <class S> void fields(S& s, Is<Project> auto& project) {
    auto& [name, units, defaultSize, sheets, next, minorVersion, unknown, unknownNext,
           unknownManifest, extensions] = project;
    s(name, units, defaultSize, next, minorVersion, unknown, unknownNext, unknownManifest,
      extensions);
    inside(s, sheets);
}

// ---- Changes

template <class T> void items(Out& s, const std::vector<std::shared_ptr<const T>>& all) {
    s.count(qsizetype(all.size()));
    for (const auto& item : all)
        s(*item);
}
template <class T> void items(In& s, std::vector<std::shared_ptr<const T>>& all) {
    all.clear();
    const qsizetype n = s.count();
    for (qsizetype i = 0; i < n && s.isGood(); ++i) {
        auto item = std::make_shared<T>();
        s(*item);
        all.push_back(std::move(item));
    }
}

void maybe(Out& s, const ProjectPtr& project) {
    s(project != nullptr);
    if (project)
        s(*project);
}
void maybe(In& s, ProjectPtr& project) {
    bool isThere = false;
    s(isThere);
    if (!isThere)
        return;
    auto found = std::make_shared<Project>();
    s(*found);
    project = std::move(found);
}

template <class S> void fields(S& s, Is<Delta> auto& delta) {
    auto& [project, sheets, layers, objects, created, deleted, next] = delta;
    s.idsOnly = true;
    maybe(s, project);
    items(s, sheets);
    items(s, layers);
    items(s, objects);
    list(s, created);
    list(s, deleted);
    s(next);
    s.idsOnly = false;
}
template <class S> void fields(S& s, Is<StepInfo> auto& step) {
    auto& [command, author] = step;
    s(command, author);
}
template <class S> void fields(S& s, Is<Commit> auto& commit) {
    auto& [kind, step, delta, revision, next] = commit;
    s(kind, step, delta, revision, next);
}

template <class T> QByteArray bytesOf(const T& value) {
    Out out;
    out(value);
    return out.take();
}
template <class T> std::optional<T> valueFrom(QByteArrayView bytes) {
    In in(bytes);
    T value{};
    in(value);
    return in.isDone() ? std::optional(std::move(value)) : std::nullopt;
}

} // namespace

QByteArray projectBytes(const Project& project) {
    return bytesOf(project);
}
std::optional<Project> projectFrom(QByteArrayView bytes) {
    return valueFrom<Project>(bytes);
}

QByteArray commitBytes(const Commit& commit) {
    return bytesOf(commit);
}
std::optional<Commit> commitFrom(QByteArrayView bytes) {
    return valueFrom<Commit>(bytes);
}

} // namespace hobel::io
