// SPDX-License-Identifier: EUPL-1.2
#include "io/ai_read.h"

#include "geom/tolerance.h"
#include "io/code_pages.h"
#include "io/import_builder.h"
#include "io/layer_sorter.h"
#include "io/pdf_colour.h"
#include "io/pdf_objects.h"

#include <QtEndian>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace hobel::io {
namespace {

using geom::Segment;
using geom::Vec2;

constexpr double kPoint = 25.4 / 72.0; // mm

// Against files made to use up the memory. No drawing comes near.
constexpr std::size_t kMostClips = 10'000;
constexpr std::size_t kMostLayers = 65'536;
constexpr qint64 kMostSubpaths = doc::kMostSegments; // of one object

constexpr std::array kTexts{
    ImportText{"guides", "1 guide was left out.", "%1 guides were left out."},
    ImportText{"invisible", "1 path was left out, because it has neither a line nor a filling.",
               "%1 paths were left out, because they have neither a line nor a filling."},
    ImportText{"clipped", "1 path shows perhaps only in part in the file. All of it was read.",
               "%1 paths show perhaps only in part in the file. All of them were read."},
    ImportText{"dashed", "1 dashed line was read as a whole one.",
               "%1 dashed lines were read as whole ones."},
    ImportText{"patterns", "1 path is painted with a pattern or a gradient, which was left out.",
               "%1 paths are painted with patterns or gradients, which were left out."},
};

// The PostScript of an EPS file with a picture for the screen, or the file as it is.
QByteArrayView postScriptOf(QByteArrayView file) {
    constexpr qsizetype kHeader = 30;
    if (file.startsWith("\xc5\xd0\xd3\xc6") && file.size() >= kHeader) {
        const qint64 at = qFromLittleEndian<quint32>(file.data() + 4);
        const qint64 length = qFromLittleEndian<quint32>(file.data() + 8);
        if (at <= file.size())
            file = file.sliced(at, std::min<qint64>(length, file.size() - at));
    }
    if (file.startsWith('\x04')) // some programs end the job before with this
        file = file.sliced(1);
    return file;
}

// Goes through the lines, which end as on a Macintosh, on Unix or on Windows.
class Lines {
public:
    explicit Lines(QByteArrayView text) : m_text(text) {}

    struct Line {
        QByteArrayView text;
        qsizetype start = 0;
        qsizetype next = 0; // where the one after it starts
    };
    std::optional<Line> next() {
        if (m_at >= m_text.size())
            return {};
        const qsizetype start = m_at;
        const auto* const end = std::find_if(m_text.begin() + start, m_text.end(),
                                             [](char c) { return c == '\r' || c == '\n'; });
        const qsizetype stop = end - m_text.begin();
        m_at = stop;
        if (m_at < m_text.size())
            m_at += m_text.sliced(m_at).startsWith("\r\n") ? 2 : 1;
        return Line{m_text.sliced(start, stop - start), start, m_at};
    }

private:
    QByteArrayView m_text;
    qsizetype m_at = 0;
};

// "Raster" for "%AI5_BeginRaster: more" and `word` "Begin", whatever version is named.
QByteArrayView partOf(QByteArrayView line, QByteArrayView word) {
    if (!line.startsWith("%AI"))
        return {};
    const qsizetype bar = line.indexOf('_');
    if (bar < 0 || !line.sliced(bar + 1).startsWith(word))
        return {};
    line = line.sliced(bar + 1 + word.size());
    if (line.startsWith('_'))
        line = line.sliced(1);
    const auto* const end = std::ranges::find_if_not(
        line, [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); });
    return line.first(end - line.begin());
}

// The bytes that draw, without what is only there to be used by them and what is not read.
struct Drawing {
    std::vector<QByteArrayView> parts;
    bool isCutShort = false;
};

Drawing drawingIn(QByteArrayView text, ImportBuilder& builder) {
    // Patterns and the like have paths of their own, which are not in the drawing.
    constexpr std::array<QByteArrayView, 7> kSkipped{
        "Pattern", "Gradient", "Palette", "Raster", "BrushPattern", "Mesh", "NonPrinting"};
    // The drawing begins after the last of these.
    qsizetype start = 0;
    Lines before(text);
    while (const auto line = before.next()) {
        if (line->text.startsWith("%%BeginDocument"))
            break;
        if (line->text.startsWith("%%EndSetup") || line->text.startsWith("%%EndProlog")) {
            start = line->next;
            if (line->text.startsWith("%%EndSetup"))
                break;
        }
    }

    Drawing result;
    result.isCutShort = true;
    text = text.sliced(start);
    Lines lines(text);
    qsizetype from = 0;
    QByteArrayView skipped; // a part of Illustrator's, until its end
    int documents = 0;      // files in the file, one in the other
    const auto endPart = [&](qsizetype at) {
        if (at > from)
            result.parts.push_back(text.sliced(from, at - from));
    };
    while (const auto line = lines.next()) {
        if (!line->text.startsWith('%'))
            continue;
        if (!skipped.isEmpty()) {
            if (partOf(line->text, "End") == skipped) {
                skipped = {};
                from = line->next;
            }
        } else if (line->text.startsWith("%%BeginDocument")) {
            if (documents++ == 0) {
                endPart(line->start);
                builder.note("unsupported", QStringLiteral("placed file"));
            }
        } else if (documents > 0) {
            if (line->text.startsWith("%%EndDocument") && --documents == 0)
                from = line->next;
        } else if (line->text.startsWith("%%PageTrailer") || line->text.startsWith("%%Trailer") ||
                   line->text.startsWith("%%EOF")) {
            endPart(line->start);
            result.isCutShort = false;
            return result;
        } else if (const QByteArrayView part = partOf(line->text, "Begin");
                   std::ranges::find(kSkipped, part) != kSkipped.end()) {
            endPart(line->start);
            skipped = part;
            if (part == "Raster")
                builder.note("unsupported", QStringLiteral("image"));
            else if (part == "Mesh")
                builder.note("unsupported", QStringLiteral("mesh"));
        }
    }
    if (skipped.isEmpty() && documents == 0)
        endPart(text.size());
    return result;
}

// The file does not say its code page. Those from a Macintosh can have wrong letters here.
QString textFrom(const QByteArray& bytes) {
    constexpr int kWestern = 1252;
    return decodedFromPage(bytes, kWestern).value_or(QString()).simplified();
}

// The language of version 3 to 8: values first and then a word that says what to do with them.
class Player {
public:
    Player(const AiOptions& options, bool byColour, ImportBuilder& builder)
        : m_scale(options.millimetresPerUnit.value_or(kPoint)), m_builder(builder),
          m_sorter(builder, byColour) {}

    // False if a limit stopped it.
    bool play(QByteArrayView text);
    // What is still held back at the end of the file.
    bool finish();
    bool hasUsedLayers() const { return m_sorter.hasUsedLayers(); }
    // Text began that never ended, so all after it was taken for text.
    bool endsInText() const { return m_isInText; }

private:
    enum class Closing { Open, Closed };
    struct State {
        pdf::Paint stroke = pdf::ColourSpace::grey()->first();
        pdf::Paint fill = pdf::ColourSpace::grey()->first();
        bool isDashed = false;
    };

    bool carryOut(const QByteArray& word);
    bool construct(char word);
    bool paint(Closing closing, bool fills, bool strokes);
    bool endObject();
    void closeLast(std::vector<pdf::Subpath>& subpaths);
    bool add(pdf::PaintedPath&& path);
    void dropPath();
    bool cutOff();
    void setColour(pdf::Paint& paint, const QByteArray& word);
    void beginLayer();

    // Of the last `count` numbers, the one at `index`.
    std::optional<std::vector<double>> numbers(std::size_t count) const;
    // Those from the first on, up to the first value that is none.
    std::vector<double> firstNumbers() const;
    const QByteArray* lastText() const;

    double m_scale;
    ImportBuilder& m_builder;
    LayerSorter m_sorter;
    std::vector<pdf::Value> m_values;

    State m_state;
    std::vector<pdf::Subpath> m_path; // not painted yet
    std::optional<Vec2> m_position;   // in units of the file
    bool m_isInvalid = false;
    bool m_isMask = false; // the path cuts off what follows
    qint64 m_waiting = 0;  // segments that the builder does not have yet
    qint64 m_subpaths = 0; // of them

    int m_compounds = 0; // that are open, one in the other
    std::optional<geom::Bounds> m_compoundMask; // of the parts so far, for when it ends
    pdf::PaintedPath m_object;
    bool m_hasObject = false;
    bool m_isObjectInvalid = false;

    bool m_isInText = false;
    bool m_isInGradient = false;
    std::optional<pdf::Paint> m_fillBefore; // the gradient

    std::optional<geom::Bounds> m_clip; // on the sheet
    std::vector<std::optional<geom::Bounds>> m_clips;

    std::vector<std::size_t> m_openLayers; // one in the other, and the innermost counts
    std::size_t m_layers = 0;
    std::optional<pdf::Group> m_unnamed; // begun, and its name is still to come
};

std::optional<std::vector<double>> Player::numbers(std::size_t count) const {
    if (m_values.size() < count)
        return {};
    std::vector<double> result;
    result.reserve(count);
    for (std::size_t i = m_values.size() - count; i < m_values.size(); ++i) {
        const auto number = m_values[i].number();
        if (!number || !std::isfinite(*number))
            return {};
        result.push_back(*number);
    }
    return result;
}

std::vector<double> Player::firstNumbers() const {
    std::vector<double> result;
    for (const pdf::Value& value : m_values) {
        const auto number = value.number();
        if (!number)
            break;
        result.push_back(*number);
    }
    return result;
}

const QByteArray* Player::lastText() const {
    for (auto it = m_values.rbegin(); it != m_values.rend(); ++it)
        if (const QByteArray* const text = it->string())
            return text;
    return nullptr;
}

bool Player::play(QByteArrayView text) {
    // No word needs more, except the names of fonts and the like, which are not read.
    constexpr std::size_t kMostValues = 64;
    pdf::Lexer lexer(text, pdf::Lexer::References::Unread, 0, pdf::Lexer::Numbers::PostScript);
    while (auto value = lexer.next()) {
        const QByteArray word = value->word();
        if (word.isEmpty()) {
            if (m_values.size() == kMostValues)
                m_values.erase(m_values.begin());
            // Only the lengths of dashes come in an array, and whether there are any is enough.
            if (value->array() && value->array()->size() > 1)
                *value = {std::make_shared<const pdf::Array>(1)};
            else if (value->dictionary())
                *value = {};
            m_values.push_back(std::move(*value));
            continue;
        }
        if (!carryOut(word))
            return false;
        m_values.clear();
    }
    return true;
}

bool Player::carryOut(const QByteArray& word) {
    if (m_isInText) {
        // Paths in there only lead the text.
        m_isInText = word != "TO";
        return true;
    }
    if (word.size() == 1) {
        switch (word.front()) {
        case 'm':
        case 'l':
        case 'L':
        case 'c':
        case 'C':
        case 'v':
        case 'V':
        case 'y':
        case 'Y':
            return construct(word.front());
        // Small letters close the path.
        case 'N':
            return paint(Closing::Open, false, false);
        case 'n':
            return paint(Closing::Closed, false, false);
        case 'F':
            return paint(Closing::Open, true, false);
        case 'f':
            return paint(Closing::Closed, true, false);
        case 'S':
            return paint(Closing::Open, false, true);
        case 's':
            return paint(Closing::Closed, false, true);
        case 'B':
            return paint(Closing::Open, true, true);
        case 'b':
            return paint(Closing::Closed, true, true);
        case 'W':
            m_isMask = true;
            return true;
        case '*':
            if (!m_path.empty())
                m_builder.note("guides");
            dropPath();
            return true;
        case 'q':
            if (m_clips.size() == kMostClips)
                return m_builder.stopAt(static_cast<qint64>(kMostClips) + 1,
                                        static_cast<qint64>(kMostClips),
                                        QStringLiteral("clipped groups in each other"));
            m_clips.push_back(m_clip);
            return true;
        case 'Q':
            if (!m_clips.empty()) {
                m_clip = m_clips.back();
                m_clips.pop_back();
            }
            return true;
        case 'g':
        case 'k':
        case 'x':
        case 'p':
            setColour(m_state.fill, word);
            return true;
        case 'G':
        case 'K':
        case 'X':
        case 'P':
            setColour(m_state.stroke, word.toLower());
            return true;
        case 'd': {
            const pdf::Array* const dashes = m_values.empty() ? nullptr : m_values.front().array();
            m_state.isDashed = dashes && !dashes->empty();
            return true;
        }
        default:
            return true;
        }
    }
    if (word == "Xa" || word == "Xx")
        setColour(m_state.fill, word);
    else if (word == "XA" || word == "XX")
        setColour(m_state.stroke, word == "XA" ? "Xa" : "Xx");
    else if (word == "*u")
        ++m_compounds;
    else if (word == "*U")
        return m_compounds == 0 || --m_compounds > 0 || (endObject() && cutOff());
    else if (word == "To") {
        m_builder.note("unsupported", QStringLiteral("text"));
        m_isInText = true;
    } else if (word == "Lb")
        beginLayer();
    else if (word == "Ln" && m_unnamed) {
        if (m_layers == kMostLayers)
            return m_builder.stopAt(static_cast<qint64>(kMostLayers) + 1,
                                    static_cast<qint64>(kMostLayers), QStringLiteral("layers"));
        if (const QByteArray* const name = lastText())
            m_unnamed->name = textFrom(*name);
        m_sorter.addLayer(*m_unnamed);
        m_unnamed.reset();
        m_openLayers.push_back(m_layers++);
    } else if (word == "LB") {
        if (!m_openLayers.empty())
            m_openLayers.pop_back();
    } else if (word == "Bb" && !m_isInGradient) {
        m_isInGradient = true;
        m_fillBefore = m_state.fill;
    } else if (word == "Bg") {
        m_state.fill.isPattern = true;
    } else if (word == "BB" && m_isInGradient) {
        m_isInGradient = false;
        m_state.fill = *std::exchange(m_fillBefore, std::nullopt);
        // 1 and 2 paint the line of the path too, and 2 closes it.
        const auto line = numbers(1);
        if (m_hasObject && line && line->front() != 0.0) {
            m_object.stroke = m_state.stroke;
            m_object.isDashed = m_state.isDashed;
            if (line->front() == 2.0)
                closeLast(m_object.subpaths);
        }
        return m_compounds > 0 || endObject();
    }
    return true;
}

bool Player::construct(char word) {
    const bool isCurve = word != 'm' && word != 'l' && word != 'L';
    const bool hasAll = word == 'c' || word == 'C';
    const auto values = numbers(!isCurve ? 2 : hasAll ? 6 : 4);
    if (!values || (word != 'm' && !m_position)) {
        m_isInvalid = true;
        return true;
    }
    const std::vector<double>& v = *values;
    const Vec2 end{v[v.size() - 2], v[v.size() - 1]};
    if (word == 'm') {
        if (++m_subpaths > kMostSubpaths)
            return m_builder.stopAt(m_subpaths, kMostSubpaths, QStringLiteral("parts of one path"));
        m_path.emplace_back();
        m_position = end;
        return true;
    }
    const Vec2 start = *std::exchange(m_position, end);
    if (++m_waiting > m_builder.segmentsLeft())
        return m_builder.stopAt(m_waiting, m_builder.segmentsLeft(), QStringLiteral("segments"));
    std::vector<Segment>& segments = m_path.back().segments;
    if (!isCurve) {
        segments.push_back(Segment::line(start * m_scale, end * m_scale));
        return true;
    }
    // One of the handles can be left out: "v" has none at its start and "y" none at its end.
    const bool isV = word == 'v' || word == 'V';
    const Vec2 first = isV ? start : Vec2{v[0], v[1]};
    const Vec2 second = hasAll ? Vec2{v[2], v[3]} : isV ? Vec2{v[0], v[1]} : end;
    segments.push_back(
        Segment::cubic(start * m_scale, first * m_scale, second * m_scale, end * m_scale));
    return true;
}

void Player::dropPath() {
    for (const pdf::Subpath& subpath : m_path)
        m_waiting -= static_cast<qint64>(subpath.segments.size());
    m_subpaths -= static_cast<qint64>(m_path.size());
    m_path.clear();
    m_position.reset();
    m_isInvalid = false;
    m_isMask = false;
}

void Player::closeLast(std::vector<pdf::Subpath>& subpaths) {
    if (subpaths.empty() || subpaths.back().closed)
        return;
    pdf::Subpath& last = subpaths.back();
    last.closed = true;
    if (last.segments.empty() || last.segments.front().start() == last.segments.back().end())
        return;
    ++m_waiting;
    last.segments.push_back(
        Segment::line(last.segments.back().end(), last.segments.front().start()));
}

// From here on, what is outside of the mask does not show. Always true.
bool Player::cutOff() {
    if (!m_compoundMask)
        return true;
    geom::Bounds box = *std::exchange(m_compoundMask, std::nullopt);
    if (m_clip) {
        box.min = {std::max(box.min.x, m_clip->min.x), std::max(box.min.y, m_clip->min.y)};
        box.max = {std::min(box.max.x, m_clip->max.x), std::min(box.max.y, m_clip->max.y)};
    }
    m_clip = box;
    return true;
}

bool Player::paint(Closing closing, bool fills, bool strokes) {
    if (m_path.empty() && !m_isInvalid) {
        m_isMask = false;
        return true;
    }
    if (m_isMask) {
        // What shows in any part of a compound one shows.
        geom::Bounds box = m_compoundMask.value_or(geom::Bounds{});
        for (const pdf::Subpath& subpath : m_path)
            for (const Segment& segment : subpath.segments)
                box.include(segment.bounds());
        m_compoundMask = box;
        if (m_compounds == 0)
            (void)cutOff();
        if (!fills && !strokes) {
            dropPath();
            return true;
        }
    }
    if (closing == Closing::Closed)
        closeLast(m_path);
    // The paths of a compound one are painted alike. Some can be without paint.
    if (fills && !m_object.fill)
        m_object.fill = m_state.fill;
    if (strokes && !m_object.stroke) {
        m_object.stroke = m_state.stroke;
        m_object.isDashed = m_state.isDashed;
    }
    for (pdf::Subpath& subpath : m_path)
        m_object.subpaths.push_back(std::move(subpath));
    m_path.clear();
    m_position.reset();
    m_isObjectInvalid = m_isObjectInvalid || std::exchange(m_isInvalid, false);
    m_isMask = false;
    m_hasObject = true;
    // The end of a gradient says whether there is a line too.
    return m_compounds > 0 || m_isInGradient || endObject();
}

bool Player::endObject() {
    if (!std::exchange(m_hasObject, false))
        return true;
    pdf::PaintedPath object = std::exchange(m_object, {});
    m_waiting = 0;
    m_subpaths = 0;
    if (std::exchange(m_isObjectInvalid, false)) {
        m_builder.note("invalid", QStringLiteral("path"));
        return true;
    }
    if (!object.stroke && !object.fill) {
        m_builder.note("invisible");
        return true;
    }
    if (!m_openLayers.empty())
        object.group = m_openLayers.back();
    if (m_clip) {
        geom::Bounds box;
        for (const pdf::Subpath& subpath : object.subpaths)
            for (const Segment& segment : subpath.segments)
                box.include(segment.bounds());
        object.isClipped = !box.empty() && (box.min.x < m_clip->min.x - geom::tol::kSamePoint ||
                                            box.min.y < m_clip->min.y - geom::tol::kSamePoint ||
                                            box.max.x > m_clip->max.x + geom::tol::kSamePoint ||
                                            box.max.y > m_clip->max.y + geom::tol::kSamePoint);
    }
    return m_sorter.add(std::move(object));
}

bool Player::finish() {
    m_compounds = 0;
    return endObject();
}

void Player::beginLayer() {
    // Whether it shows, whether as outlines, whether it can be changed, and more.
    const std::vector<double> flags = firstNumbers();
    m_unnamed = pdf::Group{};
    m_unnamed->visible = flags.empty() || flags[0] != 0.0;
    m_unnamed->locked = flags.size() > 2 && flags[2] == 0.0;
}

void Player::setColour(pdf::Paint& paint, const QByteArray& word) {
    const std::vector<double> values = firstNumbers();
    const std::span<const double> all(values);
    if (word == "p") {
        paint = {};
        paint.isPattern = true;
        return;
    }
    if (word == "g") {
        paint = pdf::ColourSpace::grey()->paint(all.first(std::min<std::size_t>(all.size(), 1)));
        return;
    }
    // Later versions put red, green and blue behind the four inks, or have only these.
    const bool hasLight = (word == "Xa" || word == "Xx") && (all.size() == 3 || all.size() >= 7);
    paint = hasLight
                ? pdf::ColourSpace::rgb()->paint(all.last(3))
                : pdf::ColourSpace::cmyk()->paint(all.first(std::min<std::size_t>(all.size(), 4)));
    if (word != "x" && word != "Xx")
        return;
    // An ink of its own: its colour, its name, and how much is missing to the full colour.
    if (const QByteArray* const name = lastText())
        paint.spot = textFrom(*name);
    const std::size_t at = values.size() + 1;
    const double missing =
        at < m_values.size() ? std::clamp(m_values[at].number().value_or(0.0), 0.0, 1.0) : 0.0;
    const auto paler = [&](auto part) {
        return static_cast<decltype(part)>(std::lround(part + (255 - part) * missing));
    };
    paint.colour = {paler(paint.colour.red), paler(paint.colour.green), paler(paint.colour.blue)};
}

// True if the file explains its words itself, so that Ghostscript can draw it.
bool hasPrograms(QByteArrayView head) {
    bool hasSome = false;
    Lines lines(head);
    while (const auto line = lines.next()) {
        // These have to come from somewhere else, whatever else is there.
        if (line->text.startsWith("%%IncludeProcSet") ||
            line->text.startsWith("%%IncludeResource: procset"))
            return false;
        if (line->text.startsWith("%%BeginProcSet") || line->text.startsWith("%%BeginResource"))
            hasSome = true;
        if (line->text.startsWith("%%EndProlog"))
            break;
    }
    return hasSome;
}

Imported failure(const char* code, const QString& message) {
    Imported result;
    result.error = FileError{QString::fromLatin1(code), message, {}};
    return result;
}

Imported readOnce(QByteArrayView text, const AiOptions& options, bool byColour, bool& hasLayers) {
    ImportBuilder builder(kTexts, options.mostObjects, options.mostSegments);
    if (options.millimetresPerUnit && *options.millimetresPerUnit != kPoint)
        builder.note("other_units", QStringLiteral("points (1/72 in)"));
    const Drawing drawing = drawingIn(text, builder);
    Player player(options, byColour, builder);
    if (std::ranges::all_of(drawing.parts, [&](QByteArrayView part) { return player.play(part); }))
        player.finish();
    if (drawing.isCutShort || player.endsInText())
        builder.note("cut_short");
    hasLayers = player.hasUsedLayers();
    Imported result = builder.take();
    // The one for objects on no layer.
    if (!byColour && !result.layers.empty() && result.layers.front().objects.empty())
        result.layers.erase(result.layers.begin());
    return result;
}

} // namespace

bool looksLikeOldAi(QByteArrayView file) {
    const QByteArrayView text = postScriptOf(file);
    if (!text.startsWith("%!"))
        return false;
    // The programs come before the drawing, and can be long.
    constexpr qsizetype kFarthest = 1 << 20;
    const QByteArrayView head = text.first(std::min(text.size(), kFarthest));
    bool isIllustrator = false;
    Lines lines(head);
    while (const auto line = lines.next()) {
        if (line->text.startsWith("%%Creator:") && line->text.contains("Adobe Illustrator"))
            isIllustrator = true;
        if (line->text.startsWith("%%EndComments") || !line->text.startsWith('%'))
            break;
    }
    return isIllustrator && !hasPrograms(head);
}

Imported readOldAi(QByteArrayView file, const AiOptions& options) {
    if (file.size() > options.mostBytes) {
        Imported result = failure(
            "limit", QStringLiteral("The file has more than %1 bytes.").arg(options.mostBytes));
        result.error->measured = file.size();
        result.error->allowed = options.mostBytes;
        return result;
    }
    if (!looksLikeOldAi(file))
        return failure("not_ai", QStringLiteral("This is not an old Illustrator file."));
    const QByteArrayView text = postScriptOf(file);
    bool hasLayers = false;
    Imported result = readOnce(text, options, options.layersByColour, hasLayers);
    // By colour if nothing is on a layer of the file.
    if (!result.error && !options.layersByColour && !hasLayers)
        result = readOnce(text, options, true, hasLayers);
    return result;
}

} // namespace hobel::io
