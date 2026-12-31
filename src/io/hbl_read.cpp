// SPDX-License-Identifier: EUPL-1.2
#include "io/hbl_read.h"

#include "geom/compare.h"
#include "geom/contour.h"
#include "geom/number.h"
#include "geom/tolerance.h"
#include "io/hbl_format.h"
#include "io/json.h"
#include "io/xml.h"

#include <QHash>
#include <QSet>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <string_view>
#include <utility>

namespace hobel::io {

namespace {

constexpr qsizetype kLongestNumber = 64;
constexpr quint32 kWidestPreview = 2048; // and highest, in pixels

using geom::Vec2;

FileError failure(const char* code, QString message, QString entry) {
    return {QString::fromLatin1(code), std::move(message), std::move(entry)};
}

std::optional<double> numberIn(QByteArrayView text) {
    return geom::parseNumber(std::string_view(text.data(), std::size_t(text.size())));
}

bool isWhite(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

// Words separated by white space.
class Words {
public:
    explicit Words(QByteArrayView text) : m_rest(text) {}

    // Empty at the end.
    QByteArrayView next() {
        qsizetype begin = 0;
        while (begin < m_rest.size() && isWhite(m_rest[begin]))
            ++begin;
        qsizetype end = begin;
        while (end < m_rest.size() && !isWhite(m_rest[end]))
            ++end;
        const QByteArrayView word = m_rest.sliced(begin, end - begin);
        m_rest = m_rest.sliced(end);
        return word;
    }

private:
    QByteArrayView m_rest;
};

// ---- JSON

// The members of a JSON object, each asked for once by its name. The first one that is
// missing or wrong becomes the error, and what is read after it means nothing.
class Members {
public:
    // `error` may already hold one, which then stays.
    Members(const JsonValue& object, QString entry, std::optional<FileError>& error)
        : m_entry(std::move(entry)), m_error(error) {
        if (object.kind() != JsonValue::Kind::Object)
            fail(object, QStringLiteral("Here should be an object."));
        for (auto& [name, value] : object.members()) {
            m_index.insert(name, m_members.size());
            m_members.push_back({name, value, false});
        }
        m_whole = object;
    }
    // The sheet or layer that errors name from now on.
    void of(const doc::Id& id) { m_object = id; }

    // Null if there is no such member. Does not count as asked for.
    const JsonValue* find(QStringView name) const {
        const auto index = m_index.constFind(name.toString());
        return index == m_index.cend() ? nullptr : &m_members[*index].value;
    }

    QString string(const char* name) {
        return read<QString>(name, "a string", [](const JsonValue& v) { return v.string(); });
    }
    // For what a person called something.
    QString title(const char* name) {
        return read<QString>(name, "a string without NUL characters", [](const JsonValue& v) {
            auto text = v.string();
            return text && text->contains(QChar(u'\0')) ? std::nullopt : text;
        });
    }
    bool boolean(const char* name) {
        return read<bool>(name, "true or false", [](const JsonValue& v) { return v.boolean(); });
    }
    double number(const char* name) {
        return read<double>(name, "a number in the range of binary64",
                            [](const JsonValue& v) { return v.number(); });
    }
    qint64 integer(const char* name, qint64 from, qint64 to) {
        return read<qint64>(name, "a whole number in the allowed range", [=](const JsonValue& v) {
            const auto number = v.integer();
            return number && *number >= from && *number <= to ? number : std::nullopt;
        });
    }
    std::vector<JsonValue> array(const char* name) {
        return read<std::vector<JsonValue>>(
            name, "a list", [](const JsonValue& v) -> std::optional<std::vector<JsonValue>> {
                if (v.kind() != JsonValue::Kind::Array)
                    return std::nullopt;
                return v.items();
            });
    }
    JsonValue object(const char* name) {
        return read<JsonValue>(name, "an object", [](const JsonValue& v) {
            return v.kind() == JsonValue::Kind::Object ? std::optional(v) : std::nullopt;
        });
    }
    doc::Size size(const char* name) {
        return read<doc::Size>(
            name, "a width and a height above 0 and at most 1000000",
            [](const JsonValue& v) -> std::optional<doc::Size> {
                const auto sides = v.items();
                if (sides.size() != 2)
                    return std::nullopt;
                doc::Size size{sides[0].number().value_or(0.0), sides[1].number().value_or(0.0)};
                const auto fits = [](double side) {
                    return side > 0.0 && side <= doc::kLargestDimension;
                };
                return fits(size.width) && fits(size.height) ? std::optional(size) : std::nullopt;
            });
    }

    // What nobody asked for, in the order of their UTF-8 bytes.
    doc::Members rest() const {
        doc::Members unknown;
        for (const Item& item : m_members)
            if (!item.known)
                unknown.push_back({item.name, item.value.text().toByteArray()});
        std::ranges::sort(unknown, [](const doc::Member& a, const doc::Member& b) {
            return utf8Less(a.name, b.name);
        });
        return unknown;
    }
    // All of them, in the order of the file.
    doc::Members all() const {
        doc::Members members;
        members.reserve(m_members.size());
        for (const Item& item : m_members)
            members.push_back({item.name, item.value.text().toByteArray()});
        return members;
    }

    void fail(const JsonValue& at, const QString& problem) {
        if (m_error)
            return;
        m_error = invalidProject(problem, m_entry, m_object);
        m_error->offset = at.offset();
    }

private:
    struct Item {
        QString name;
        JsonValue value;
        bool known = false;
    };

    template <typename T, typename Get> T read(const char* name, const char* what, Get get) {
        const auto index = m_index.constFind(QLatin1String(name));
        if (index == m_index.cend()) {
            fail(m_whole, QStringLiteral("The member \"%1\" is missing.").arg(QLatin1String(name)));
            return T();
        }
        Item& item = m_members[*index];
        item.known = true;
        std::optional<T> value = get(item.value);
        if (!value) {
            fail(item.value, QStringLiteral("The member \"%1\" is not %2.")
                                 .arg(QLatin1String(name), QLatin1String(what)));
            return T();
        }
        return *std::move(value);
    }

    std::vector<Item> m_members;
    QHash<QString, std::size_t> m_index;
    JsonValue m_whole;
    QString m_entry;
    QString m_object;
    std::optional<FileError>& m_error;
};

// ---- Paths

// The d attribute of a path, with its bulges.
class Outline {
public:
    enum class Outcome {
        Good,
        NoBulges, // the bulges are missing or do not fit. To be read again without them
        Wrong,
    };

    const char* code = nullptr; // for Wrong
    QString problem;
    qint64 longest = 0; // bytes of the number that is too long, if that is the problem
    std::vector<geom::Contour> contours;
    qint64 segments = 0;
    bool flattened = false; // an arc was too flat to be one

    // `bulges` is null to take the arcs from their radii and flags alone. Stops once there
    // are more than `most` segments.
    Outcome read(QByteArrayView d, const std::vector<double>* bulges, qint64 most) {
        contours.clear();
        segments = 0;
        flattened = false;
        m_words = Words(d);
        m_pieces.clear();
        m_started = false;
        std::size_t arcs = 0;
        for (QByteArrayView word = m_words.next(); !word.isEmpty(); word = m_words.next()) {
            const char command = word.size() == 1 ? word[0] : '\0';
            if (command == 'M') {
                if (!finish(false) || !point(m_first))
                    return Outcome::Wrong;
                m_last = m_first;
                m_started = true;
                continue;
            }
            if (command != 'L' && command != 'C' && command != 'A' && command != 'Z')
                return wrong("unsupported", "it has a command other than M, L, C, A and Z");
            if (!m_started)
                return wrong("invalid_project", "a contour does not start with M");
            if (command == 'Z') {
                if (m_pieces.empty())
                    return wrong("invalid_project", "a contour has only one point");
                if (m_last != m_first)
                    add(geom::Segment::line(m_last, m_first));
                if (!finish(true))
                    return Outcome::Wrong;
            } else if (command == 'A') {
                const double* bulge = bulges && arcs < bulges->size() ? &(*bulges)[arcs] : nullptr;
                if (bulges && !bulge)
                    return Outcome::NoBulges;
                ++arcs;
                if (const Outcome outcome = arc(bulge); outcome != Outcome::Good)
                    return outcome;
            } else {
                Vec2 control1;
                Vec2 control2;
                Vec2 end;
                if ((command == 'C' && (!point(control1) || !point(control2))) || !point(end))
                    return Outcome::Wrong;
                add(command == 'C' ? geom::Segment::cubic(m_last, control1, control2, end)
                                   : geom::Segment::line(m_last, end));
            }
            if (segments > most)
                return Outcome::Good; // the caller refuses it
        }
        if (!finish(false))
            return Outcome::Wrong;
        if (contours.empty())
            return wrong("invalid_project", "it is empty");
        return bulges && arcs != bulges->size() ? Outcome::NoBulges : Outcome::Good;
    }

private:
    Outcome wrong(const char* newCode, const char* what) {
        code = newCode;
        problem = QStringLiteral("The outline cannot be read: %1.").arg(QLatin1String(what));
        return Outcome::Wrong;
    }

    void add(const geom::Segment& segment) {
        m_pieces.push_back(segment);
        m_last = segment.end();
        ++segments;
    }

    // Ends the contour that was begun, if there is one.
    bool finish(bool closed) {
        if (!m_started)
            return true;
        m_started = false;
        if (m_pieces.empty()) {
            wrong("invalid_project", "a contour has only one point");
            return false;
        }
        auto contour = geom::Contour::fromSegments(std::move(m_pieces), closed);
        m_pieces = {};
        if (!contour) {
            wrong("invalid_project", "a contour has a point that is not a number");
            return false;
        }
        contours.push_back(*std::move(contour));
        return true;
    }

    bool number(double& value) {
        const QByteArrayView word = m_words.next();
        if (word.size() > kLongestNumber) {
            longest = word.size();
            wrong("limit", "it has a number that is too long");
            return false;
        }
        const auto parsed = numberIn(word);
        if (!parsed) {
            wrong("invalid_project", word.isEmpty()
                                         ? "it ends in the middle of a command"
                                         : "it has something else where a number belongs");
            return false;
        }
        value = *parsed;
        return true;
    }
    bool point(Vec2& p) {
        if (!number(p.x) || !number(p.y))
            return false;
        if (isInside(p))
            return true;
        wrong("invalid_project", "a coordinate is more than 1000000000 mm from the origin");
        return false;
    }
    static bool isInside(Vec2 p) {
        return std::abs(p.x) <= doc::kLargestCoordinate && std::abs(p.y) <= doc::kLargestCoordinate;
    }
    bool flag(bool& value) {
        const QByteArrayView word = m_words.next();
        value = word == "1";
        if (value || word == "0")
            return true;
        wrong("invalid_project", "a flag of an arc is not 0 or 1");
        return false;
    }

    Outcome arc(const double* bulge) {
        double rx = 0.0;
        double ry = 0.0;
        double rotation = 0.0;
        bool large = false;
        bool positive = false;
        Vec2 end;
        if (!number(rx) || !number(ry) || !number(rotation) || !flag(large) || !flag(positive) ||
            !point(end))
            return Outcome::Wrong;
        if (!geom::isExactly(rx, ry))
            return wrong("unsupported", "an arc is not circular");
        if (!geom::isExactly(rotation, 0.0))
            return wrong("unsupported", "an arc is rotated");
        if (!(rx > 0.0))
            return wrong("invalid_project", "the radius of an arc is not above 0");
        if (bulge) {
            const StoredArc stored = storedArc(m_last, end, *bulge);
            if (!geom::isExactly(stored.radius, rx) || !(stored.chord > 0.0) || large ||
                positive != (*bulge > 0.0))
                return Outcome::NoBulges;
            addArc(end, *bulge);
            return Outcome::Good;
        }

        const double half = 0.5 * storedArc(m_last, end, 1.0).chord;
        if (!(half > 0.0))
            return wrong("invalid_project", "an arc ends where it starts");
        // SVG makes radii larger that are too small for the ends.
        const double radius = std::max(rx, half);
        const double minor = half / (radius + std::sqrt((radius - half) * (radius + half)));
        const double size = large ? 1.0 / minor : minor;
        const double signedSize = positive ? size : -size;
        if (size <= 1.0) {
            addArc(end, signedSize);
            return Outcome::Good;
        }
        const geom::Segment whole = geom::Segment::arc(m_last, end, signedSize);
        if (!std::isfinite(size) || whole.kind() != geom::Segment::Kind::Arc)
            return wrong("invalid_project", "an arc is too large for its ends");
        const auto [before, after] = whole.split(0.5);
        if (!isInside(before.end()))
            return wrong("invalid_project", "an arc is too large for its ends");
        add(before);
        add(after);
        return Outcome::Good;
    }
    void addArc(Vec2 end, double bulge) {
        const bool flat =
            geom::isExactlyLess(storedArc(m_last, end, bulge).rise, geom::tol::kFlatArc);
        add(flat ? geom::Segment::line(m_last, end) : geom::Segment::arc(m_last, end, bulge));
        flattened = flattened || m_pieces.back().kind() != geom::Segment::Kind::Arc;
    }

    Words m_words{{}};
    Vec2 m_first;
    Vec2 m_last;
    std::vector<geom::Segment> m_pieces;
    bool m_started = false;
};

// Nothing if they cannot be the bulges of any path.
std::optional<std::vector<double>> readBulges(QByteArrayView text) {
    std::vector<double> bulges;
    Words words(text);
    for (QByteArrayView word = words.next(); !word.isEmpty(); word = words.next()) {
        const auto bulge = word.size() <= kLongestNumber ? numberIn(word) : std::nullopt;
        if (!bulge || geom::isExactly(*bulge, 0.0) || std::abs(*bulge) > 1.0)
            return std::nullopt;
        bulges.push_back(*bulge);
    }
    return bulges;
}

// ---- Parameters

// The matrix of a live shape, if it is a valid one.
std::optional<geom::Transform> readMatrix(const JsonValue* value) {
    if (!value)
        return std::nullopt;
    const std::vector<JsonValue> items = value->items();
    if (items.size() != 6)
        return std::nullopt;
    std::array<double, 6> m{};
    for (std::size_t i = 0; i < 6; ++i) {
        const auto number = items[i].number();
        if (!number)
            return std::nullopt;
        m[i] = *number;
    }
    const geom::Transform matrix{m[0], m[1], m[2], m[3], m[4], m[5]};
    return isInvertible(matrix) ? std::optional(matrix) : std::nullopt;
}

constexpr qint64 kLargestCount = std::numeric_limits<int>::max(); // parameterProblem() is stricter

// What both kinds of text have. False if the align is none that this version knows.
template <typename Shape> bool readLettering(Members& members, Shape& shape) {
    shape.text = members.string("text");
    shape.family = members.string("family");
    shape.style = members.string("style");
    shape.weight = int(members.integer("weight", 0, kLargestCount));
    shape.italic = members.boolean("italic");
    shape.em = members.number("em");
    const auto align = doc::alignNamed(members.string("align"));
    shape.align = align.value_or(doc::TextAlign::Left);
    shape.letterSpacing = members.number("letter_spacing");
    return align.has_value();
}

// Reads the members of a kind this version knows into path.live. False if it is another kind,
// or "curvetext", whose curve counts among the segments of the project.
bool readKnownKind(const QString& kind, Members& members, doc::Path& path, bool& newerValue) {
    if (kind == u"rectangle") {
        doc::RectangleShape shape;
        shape.x = members.number("x");
        shape.y = members.number("y");
        shape.width = members.number("width");
        shape.height = members.number("height");
        shape.radius = members.number("radius");
        path.live = shape;
    } else if (kind == u"ellipse") {
        doc::EllipseShape shape;
        shape.cx = members.number("cx");
        shape.cy = members.number("cy");
        shape.rx = members.number("rx");
        shape.ry = members.number("ry");
        path.live = shape;
    } else if (kind == u"polygon") {
        doc::PolygonShape shape;
        shape.cx = members.number("cx");
        shape.cy = members.number("cy");
        shape.radius = members.number("radius");
        shape.vertices = int(members.integer("vertices", 0, kLargestCount));
        shape.angle = members.number("angle");
        path.live = shape;
    } else if (kind == u"star") {
        doc::StarShape shape;
        shape.cx = members.number("cx");
        shape.cy = members.number("cy");
        shape.outer = members.number("outer");
        shape.inner = members.number("inner");
        shape.tips = int(members.integer("tips", 0, kLargestCount));
        shape.angle = members.number("angle");
        path.live = shape;
    } else if (kind == u"text") {
        doc::TextShape shape;
        newerValue = !readLettering(members, shape);
        shape.lineSpacing = members.number("line_spacing");
        shape.x = members.number("x");
        shape.y = members.number("y");
        path.live = shape;
    } else {
        return false;
    }
    return true;
}

// ---- The project

struct Ids {
    QSet<doc::Id> used;
    doc::NextIds next;

    // What is wrong with a new id of that kind, or nothing.
    std::optional<QString> take(const doc::Id& id, doc::IdKind kind) {
        const char* const what = kind == doc::IdKind::Sheet   ? "a sheet"
                                 : kind == doc::IdKind::Layer ? "a layer"
                                                              : "an object";
        const auto number = doc::idNumber(id);
        if (!number || doc::kindOf(id) != kind)
            return QStringLiteral("\"%1\" is not the id of %2.").arg(id, QLatin1String(what));
        const std::int64_t free = kind == doc::IdKind::Sheet   ? next.sheet
                                  : kind == doc::IdKind::Layer ? next.layer
                                                               : next.object;
        if (*number >= free)
            return QStringLiteral("The id %1 is not below the next free number %2.")
                .arg(id, QString::number(free));
        if (used.contains(id))
            return QStringLiteral("The id %1 is there twice.").arg(id);
        used.insert(id);
        return std::nullopt;
    }
};

struct Totals {
    qint64 layers = 0;
    qint64 objects = 0;
    qint64 segments = 0;
};

// Reads vectors.svg into a sheet that has everything from sheet.json.
class VectorsReader {
public:
    std::optional<FileError> error;
    std::vector<HblNote> notes;
    bool repaired = false;
    // As in SheetSvg.
    QSet<doc::Id> unchanged;
    QSet<doc::Id> changed;
    bool isClip = false; // in the form for the clipboard, see kClipScale

    VectorsReader(QByteArrayView text, const doc::Sheet& sheet, Ids& ids, Totals& totals)
        : m_xml(text), m_sheet(sheet), m_entry(vectorsEntry(sheet.id)), m_ids(ids),
          m_totals(totals) {}

    // Gives nothing after an error.
    std::optional<doc::Sheet> read() {
        doc::Sheet sheet = m_sheet;
        std::vector<doc::Layer> layers;
        for (const doc::LayerPtr& layer : sheet.layers)
            layers.push_back(*layer);
        if (!root(sheet, layers) || (m_xml.next() != Token::Finished && !failXml()))
            return std::nullopt;
        // Nothing else says what is meant here, so it counts what other programs show.
        if (m_page && isClip) {
            unsupported(QStringLiteral("The page or a layer was changed."));
            return std::nullopt;
        }
        for (std::size_t i = 0; i < layers.size(); ++i)
            sheet.layers[i] = std::make_shared<const doc::Layer>(std::move(layers[i]));

        const auto note = [this](const char* code, const char* message,
                                 std::vector<doc::Id> objects, bool repair) {
            notes.push_back({QString::fromLatin1(code), QString::fromLatin1(message), m_entry,
                             std::move(objects), repair});
            repaired = repaired || repair;
        };
        if (m_page)
            note(
                "repaired_page",
                "The size, a colour, the visibility or the order of the layers was not the same in "
                "the SVG part of the sheet as in its data. The data counts.",
                {}, true);
        if (!m_arcs.empty())
            note("repaired_arcs",
                 "The exact arcs of some objects were missing or changed by another program. They "
                 "were made again from their radii.",
                 std::move(m_arcs), true);
        if (!m_unknown.empty())
            note("unknown_kind",
                 "A newer version made some objects. They keep their outline, but their parameters "
                 "cannot be edited in this version.",
                 std::move(m_unknown), false);
        if (m_xml.hadComments())
            note("comments",
                 "The SVG part of the sheet has comments. An edit of the sheet loses them.", {},
                 false);
        return sheet;
    }

    // One path without the SVG around it.
    PathRead read(const PathAttributes& attributes) {
        const auto given = [](const std::optional<QByteArray>& value) {
            return value ? std::optional(Value{*value, 0, value->size()}) : std::nullopt;
        };
        PathRead result;
        if (!path(result.path, {},
                  {Value{attributes.d, 0, attributes.d.size()}, given(attributes.bulges),
                   given(attributes.kind), given(attributes.params), given(attributes.check)}))
            result.error = std::move(error);
        if (attributes.check)
            result.isUnchanged = !unchanged.isEmpty();
        result.repairedArcs = !m_arcs.empty();
        return result;
    }

private:
    using Token = XmlReader::Token;

    // Of an attribute.
    struct Value {
        QByteArrayView text;
        qint64 offset = 0;
        qint64 size = 0; // as written
    };
    struct Values {
        std::optional<Value> d;
        std::optional<Value> bulges;
        std::optional<Value> kind;
        std::optional<Value> params;
        std::optional<Value> check;
    };

    // All give false, so that they can end a function.
    bool fail(const char* code, const QString& problem, const doc::Id& object, qint64 offset) {
        if (!error) {
            error = failure(code, problem, m_entry);
            error->object = object;
            error->offset = offset;
        }
        return false;
    }
    bool wrong(const QString& problem, const doc::Id& object = {}) {
        return fail("invalid_project", problem, object, m_xml.offset());
    }
    bool unsupported(const QString& problem, const doc::Id& object = {}) {
        return fail("unsupported", problem, object, m_xml.offset());
    }
    bool failXml() {
        if (!error) {
            error = m_xml.error();
            error->entry = m_entry;
        }
        return false;
    }
    bool tooMany(const char* what, qint64 measured, qint64 allowed, const doc::Id& object) {
        if (!error) {
            error = overLimit(what, measured, allowed, m_entry, object);
            error->offset = m_xml.offset();
        }
        return false;
    }

    bool isSvg(const char* name) const {
        return m_xml.namespaceUri() == QLatin1String(kSvgNamespace) &&
               m_xml.name() == QByteArrayView(name);
    }
    bool isStrange() {
        return unsupported(QStringLiteral("The element \"%1\" is not allowed here.")
                               .arg(QString::fromUtf8(m_xml.name())));
    }

    // An attribute that this version knows, or null.
    const XmlAttribute* find(const char* name, const char* uri = "") {
        for (const XmlAttribute& attribute : m_xml.attributes())
            if (attribute.name == QByteArrayView(name) &&
                attribute.namespaceUri == QLatin1String(uri))
                return &attribute;
        return nullptr;
    }
    std::optional<Value> value(const char* name, const char* uri = kHobelNamespace) {
        const XmlAttribute* attribute = find(name, uri);
        return attribute
                   ? std::optional(Value{attribute->value, attribute->offset, attribute->size})
                   : std::nullopt;
    }
    bool has(const char* name, QByteArrayView value) {
        const XmlAttribute* attribute = find(name);
        return attribute && attribute->value == value;
    }

    // The other attributes, as the document keeps them. A declaration comes back with an
    // attribute that has the prefix. Values can hold prefixes too, and only here is it known
    // what those mean, so the element keeps their declarations as its own.
    bool unknown(SvgElement element, doc::Attributes& kept, const doc::Id& id = {}) {
        std::map<QString, QString> declared; // URI by prefix
        doc::Attributes others;
        QSet<QString> used; // the prefixes of the others
        for (const XmlAttribute& attribute : m_xml.attributes()) {
            const QString name = QString::fromUtf8(attribute.name);
            if (attribute.namespaceUri == QLatin1String(doc::kXmlnsNamespace)) {
                if (attribute.prefix.isEmpty()) {
                    if (attribute.value != kSvgNamespace)
                        return unsupported(
                            QStringLiteral("Names without a prefix must belong to SVG."), id);
                    continue;
                }
                if (name == u"h" && attribute.value != kHobelNamespace)
                    return unsupported(QStringLiteral("The prefix \"h\" must belong to HobelCAM."),
                                       id);
                if (name != u"xml")
                    declared.emplace(name, QString::fromUtf8(attribute.value));
                continue;
            }
            if (isKnownAttribute(element, attribute.namespaceUri, name))
                continue;
            if (attribute.namespaceUri.isEmpty() && name == u"transform")
                return unsupported(QStringLiteral("An element has a transform."), id);
            // Only of another program, which shows the drawing by it.
            if (isClip && attribute.namespaceUri.isEmpty() &&
                (name == u"style" || name == u"display" || name == u"visibility"))
                return unsupported(QStringLiteral("An element looks another way."), id);
            others.push_back({attribute.namespaceUri, name, QString::fromUtf8(attribute.value),
                              QString::fromUtf8(attribute.prefix)});
            used.insert(others.back().prefix);
        }
        for (const doc::Attribute& attribute : others)
            eachPossiblePrefix(attribute.value, [&](QStringView prefix) {
                if (const QString* uri = m_xml.uriOf(prefix.toUtf8()))
                    declared.emplace(prefix.toString(), *uri);
            });
        for (const auto& [prefix, uri] : declared)
            if (prefix != u"h" && !used.contains(prefix)) // every sheet declares "h"
                kept.push_back({QLatin1String(doc::kXmlnsNamespace), prefix, uri, {}});
        kept.insert(kept.end(), others.begin(), others.end());
        return true;
    }

    // ---- Elements. Each function starts after the start of the element and ends after its
    // end.

    bool root(doc::Sheet& sheet, std::vector<doc::Layer>& layers) {
        if (m_xml.next() != Token::Start)
            return failXml();
        if (!isSvg("svg"))
            return isStrange();
        if (!unknown(SvgElement::Root, sheet.rootAttributes))
            return false;
        const auto length = [this](const char* name, double expected) {
            const XmlAttribute* attribute = find(name);
            return attribute && attribute->value.endsWith("mm") &&
                   numberIn(QByteArrayView(attribute->value).chopped(2)) == expected;
        };
        // With the scale of the clipboard it would mean another size.
        if (isClip && find("viewBox"))
            return isStrange();
        const auto viewBox = [&] {
            if (isClip)
                return true;
            const XmlAttribute* attribute = find("viewBox");
            Words words(attribute ? QByteArrayView(attribute->value) : QByteArrayView());
            for (const double expected : {0.0, 0.0, sheet.size.width, sheet.size.height})
                if (numberIn(words.next()) != expected)
                    return false;
            return words.next().isEmpty();
        };
        if (!length("width", sheet.size.width) || !length("height", sheet.size.height) ||
            !viewBox())
            m_page = true;

        bool wrapped = false;
        for (Token token = m_xml.next(); token != Token::End; token = m_xml.next()) {
            if (token != Token::Start)
                return failXml();
            if (wrapped || !isSvg("g"))
                return isStrange();
            wrapped = true;
            if (!wrapper(sheet, layers))
                return false;
        }
        return wrapped || wrong(QStringLiteral("The group around the layers is missing."));
    }

    // "translate(0 H) scale(1 -1)", on the clipboard behind "scale(kClipScale)". The coordinates
    // are those before it, so its H need not be right, but any other transform would give them
    // another meaning.
    bool flip(double height) {
        const XmlAttribute* attribute = find("transform");
        if (!attribute)
            return false;
        QByteArray text = attribute->value;
        for (const char c : {'(', ')', ','})
            text.replace(c, ' ');
        Words words(text);
        if (isClip && (words.next() != "scale" || words.next() != kClipScale))
            return false;
        if (words.next() != "translate" || numberIn(words.next()) != 0.0)
            return false;
        const auto stored = numberIn(words.next());
        if (!stored || words.next() != "scale" || numberIn(words.next()) != 1.0 ||
            numberIn(words.next()) != -1.0 || !words.next().isEmpty())
            return false;
        m_page = m_page || !geom::isExactly(*stored, height);
        return true;
    }

    bool wrapper(doc::Sheet& sheet, std::vector<doc::Layer>& layers) {
        if (!flip(sheet.size.height))
            return unsupported(
                QStringLiteral("The transform of the group around the layers is not the one that "
                               "turns the y axis up."));
        if (!unknown(SvgElement::Wrapper, sheet.wrapperAttributes))
            return false;
        const XmlAttribute* stroke = find("stroke-width");
        if (!has("fill", "none") || !stroke || numberIn(stroke->value) != 0.1)
            m_page = true;

        QHash<doc::Id, std::size_t> places;
        for (std::size_t i = 0; i < layers.size(); ++i)
            places.insert(layers[i].id, i);
        std::size_t count = 0;
        for (Token token = m_xml.next(); token != Token::End; token = m_xml.next()) {
            if (token != Token::Start)
                return failXml();
            if (!isSvg("g"))
                return isStrange();
            const doc::Id id = idOf();
            const auto place = places.constFind(id);
            if (place == places.cend())
                return wrong(QStringLiteral("The layer \"%1\" is there twice, or is not in the "
                                            "data of the sheet.")
                                 .arg(id));
            doc::Layer& layer = layers[*place];
            m_page = m_page || *place != count;
            ++count;
            places.erase(place);
            const XmlAttribute* display = find("display");
            if (!has("stroke", colourText(layer.colour).toUtf8()) ||
                (layer.visible ? display != nullptr : !has("display", "none")))
                m_page = true;
            if (!unknown(SvgElement::Layer, layer.unknownAttributes, id) ||
                !objects(layer.objects, 0))
                return false;
        }
        return count == layers.size() ||
               wrong(QStringLiteral("The layer %1 is missing.").arg(places.cbegin().key()),
                     places.cbegin().key());
    }

    doc::Id idOf() {
        const XmlAttribute* attribute = find("id");
        return attribute ? QString::fromUtf8(attribute->value) : QString();
    }

    // Everything in a layer, or in a group `depth` groups deep.
    bool objects(std::vector<doc::ObjectPtr>& objects, int depth) {
        for (Token token = m_xml.next(); token != Token::End; token = m_xml.next()) {
            if (token != Token::Start)
                return failXml();
            const bool group = isSvg("g");
            if (!group && !isSvg("path"))
                return isStrange();
            doc::Object object;
            object.id = idOf();
            if (++m_totals.objects > doc::kMostObjects)
                return tooMany("Objects", m_totals.objects, doc::kMostObjects, object.id);
            if (const auto problem = m_ids.take(object.id, doc::IdKind::Object))
                return wrong(*problem, object.id);
            if (!unknown(group ? SvgElement::Group : SvgElement::Path, object.unknown, object.id))
                return false;
            if (group) {
                if (depth >= doc::kDeepestGroup)
                    return tooMany("Depth of nested groups", depth + 1, doc::kDeepestGroup,
                                   object.id);
                const qint64 offset = m_xml.offset();
                doc::Group content;
                if (!this->objects(content.children, depth + 1))
                    return false;
                if (content.children.empty())
                    return fail("invalid_project", QStringLiteral("A group is empty."), object.id,
                                offset);
                object.content = std::move(content);
            } else {
                doc::Path content;
                if (!path(content, object.id,
                          {value("d", ""), value("bulges"), value("kind"), value("params"),
                           value("check")}))
                    return false;
                object.content = std::move(content);
                const Token end = m_xml.next();
                if (end == Token::Start)
                    return isStrange();
                if (end != Token::End)
                    return failXml();
            }
            objects.push_back(std::make_shared<const doc::Object>(std::move(object)));
        }
        return true;
    }

    // The contours that d and the bulges make, which count among the segments. Nothing after an
    // error. An empty text of bulges is not the same as none.
    std::optional<std::vector<geom::Contour>> outline(QByteArrayView d,
                                                      std::optional<QByteArrayView> stored,
                                                      const doc::Id& id, qint64 offset,
                                                      bool& wasRepaired) {
        std::optional<std::vector<double>> bulges;
        if (!stored)
            bulges.emplace();
        else if (bulges = readBulges(*stored); bulges && bulges->empty())
            bulges.reset(); // an outline without arcs has no such attribute

        const qint64 most = doc::kMostSegments - m_totals.segments;
        Outline outline;
        auto outcome = Outline::Outcome::NoBulges;
        if (bulges)
            outcome = outline.read(d, &*bulges, most);
        const bool ignored = outcome == Outline::Outcome::NoBulges;
        if (ignored)
            outcome = outline.read(d, nullptr, most);
        if (outcome == Outline::Outcome::Wrong && outline.longest > 0) {
            tooMany("Bytes in a number", outline.longest, kLongestNumber, id);
            return std::nullopt;
        }
        if (outcome == Outline::Outcome::Wrong) {
            fail(outline.code, outline.problem, id, offset);
            return std::nullopt;
        }
        m_totals.segments += outline.segments;
        if (m_totals.segments > doc::kMostSegments) {
            tooMany("Segments", m_totals.segments, doc::kMostSegments, id);
            return std::nullopt;
        }
        wasRepaired = ignored || outline.flattened;
        return std::move(outline.contours);
    }

    // The attributes of a path.
    bool path(doc::Path& path, const doc::Id& id, const Values& values) {
        const auto& [d, stored, kind, params, check] = values;
        if (!d)
            return wrong(QStringLiteral("The object has no outline."), id);
        bool wasRepaired = false;
        auto contours = outline(d->text, stored ? std::optional(stored->text) : std::nullopt, id,
                                d->offset, wasRepaired);
        if (!contours)
            return false;
        path.contours = std::move(*contours);
        if (wasRepaired)
            m_arcs.push_back(id);

        if (!kind && !params)
            return true;
        if (!kind || !params)
            return wrong(QStringLiteral("The object has a kind without parameters, or parameters "
                                        "without a kind."),
                         id);
        if (check) {
            const QByteArray right = pathCheck(d->text, stored ? stored->text : QByteArrayView(),
                                               kind->text, params->text);
            (check->text == right ? unchanged : changed).insert(id);
        }
        return parameters(path, QString::fromUtf8(kind->text), *params, id);
    }

    bool parameters(doc::Path& path, const QString& kind, const Value& params, const doc::Id& id) {
        if (params.size > kLargestParameters)
            return tooMany("Bytes in the parameters of an object", params.size, kLargestParameters,
                           id);
        // Offsets inside the parameters would point into the unescaped text.
        const auto refuse = [&](FileError problem) {
            if (!error) {
                error = std::move(problem);
                error->entry = m_entry;
                error->object = id;
                error->offset = params.offset;
            }
            return false;
        };
        const ParsedJson json = parseJson(params.text.toByteArray());
        if (json.error)
            return refuse(*json.error);
        std::optional<FileError> problem;
        Members members(json.root, m_entry, problem);
        const std::optional<geom::Transform> matrix = readMatrix(members.find(u"matrix"));
        path.matrix = matrix.value_or(geom::Transform{});
        bool newerValue = false;
        bool repairedCurve = false;
        const bool onCurve = kind == u"curvetext";
        const bool known = onCurve || readKnownKind(kind, members, path, newerValue);
        if (onCurve) {
            const qint64 before = m_totals.segments;
            Members curve(members.object("curve"), m_entry, problem);
            const QByteArray d = curve.string("d").toUtf8();
            std::optional<QByteArray> bulges;
            if (curve.find(u"bulges"))
                bulges = curve.string("bulges").toUtf8();
            if (problem)
                return refuse(*std::move(problem));
            auto contours =
                outline(d, bulges ? std::optional<QByteArrayView>(*bulges) : std::nullopt, id,
                        params.offset, repairedCurve);
            if (!contours)
                return false;
            if (contours->size() != 1)
                return refuse(invalidProject(
                    QStringLiteral("The curve of the text has more than one contour.")));
            doc::CurveTextShape shape{std::move(contours->front())};
            newerValue = !readLettering(members, shape);
            shape.offset = members.number("offset");
            const auto side = doc::sideNamed(members.string("side"));
            newerValue = newerValue || !side;
            shape.side = side.value_or(doc::CurveSide::Left);
            shape.distance = members.number("distance");
            shape.unknownCurve = curve.rest();
            path.live = std::move(shape);
            // Kept as text then, whose curve the writer does not count either.
            if (newerValue)
                m_totals.segments = before;
        }
        if (known) {
            members.array("matrix"); // it is known, and must be there
            if (!problem && !matrix)
                problem = invalidProject(
                    QStringLiteral("The matrix is not made of six numbers, or has no inverse."));
        }
        if (problem)
            return refuse(*std::move(problem));
        if (const auto wrong = known ? parameterProblem(path) : std::nullopt)
            return refuse(invalidProject(*wrong));

        if (!known || newerValue)
            path.live = doc::UnknownShape{kind, members.all(), matrix.has_value()};
        else
            path.unknownParams = members.rest();
        if (const auto wrong = parameterProblem(path))
            return refuse(invalidProject(*wrong));
        if (path.isFromNewer())
            m_unknown.push_back(id);
        // One that stays as it is in the file was not repaired.
        else if (repairedCurve && (m_arcs.empty() || m_arcs.back() != id))
            m_arcs.push_back(id);
        return true;
    }

    XmlReader m_xml;
    const doc::Sheet& m_sheet;
    QString m_entry;
    Ids& m_ids;
    Totals& m_totals;

    // For the notes.
    bool m_page = false;
    std::vector<doc::Id> m_arcs;
    std::vector<doc::Id> m_unknown;
};

// Never taken by the ids of a project, so that any number is fine.
doc::NextIds allIds() {
    constexpr qint64 most = std::numeric_limits<qint64>::max();
    return {most, most, most};
}

std::optional<doc::Colour> colourIn(const QString& text) {
    const auto digit = [](QChar c) {
        return c >= u'0' && c <= u'9'   ? c.unicode() - u'0'
               : c >= u'A' && c <= u'F' ? c.unicode() - u'A' + 10
                                        : -1;
    };
    if (text.size() != 7 || text[0] != u'#')
        return std::nullopt;
    std::array<int, 3> parts{};
    for (qsizetype i = 0; i < 3; ++i) {
        const int high = digit(text[1 + 2 * i]);
        const int low = digit(text[2 + 2 * i]);
        if (high < 0 || low < 0)
            return std::nullopt;
        parts[std::size_t(i)] = 16 * high + low;
    }
    return doc::Colour{std::uint8_t(parts[0]), std::uint8_t(parts[1]), std::uint8_t(parts[2])};
}

// The entry of a layer in sheet.json.
doc::Layer layerIn(const JsonValue& value, const QString& entry, const doc::Id& sheet, Ids& ids,
                   std::optional<FileError>& error) {
    doc::Layer layer;
    Members own(value, entry, error);
    own.of(sheet);
    layer.id = own.string("id");
    if (const auto problem = ids.take(layer.id, doc::IdKind::Layer))
        own.fail(value, *problem);
    own.of(layer.id);
    layer.name = own.title("name");
    const auto colour = colourIn(own.string("colour"));
    if (!colour)
        own.fail(value, QStringLiteral("The colour is not written as #RRGGBB."));
    layer.colour = colour.value_or(doc::Colour{});
    layer.visible = own.boolean("visible");
    layer.locked = own.boolean("locked");
    layer.unknown = own.rest();
    return layer;
}

// Only the first bytes: the size of the image and that it is a PNG at all.
bool isPreview(const QByteArray& bytes) {
    constexpr char kBegin[] = "\x89PNG\r\n\x1A\n\0\0\0\rIHDR";
    constexpr qsizetype kSizes = sizeof kBegin - 1;
    if (bytes.size() > kLargestPreview || bytes.size() < kSizes + 8 ||
        !bytes.startsWith(QByteArrayView(kBegin, kSizes)))
        return false;
    const auto number = [&](qsizetype at) {
        quint32 value = 0;
        for (qsizetype i = 0; i < 4; ++i)
            value = value << 8 | static_cast<unsigned char>(bytes[at + i]);
        return value;
    };
    const quint32 width = number(kSizes);
    const quint32 height = number(kSizes + 4);
    return width >= 1 && width <= kWidestPreview && height >= 1 && height <= kWidestPreview;
}

class Reader {
public:
    explicit Reader(std::vector<ZipEntry> entries) : m_entries(std::move(entries)) {
        for (const ZipEntry& entry : m_entries)
            m_byName.insert(entry.name, &entry.bytes);
    }

    HblRead read(const WriterInfo& writer) {
        HblRead result;
        const QByteArray* mimetype = m_byName.value(QLatin1String(kMimetypeEntry));
        if (!mimetype || *mimetype != kMimetype) {
            result.error = failure("not_hbl", QStringLiteral("This is not a HobelCAM project."),
                                   QLatin1String(kMimetypeEntry));
            return result;
        }
        if (!manifest(result) || !project()) {
            result.error = m_error;
            return result;
        }
        preview(result);
        extensions();
        if (m_error) {
            result.error = m_error;
            return result;
        }

        const bool repaired = !m_repaired.isEmpty();
        std::erase_if(m_entries, [&](const ZipEntry& entry) {
            return m_repaired.contains(entry.name) ||
                   (repaired && (entry.name == QLatin1String(kManifestEntry) ||
                                 entry.name == QLatin1String(kPreviewEntry)));
        });
        result.project = m_project;
        result.notes = std::move(m_notes);
        result.sizes.setFile(
            std::make_shared<const HblFile>(HblFile{std::move(m_project), std::move(m_entries)}));
        result.readOnly = result.sizes.check(result.project, writer);
        return result;
    }

private:
    // The object in a JSON entry, or null after an error.
    JsonValue json(const QString& name) {
        const QByteArray* bytes = m_byName.value(name);
        if (!bytes) {
            if (!m_error)
                m_error = invalidProject(QStringLiteral("The entry is missing."), name);
            return {};
        }
        ParsedJson parsed = parseJson(*bytes);
        if (parsed.error) {
            if (!m_error) {
                m_error = std::move(parsed.error);
                m_error->entry = name;
            }
            return {};
        }
        return parsed.root;
    }

    bool manifest(HblRead& result) {
        const QString entry = QLatin1String(kManifestEntry);
        const JsonValue root = json(entry);
        if (m_error)
            return false;
        Members members(root, entry, m_error);
        const qint64 major = members.integer("major", 1, doc::kLastIdNumber);
        if (m_error)
            return false;
        if (major > kMajorVersion) {
            // Nothing else is sure about such a file.
            HblNewer newer;
            newer.major = major;
            if (const JsonValue* writer = members.find(u"writer"))
                newer.writer = writer->string().value_or(QString());
            if (const JsonValue* version = members.find(u"version"))
                newer.version = version->string().value_or(QString());
            const QByteArray* bytes = m_byName.value(QLatin1String(kPreviewEntry));
            if (bytes && isPreview(*bytes))
                newer.preview = *bytes;
            result.newer = std::move(newer);
            m_error = failure("newer_version",
                              QStringLiteral("A newer version of HobelCAM made this file, and this "
                                             "version cannot read it."),
                              entry);
            return false;
        }
        m_project.minorVersion = members.integer("minor", 0, doc::kLastIdNumber);
        for (const char* name : {"writer", "version"})
            if (members.string(name).isEmpty())
                members.fail(
                    root, QStringLiteral("The member \"%1\" is empty.").arg(QLatin1String(name)));
        m_project.unknownManifest = members.rest();
        return !m_error;
    }

    bool project() {
        const QString entry = QLatin1String(kProjectEntry);
        const JsonValue root = json(entry);
        if (m_error)
            return false;
        Members members(root, entry, m_error);
        m_project.name = members.title("name");
        const QString units = members.string("units");
        if (units != u"mm" && units != u"in")
            members.fail(root, QStringLiteral("The units are not \"mm\" or \"in\"."));
        m_project.units = units == u"in" ? doc::Units::Inches : doc::Units::Millimetres;
        m_project.defaultSize = members.size("size");
        const std::vector<JsonValue> sheets = members.array("sheets");
        const JsonValue next = members.object("next");
        if (m_error)
            return false;
        Members counters(next, entry, m_error);
        m_project.next.sheet = counters.integer("s", 1, doc::kLastIdNumber);
        m_project.next.layer = counters.integer("l", 1, doc::kLastIdNumber);
        m_project.next.object = counters.integer("v", 1, doc::kLastIdNumber);
        m_project.unknownNext = counters.rest();
        m_project.unknown = members.rest();
        m_ids.next = m_project.next;
        if (sheets.empty())
            members.fail(root, QStringLiteral("The project has no sheet."));
        if (m_error)
            return false;
        if (qint64(sheets.size()) > kMostSheets) {
            m_error = overLimit("Sheets", qint64(sheets.size()), kMostSheets, entry);
            return false;
        }
        std::vector<doc::Id> ids;
        for (const JsonValue& sheet : sheets) {
            ids.push_back(sheet.string().value_or(QString()));
            if (const auto problem = m_ids.take(ids.back(), doc::IdKind::Sheet))
                members.fail(sheet, *problem);
        }
        // The data of all sheets first, so that the limit of layers counts before anything
        // large is read.
        std::vector<doc::Sheet> read;
        for (const doc::Id& id : ids) {
            if (m_error)
                return false;
            read.push_back(sheet(id));
        }
        for (const doc::Sheet& data : read) {
            if (m_error)
                return false;
            vectors(data);
        }
        return !m_error;
    }

    doc::Sheet sheet(const doc::Id& id) {
        const QString entry = sheetEntry(id);
        doc::Sheet sheet;
        const JsonValue root = json(entry);
        if (m_error) {
            m_error->object = id;
            return sheet;
        }
        Members members(root, entry, m_error);
        members.of(id);
        sheet.id = members.string("id");
        if (sheet.id != id)
            members.fail(root, QStringLiteral("The id of the sheet is not that of its folder."));
        sheet.name = members.title("name");
        sheet.size = members.size("size");
        sheet.activeLayer = members.string("active");
        const std::vector<JsonValue> layers = members.array("layers");
        sheet.unknown = members.rest();
        m_totals.layers += qint64(layers.size());
        if (!m_error && m_totals.layers > doc::kMostLayers)
            m_error = overLimit("Layers", m_totals.layers, doc::kMostLayers, entry, id);
        bool active = false;
        for (const JsonValue& value : layers) {
            if (m_error)
                return sheet;
            doc::Layer layer = layerIn(value, entry, id, m_ids, m_error);
            active = active || layer.id == sheet.activeLayer;
            sheet.layers.push_back(std::make_shared<const doc::Layer>(std::move(layer)));
        }
        if (sheet.layers.empty())
            members.fail(root, QStringLiteral("The sheet has no layer."));
        if (!active)
            members.fail(root, QStringLiteral("The active layer is not on the sheet."));
        return sheet;
    }

    void vectors(const doc::Sheet& data) {
        const QString entry = vectorsEntry(data.id);
        const QByteArray* bytes = m_byName.value(entry);
        if (!bytes) {
            m_error = invalidProject(QStringLiteral("The entry is missing."), entry, data.id);
            return;
        }
        VectorsReader reader(*bytes, data, m_ids, m_totals);
        std::optional<doc::Sheet> sheet = reader.read();
        if (!sheet) {
            m_error = std::move(reader.error);
            return;
        }
        if (reader.repaired)
            m_repaired.insert(entry);
        std::ranges::move(reader.notes, std::back_inserter(m_notes));
        m_project.sheets.push_back(std::make_shared<const doc::Sheet>(*std::move(sheet)));
    }

    void preview(HblRead& result) {
        const QByteArray* bytes = m_byName.value(QLatin1String(kPreviewEntry));
        if (!bytes)
            return;
        if (isPreview(*bytes))
            result.preview = *bytes;
        else
            m_notes.push_back({QStringLiteral("invalid_preview"),
                               QStringLiteral("The preview is not a PNG image of an allowed size."),
                               QLatin1String(kPreviewEntry),
                               {},
                               false});
    }

    void extensions() {
        QSet<QString> known = {QLatin1String(kMimetypeEntry), QLatin1String(kManifestEntry),
                               QLatin1String(kProjectEntry), QLatin1String(kPreviewEntry)};
        for (const doc::SheetPtr& sheet : m_project.sheets) {
            known.insert(sheetEntry(sheet->id));
            known.insert(vectorsEntry(sheet->id));
        }
        for (const ZipEntry& entry : m_entries) {
            if (known.contains(entry.name))
                continue;
            // A sheet that the project does not list would be lost without a word.
            const QStringList parts = entry.name.split(u'/');
            if (parts.size() == 3 && parts[0] == u"sheets" &&
                (parts[2] == u"sheet.json" || parts[2] == u"vectors.svg")) {
                m_error = invalidProject(
                    QStringLiteral("The entry belongs to a sheet that the project does not list."),
                    entry.name);
                return;
            }
            m_project.extensions.emplace(entry.name, entry.bytes);
        }
    }

    std::vector<ZipEntry> m_entries;
    QHash<QString, const QByteArray*> m_byName;
    std::optional<FileError> m_error;
    doc::Project m_project;
    Ids m_ids;
    Totals m_totals;
    std::vector<HblNote> m_notes;
    QSet<QString> m_repaired; // entries
};

} // namespace

HblRead readHbl(std::vector<ZipEntry> entries, const WriterInfo& writer) {
    return Reader(std::move(entries)).read(writer);
}

std::optional<doc::Layer> readLayerEntry(const QByteArray& text) {
    const ParsedJson json = parseJson(text);
    if (json.error)
        return std::nullopt;
    Ids ids;
    ids.next = allIds();
    std::optional<FileError> error;
    doc::Layer layer = layerIn(json.root, {}, {}, ids, error);
    return error ? std::nullopt : std::optional(std::move(layer));
}

PathRead readPath(const PathAttributes& attributes) {
    const doc::Sheet none;
    Ids ids;
    Totals totals;
    return VectorsReader({}, none, ids, totals).read(attributes);
}

namespace {

// The size and the layers that the SVG names, for the reader that compares them with it.
std::optional<doc::Sheet> frameOf(QByteArrayView text, Ids& ids,
                                  std::optional<FileError>& tooMany) {
    using Token = XmlReader::Token;
    doc::Sheet sheet;
    sheet.id = QStringLiteral("s1");
    XmlReader xml(text);
    for (Token token = xml.next(); token != Token::Finished; token = xml.next()) {
        if (token == Token::Failed)
            return std::nullopt;
        // The root, the group that turns the y axis up, and the layers.
        if (token != Token::Start || xml.depth() > 3 || xml.depth() == 2)
            continue;
        for (const XmlAttribute& attribute : xml.attributes()) {
            if (xml.depth() == 1 && attribute.namespaceUri.isEmpty() &&
                (attribute.name == "width" || attribute.name == "height") &&
                attribute.value.endsWith("mm")) {
                if (const auto size = numberIn(QByteArrayView(attribute.value).chopped(2)))
                    (attribute.name == "width" ? sheet.size.width : sheet.size.height) = *size;
            } else if (xml.depth() == 3 && attribute.name == "layer" &&
                       attribute.namespaceUri == QLatin1String(kHobelNamespace)) {
                const ParsedJson json = parseJson(attribute.value);
                std::optional<FileError> error = json.error;
                doc::Layer layer;
                if (!error)
                    layer = layerIn(json.root, {}, {}, ids, error);
                if (error)
                    return std::nullopt;
                if (qint64(sheet.layers.size()) >= doc::kMostLayers) {
                    tooMany = overLimit("Layers", doc::kMostLayers + 1, doc::kMostLayers, {});
                    return std::nullopt;
                }
                sheet.layers.push_back(std::make_shared<const doc::Layer>(std::move(layer)));
            }
        }
    }
    return sheet;
}

void takeOff(SvgElement element, doc::Attributes& attributes) {
    std::erase_if(attributes, [element](const doc::Attribute& attribute) {
        return isClipAttribute(element, attribute.namespaceUri, attribute.name);
    });
}

doc::ObjectPtr withoutClip(const doc::ObjectPtr& object) {
    doc::Object plain = *object;
    if (auto* group = std::get_if<doc::Group>(&plain.content)) {
        takeOff(SvgElement::Group, plain.unknown);
        for (doc::ObjectPtr& child : group->children)
            child = withoutClip(child);
    } else {
        takeOff(SvgElement::Path, plain.unknown);
    }
    return std::make_shared<const doc::Object>(std::move(plain));
}

} // namespace

SheetSvg readSheetSvg(QByteArrayView text) {
    SheetSvg result;
    Ids ids;
    ids.next = allIds();
    const std::optional<doc::Sheet> frame = frameOf(text, ids, result.error);
    if (result.error)
        return result;
    if (!frame || frame->layers.empty()) {
        result.error = failure("unsupported", QStringLiteral("The layers are not named."), {});
        return result;
    }
    Totals totals;
    VectorsReader reader(text, *frame, ids, totals);
    reader.isClip = true;
    std::optional<doc::Sheet> sheet = reader.read();
    if (!sheet) {
        result.error = std::move(reader.error);
        return result;
    }
    for (doc::LayerPtr& layer : sheet->layers) {
        doc::Layer plain = *layer;
        // The name that people see in a text editor.
        for (const doc::Attribute& attribute : plain.unknownAttributes)
            if (attribute.namespaceUri == QLatin1String(kInkscapeNamespace) &&
                attribute.name == u"label" && attribute.value != layerLabel(plain.name))
                plain.name = attribute.value;
        takeOff(SvgElement::Layer, plain.unknownAttributes);
        for (doc::ObjectPtr& object : plain.objects)
            object = withoutClip(object);
        layer = std::make_shared<const doc::Layer>(std::move(plain));
    }
    result.sheet = *std::move(sheet);
    result.notes = std::move(reader.notes);
    result.unchanged = std::move(reader.unchanged);
    result.changed = std::move(reader.changed);
    return result;
}

} // namespace hobel::io
