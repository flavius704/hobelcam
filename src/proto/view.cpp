// SPDX-License-Identifier: EUPL-1.2
#include "proto/view.h"

#include "proto/message.h"

#include <QHash>
#include <QJsonArray>
#include <QSet>
#include <QtEndian>

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace hobel::proto {

namespace {

using geom::Contour;
using geom::Segment;
using geom::Vec2;

constexpr qint64 kChunkHead = 8 + 4;
constexpr qint64 kPoint = 2 * 8;
constexpr qint64 kContourHead = 1 + kPoint + 4;
constexpr qint64 kSmallestSegment = 1 + kPoint;

enum Tag : std::uint8_t { Line = 1, Arc = 2, Cubic = 3 };

// ---- Writing

qint64 sizeOf(const Segment& segment) {
    switch (segment.kind()) {
    case Segment::Kind::Line:
        return 1 + kPoint;
    case Segment::Kind::Arc:
        return 1 + 8 + kPoint;
    case Segment::Kind::Cubic:
        break;
    }
    return 1 + 3 * kPoint;
}

qint64 sizeOfContours(const doc::Object& object) {
    qint64 size = 0;
    if (const auto* group = std::get_if<doc::Group>(&object.content)) {
        for (const doc::ObjectPtr& child : group->children)
            size += sizeOfContours(*child);
        return size;
    }
    for (const Contour& contour : std::get<doc::Path>(object.content).contours) {
        size += kContourHead;
        for (const Segment& segment : contour.segments())
            size += sizeOf(segment);
    }
    return size;
}

void collect(const doc::Object& object, std::vector<const Contour*>& contours) {
    if (const auto* group = std::get_if<doc::Group>(&object.content)) {
        for (const doc::ObjectPtr& child : group->children)
            collect(*child, contours);
        return;
    }
    for (const Contour& contour : std::get<doc::Path>(object.content).contours)
        contours.push_back(&contour);
}

template <typename T> void append(QByteArray& out, T number) {
    char bytes[sizeof(T)];
    qToLittleEndian(number, bytes);
    out.append(bytes, sizeof(T));
}

void append(QByteArray& out, double number) {
    append(out, std::bit_cast<quint64>(number));
}

void append(QByteArray& out, Vec2 point) {
    append(out, point.x);
    append(out, point.y);
}

void append(QByteArray& out, const doc::Id& id) {
    out.append(char(id.size()));
    out.append(id.toLatin1());
}

void append(QByteArray& out, const Segment& segment) {
    switch (segment.kind()) {
    case Segment::Kind::Line:
        out.append(char(Tag::Line));
        break;
    case Segment::Kind::Arc:
        out.append(char(Tag::Arc));
        append(out, segment.bulge());
        break;
    case Segment::Kind::Cubic:
        out.append(char(Tag::Cubic));
        append(out, segment.control1());
        append(out, segment.control2());
        break;
    }
    append(out, segment.end());
}

QString colourText(doc::Colour colour) {
    const int rgb = colour.red << 16 | colour.green << 8 | colour.blue;
    return u'#' + QString::number(rgb, 16).rightJustified(6, u'0').toUpper();
}

QJsonArray sheetsJson(const doc::Project& project) {
    QJsonArray sheets;
    for (const doc::SheetPtr& sheet : project.sheets) {
        QJsonArray layers;
        for (const doc::LayerPtr& layer : sheet->layers)
            layers.append(QJsonObject{{QStringLiteral("id"), layer->id},
                                      {QStringLiteral("name"), layer->name},
                                      {QStringLiteral("colour"), colourText(layer->colour)},
                                      {QStringLiteral("visible"), layer->visible},
                                      {QStringLiteral("locked"), layer->locked}});
        sheets.append(QJsonObject{{QStringLiteral("id"), sheet->id},
                                  {QStringLiteral("name"), sheet->name},
                                  {QStringLiteral("width"), sheet->size.width},
                                  {QStringLiteral("height"), sheet->size.height},
                                  {QStringLiteral("active"), sheet->activeLayer},
                                  {QStringLiteral("layers"), layers}});
    }
    return sheets;
}

// ---- Reading

std::optional<std::int64_t> integer(const QJsonValue& value) {
    const qint64 number = value.toInteger(-1);
    return number >= 0 ? std::optional<std::int64_t>(number) : std::nullopt;
}

bool isIdOf(const QString& text, doc::IdKind kind) {
    return doc::isId(text) && doc::kindOf(text) == kind;
}

std::optional<doc::Colour> colourOf(const QString& text) {
    const auto isDigit = [](QChar c) {
        return (c >= u'0' && c <= u'9') || (c >= u'A' && c <= u'F') || (c >= u'a' && c <= u'f');
    };
    if (text.size() != 7 || text[0] != u'#' || !std::all_of(text.begin() + 1, text.end(), isDigit))
        return std::nullopt;
    const uint rgb = QStringView(text).sliced(1).toUInt(nullptr, 16);
    return doc::Colour{std::uint8_t(rgb >> 16), std::uint8_t(rgb >> 8 & 0xFF),
                       std::uint8_t(rgb & 0xFF)};
}

std::optional<ViewLayer> layerOf(const QJsonObject& json) {
    const QJsonValue name = json.value(u"name");
    const QJsonValue visible = json.value(u"visible");
    const QJsonValue locked = json.value(u"locked");
    const auto colour = colourOf(json.value(u"colour").toString());
    ViewLayer layer;
    layer.id = json.value(u"id").toString();
    if (!isIdOf(layer.id, doc::IdKind::Layer) || !name.isString() || !colour || !visible.isBool() ||
        !locked.isBool())
        return std::nullopt;
    layer.name = name.toString();
    layer.colour = *colour;
    layer.visible = visible.toBool();
    layer.locked = locked.toBool();
    return layer;
}

std::optional<ViewSheet> sheetOf(const QJsonObject& json) {
    const QJsonValue name = json.value(u"name");
    ViewSheet sheet;
    sheet.id = json.value(u"id").toString();
    sheet.size = {json.value(u"width").toDouble(), json.value(u"height").toDouble()};
    sheet.activeLayer = json.value(u"active").toString();
    if (!isIdOf(sheet.id, doc::IdKind::Sheet) || !name.isString() || !(sheet.size.width > 0) ||
        !(sheet.size.height > 0))
        return std::nullopt;
    sheet.name = name.toString();
    const QJsonArray layers = json.value(u"layers").toArray();
    bool hasActive = false;
    for (const QJsonValue& item : layers) {
        auto layer = layerOf(item.toObject());
        if (!layer)
            return std::nullopt;
        hasActive = hasActive || layer->id == sheet.activeLayer;
        sheet.layers.push_back(*std::move(layer));
    }
    return hasActive ? std::optional(std::move(sheet)) : std::nullopt;
}

struct ReadRecord {
    DrawablePtr drawable;
    doc::Id layer;
    std::uint32_t order = 0;
};

// Reads records and never past their end. After the first thing that is wrong, failed() is
// true and the values mean nothing.
class RecordReader {
public:
    explicit RecordReader(QByteArrayView bytes) : m_bytes(bytes) {}

    bool atEnd() const { return m_bytes.isEmpty(); }
    bool failed() const { return m_failed; }

    ReadRecord record() {
        ReadRecord record;
        auto drawable = std::make_shared<Drawable>();
        drawable->id = id(doc::IdKind::Object);
        record.layer = id(doc::IdKind::Layer);
        record.order = number<quint32>();
        const quint32 count = number<quint32>();
        if (count > m_bytes.size() / (kContourHead + kSmallestSegment))
            m_failed = true;
        if (m_failed)
            return record;
        drawable->contours.reserve(count);
        for (quint32 i = 0; i < count && !m_failed; ++i)
            contour(drawable->contours);
        record.drawable = std::move(drawable);
        return record;
    }

private:
    template <typename T> T number() {
        if (m_failed || m_bytes.size() < qsizetype(sizeof(T))) {
            m_failed = true;
            return T{};
        }
        const T value = qFromLittleEndian<T>(m_bytes.data());
        m_bytes = m_bytes.sliced(sizeof(T));
        return value;
    }

    double real() {
        const double value = std::bit_cast<double>(number<quint64>());
        if (!std::isfinite(value))
            m_failed = true;
        return value;
    }

    Vec2 point() {
        const double x = real();
        const double y = real();
        return {x, y};
    }

    doc::Id id(doc::IdKind kind) {
        const auto size = number<quint8>();
        if (m_failed || size < 1 || size > 64 || size > m_bytes.size()) {
            m_failed = true;
            return {};
        }
        const doc::Id id = QString::fromLatin1(m_bytes.first(size));
        m_bytes = m_bytes.sliced(size);
        if (!isIdOf(id, kind))
            m_failed = true;
        return id;
    }

    void contour(std::vector<Contour>& contours) {
        const auto closed = number<quint8>();
        Vec2 at = point();
        const quint32 count = number<quint32>();
        if (closed > 1 || count > m_bytes.size() / kSmallestSegment)
            m_failed = true;
        if (m_failed)
            return;
        std::vector<Segment> segments;
        segments.reserve(count);
        for (quint32 i = 0; i < count; ++i) {
            const auto tag = number<quint8>();
            const double bulge = tag == Tag::Arc ? real() : 0.0;
            const Vec2 control1 = tag == Tag::Cubic ? point() : Vec2{};
            const Vec2 control2 = tag == Tag::Cubic ? point() : Vec2{};
            const Vec2 end = point();
            if (tag < Tag::Line || tag > Tag::Cubic)
                m_failed = true;
            if (m_failed)
                return;
            segments.push_back(tag == Tag::Line  ? Segment::line(at, end)
                               : tag == Tag::Arc ? Segment::arc(at, end, bulge)
                                                 : Segment::cubic(at, control1, control2, end));
            at = end;
        }
        // Also refuses an empty one and a closed one that does not end at its start.
        if (auto contour = Contour::fromSegments(std::move(segments), closed == 1))
            contours.push_back(*std::move(contour));
        else
            m_failed = true;
    }

    QByteArrayView m_bytes;
    bool m_failed = false;
};

} // namespace

// ---- The host's end

std::optional<ViewUpdate> ViewUpdate::between(const ProjectRevision* before,
                                              const ProjectRevision& after,
                                              const ViewLimits& limits) {
    if (before)
        if (auto update = make(before, after, limits))
            return update;
    return make(nullptr, after, limits);
}

std::optional<ViewUpdate> ViewUpdate::make(const ProjectRevision* before,
                                           const ProjectRevision& after, const ViewLimits& limits) {
    // Versions share the layers that did not change, so only the others are looked into.
    QSet<const doc::Layer*> oldLayers;
    if (before)
        for (const doc::SheetPtr& sheet : before->project->sheets)
            for (const doc::LayerPtr& layer : sheet->layers)
                oldLayers.insert(layer.get());
    QSet<const doc::Layer*> shared;
    for (const doc::SheetPtr& sheet : after.project->sheets)
        for (const doc::LayerPtr& layer : sheet->layers)
            if (oldLayers.contains(layer.get()))
                shared.insert(layer.get());

    QHash<doc::Id, Record> old;
    if (before)
        for (const doc::SheetPtr& sheet : before->project->sheets)
            for (const doc::LayerPtr& layer : sheet->layers) {
                if (shared.contains(layer.get()))
                    continue;
                std::uint32_t order = 0;
                for (const doc::ObjectPtr& object : layer->objects)
                    old.insert(object->id, {object.get(), layer.get(), order++});
            }

    ViewUpdate update(after, limits.chunk);
    update.m_full = !before;
    qint64 bytes = 0;
    for (const doc::SheetPtr& sheet : after.project->sheets)
        for (const doc::LayerPtr& layer : sheet->layers) {
            if (shared.contains(layer.get()))
                continue;
            std::uint32_t order = 0;
            for (const doc::ObjectPtr& object : layer->objects) {
                const Record record{object.get(), layer.get(), order++};
                const auto was = old.constFind(object->id);
                if (was != old.constEnd()) {
                    const bool same = was->object == record.object && was->layer->id == layer->id &&
                                      was->order == record.order;
                    old.erase(was);
                    if (same)
                        continue;
                }
                bytes +=
                    1 + object->id.size() + 1 + layer->id.size() + 4 + 4 + sizeOfContours(*object);
                if (bytes > limits.bytes)
                    return std::nullopt;
                update.m_records.push_back(record);
            }
        }

    const qint64 room = limits.chunk - kChunkHead;
    update.m_chunks = (bytes + room - 1) / room;
    if (update.m_chunks > limits.chunks || bytes + update.m_chunks * kChunkHead > limits.bytes)
        return std::nullopt;

    QStringList gone(old.keyBegin(), old.keyEnd());
    gone.sort(); // the same bytes for the same change
    auto begin = notificationPayload(
        QStringLiteral("view.begin"),
        {{QStringLiteral("revision"), qint64(after.number)},
         {QStringLiteral("base"), before ? QJsonValue(qint64(before->number)) : QJsonValue()},
         {QStringLiteral("chunks"), update.m_chunks},
         {QStringLiteral("sheets"), sheetsJson(*after.project)},
         {QStringLiteral("remove"), QJsonArray::fromStringList(gone)}});
    if (!begin || begin->size() > limits.begin)
        return std::nullopt;
    update.m_begin = *std::move(begin);
    return update;
}

QByteArray ViewUpdate::end() const {
    return notificationPayload(QStringLiteral("view.end"),
                               {{QStringLiteral("revision"), qint64(m_after.number)}})
        .value();
}

std::optional<QByteArray> ViewUpdate::nextChunk() {
    if (m_sent == m_chunks)
        return std::nullopt;
    QByteArray out;
    out.reserve(m_chunkSize);
    append(out, quint64(m_after.number));
    append(out, quint32(m_sent++));
    out.append(std::exchange(m_rest, {}));
    while (out.size() < m_chunkSize && appendPiece(out)) {
    }
    if (out.size() > m_chunkSize) {
        m_rest = out.sliced(m_chunkSize);
        out.truncate(m_chunkSize);
    }
    return out;
}

// The next head of a record, head of a contour or segment. False after the last one.
bool ViewUpdate::appendPiece(QByteArray& out) {
    if (m_record == m_records.size())
        return false;
    if (!m_begun) {
        const Record& record = m_records[m_record];
        m_contours.clear();
        collect(*record.object, m_contours);
        append(out, record.object->id);
        append(out, record.layer->id);
        append(out, quint32(record.order));
        append(out, quint32(m_contours.size()));
        m_begun = true;
        m_contour = 0;
    } else {
        const Contour& contour = *m_contours[m_contour];
        if (!m_inContour) {
            out.append(char(contour.closed()));
            append(out, contour.start());
            append(out, quint32(contour.segments().size()));
            m_inContour = true;
            m_segment = 0;
        } else {
            append(out, contour.segments()[m_segment]);
            if (++m_segment == contour.segments().size()) {
                m_inContour = false;
                ++m_contour;
            }
        }
    }
    if (m_contour == m_contours.size()) {
        m_begun = false;
        ++m_record;
    }
    return true;
}

// ---- The window's end

ViewReader::Step ViewReader::malformed(const QString& problem) {
    m_problem = problem;
    m_next.reset();
    m_records.clear();
    return Step::Malformed;
}

void ViewReader::restart() {
    m_gap = false;
    m_reading = false;
    m_next.reset();
    m_records.clear();
}

ViewReader::Step ViewReader::begin(const QJsonObject& params) {
    if (!m_problem.isEmpty())
        return Step::Malformed;
    if (m_gap)
        return Step::Gap;
    if (m_reading)
        return malformed(QStringLiteral("A view began inside another one."));

    const auto revision = integer(params.value(u"revision"));
    const QJsonValue baseValue = params.value(u"base");
    const auto base = integer(baseValue);
    const auto chunks = integer(params.value(u"chunks"));
    const QJsonValue sheets = params.value(u"sheets");
    const QJsonValue remove = params.value(u"remove");
    if (!revision || (!base && !baseValue.isNull()) || (base && *base >= *revision) || !chunks ||
        *chunks > m_limits.chunks || !sheets.isArray() || !remove.isArray() ||
        (!base && !remove.toArray().isEmpty()) ||
        // Also a new subscription is to the same session, whose revisions only grow.
        (!base && m_view && *revision < m_view->revision))
        return malformed(QStringLiteral("The start of a view is malformed."));

    auto next = std::make_shared<View>();
    next->revision = *revision;
    QSet<doc::Id> ids;
    const QJsonArray sheetList = sheets.toArray();
    for (const QJsonValue& item : sheetList) {
        auto sheet = sheetOf(item.toObject());
        if (!sheet || ids.contains(sheet->id))
            return malformed(QStringLiteral("A sheet or layer of a view is malformed."));
        ids.insert(sheet->id);
        for (const ViewLayer& layer : sheet->layers) {
            if (ids.contains(layer.id))
                return malformed(QStringLiteral("A view has the layer %1 twice.").arg(layer.id));
            ids.insert(layer.id);
        }
        next->sheets.push_back(*std::move(sheet));
    }
    if (next->sheets.empty())
        return malformed(QStringLiteral("A view has no sheets."));
    m_remove.clear();
    const QJsonArray removeList = remove.toArray();
    for (const QJsonValue& item : removeList) {
        const doc::Id id = item.toString();
        if (!isIdOf(id, doc::IdKind::Object))
            return malformed(QStringLiteral("A view removes something that is no object."));
        m_remove.push_back(id);
    }

    if (base && (!m_view || m_view->revision != *base)) {
        m_gap = true;
        return Step::Gap;
    }
    m_next = std::move(next);
    m_full = !base;
    m_chunks = *chunks;
    m_arrived = 0;
    m_records.clear();
    m_reading = true;
    return Step::Reading;
}

ViewReader::Step ViewReader::chunk(QByteArrayView payload) {
    if (!m_problem.isEmpty())
        return Step::Malformed;
    if (m_gap)
        return Step::Gap;
    if (!m_reading || m_arrived == m_chunks)
        return malformed(QStringLiteral("A piece of a view came that was not announced."));
    if (payload.size() <= kChunkHead || payload.size() > m_limits.chunk ||
        qFromLittleEndian<quint64>(payload.data()) != quint64(m_next->revision) ||
        qFromLittleEndian<quint32>(payload.data() + 8) != quint32(m_arrived))
        return malformed(QStringLiteral("Piece %1 of a view is malformed.").arg(m_arrived));
    m_records.append(payload.sliced(kChunkHead));
    if (m_records.size() > m_limits.bytes)
        return malformed(QStringLiteral("A view is too large."));
    ++m_arrived;
    return Step::Reading;
}

ViewReader::Step ViewReader::end(const QJsonObject& params) {
    if (!m_problem.isEmpty())
        return Step::Malformed;
    if (m_gap)
        return Step::Gap;
    if (!m_reading || m_arrived != m_chunks ||
        integer(params.value(u"revision")) != m_next->revision)
        return malformed(QStringLiteral("A view ended before all of it was there."));
    auto view = apply();
    if (!view)
        return malformed(QStringLiteral("The objects of a view are malformed."));
    m_view = *std::move(view);
    m_reading = false;
    return Step::Applied;
}

std::optional<ViewPtr> ViewReader::apply() {
    std::vector<ReadRecord> records;
    QSet<doc::Id> gone(m_remove.begin(), m_remove.end());
    if (gone.size() != qsizetype(m_remove.size()))
        return std::nullopt;
    QSet<doc::Id> replaced;
    for (RecordReader reader(m_records); !reader.atEnd();) {
        ReadRecord record = reader.record();
        if (reader.failed() || gone.contains(record.drawable->id) ||
            replaced.contains(record.drawable->id))
            return std::nullopt;
        replaced.insert(record.drawable->id);
        records.push_back(std::move(record));
    }
    m_records.clear();

    struct Places {
        ViewLayer* layer = nullptr;
        std::size_t most = 0; // that can be filled without a hole
    };
    QHash<doc::Id, Places> layers;
    for (ViewSheet& sheet : m_next->sheets)
        for (ViewLayer& layer : sheet.layers)
            layers.insert(layer.id, {&layer});
    // Counted for each layer, or a small update could ask for records times layers.
    for (const ReadRecord& record : records) {
        const auto place = layers.find(record.layer);
        if (place == layers.end())
            return std::nullopt;
        ++place->most;
    }

    // The drawables that stay keep their places. The others leave holes.
    if (!m_full)
        for (const ViewSheet& sheet : m_view->sheets)
            for (const ViewLayer& layer : sheet.layers) {
                const auto place = layers.find(layer.id);
                ViewLayer* const now = place == layers.end() ? nullptr : place->layer;
                if (now) {
                    now->drawables = layer.drawables;
                    place->most += layer.drawables.size();
                }
                if (gone.isEmpty() && replaced.isEmpty())
                    continue;
                for (std::size_t i = 0; i < layer.drawables.size(); ++i) {
                    const doc::Id& id = layer.drawables[i]->id;
                    if ((gone.remove(id) || replaced.contains(id)) && now)
                        now->drawables[i].reset();
                }
            }
    if (!gone.isEmpty())
        return std::nullopt; // the host believes something else to be here

    for (ReadRecord& record : records) {
        const Places on = layers.value(record.layer);
        if (record.order >= on.most)
            return std::nullopt;
        auto& places = on.layer->drawables;
        if (record.order >= places.size())
            places.resize(std::size_t(record.order) + 1);
        if (places[record.order])
            return std::nullopt;
        places[record.order] = std::move(record.drawable);
    }
    for (const Places& on : std::as_const(layers)) {
        auto& places = on.layer->drawables;
        while (!places.empty() && !places.back())
            places.pop_back();
        if (std::ranges::find(places, nullptr) != places.end())
            return std::nullopt;
    }
    return std::exchange(m_next, nullptr);
}

} // namespace hobel::proto
