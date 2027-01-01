// SPDX-License-Identifier: EUPL-1.2
#include "text/outline.h"

#include "geom/boolean.h"
#include "geom/compare.h"
#include "geom/tolerance.h"
#include "geom/track.h"
#include "geom/transform.h"
#include "text/anchors.h"
#include "text/font_table.h"
#include "text/glyf.h"

#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QGlyphRun>
#include <QGuiApplication>
#include <QHash>
#include <QMutex>
#include <QPainterPath>
#include <QRawFont>
#include <QSet>
#include <QTextLayout>

#include <algorithm>
#include <array>
#include <atomic>
#include <clocale>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <tuple>

namespace hobel::text {

namespace {

// Which of the installed fonts is meant. A style that is not empty decides alone.
struct Face {
    QString family;
    QString style;
    int weight = 400;
    bool italic = false;
};

struct Font {
    QFont font; // at a pixel size of one em, so that positions are in units of the font
    double units = 0.0;
    bool hasPictures = false;
};

// How the letters are set, as multiples of em.
struct Setting {
    doc::TextAlign align = doc::TextAlign::Left;
    double letterSpacing = 0.0;
    std::optional<double> lineSpacing; // none: what the font asks for
};

// Fonts give their outlines in units of an em square. Read at a pixel size equal to
// that, without hinting, Qt hands them over unrounded. Smaller sizes round the
// points and the rounding adds up along a line of text.
QFont fontAt(const Face& face, int pixels) {
    // As a list, since QFont would split one name at its commas and take any of the parts.
    QFont font(QStringList{face.family});
    font.setPixelSize(pixels);
    if (face.style.isEmpty()) {
        font.setWeight(static_cast<QFont::Weight>(std::clamp(face.weight, 1, 1000)));
        font.setItalic(face.italic);
    } else {
        font.setStyleName(face.style);
    }
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setStyleStrategy(QFont::NoFontMerging);
    font.setKerning(true);
    return font;
}

// Letters moved apart are set one by one: "fi" as one unit would keep its two halves together
// and look like a gap left out. Joined forms that a script cannot do without, as lam with alef
// in Arabic, are another feature of the font ("rlig") and stay.
QFont setApart(QFont font, double letterSpacing) {
    if (!geom::isExactly(letterSpacing, 0.0)) {
        font.setFeature("liga", 0);
        font.setFeature("clig", 0);
    }
    return font;
}

doc::Error refusal(const char* code, QString message, QString hint, const char* argument) {
    return {QString::fromLatin1(code), std::move(message), std::move(hint),
            QString::fromLatin1(argument)};
}

// Where several makers have a family of the same name, Qt adds the maker to it, as in
// "C059 [UKWN]". Without one, any of them is meant.
bool isFamily(const QString& found, const QString& wanted) {
    if (found.compare(wanted, Qt::CaseInsensitive) == 0)
        return true;
    const qsizetype maker = found.endsWith(u']') ? found.lastIndexOf(QStringLiteral(" [")) : -1;
    return maker > 0 && found.first(maker).compare(wanted, Qt::CaseInsensitive) == 0;
}

QString stylesOf(const QString& family) {
    constexpr qsizetype kMostNamed = 24;
    // A family may have dozens of styles. Those named with the fewest words, such as
    // "Regular" and "Bold", are the ones most wanted.
    std::vector<std::tuple<qsizetype, int, QString>> styles;
    for (const QString& style : QFontDatabase::styles(family))
        styles.emplace_back(style.count(u' '), QFontDatabase::weight(family, style), style);
    std::sort(styles.begin(), styles.end());
    QStringList names;
    for (const auto& [spaces, weight, style] : styles)
        names << QStringLiteral("%1 (%2)").arg(style).arg(weight);
    const qsizetype more = names.size() - kMostNamed;
    QString all = names.first(std::min(names.size(), kMostNamed)).join(QStringLiteral(", "));
    if (more > 0)
        all += QStringLiteral(" and %1 more").arg(more);
    return QStringLiteral("Installed styles, with their weights: %1.").arg(all);
}

// Units per em. For a font of pictures QRawFont::unitsPerEm() gives another number, and 0
// once the outline of a letter was asked for, so the font's own table comes first. It holds
// the number in bytes 18 and 19, the high one first.
double unitsOf(const QRawFont& font) {
    const QByteArray head = font.fontTable("head");
    if (head.size() < 20)
        return font.unitsPerEm();
    return 256.0 * static_cast<unsigned char>(head[18]) + static_cast<unsigned char>(head[19]);
}

// The weights and widths a variable font has names for: the table "fvar".
struct NamedInstance {
    qsizetype name = 0; // its number in the table "name"
    bool isDefault = false;
};

std::vector<NamedInstance> instancesOf(const QRawFont& font) {
    const QByteArray table = font.fontTable("fvar");
    const qsizetype axes = numberIn(table, 4);
    const qsizetype axisCount = numberIn(table, 8);
    const qsizetype axisSize = numberIn(table, 10);
    const qsizetype count = numberIn(table, 12);
    const qsizetype size = numberIn(table, 14);
    std::vector<NamedInstance> result;
    for (qsizetype i = 0; i < count; ++i) {
        const qsizetype instance = axes + axisCount * axisSize + i * size;
        if (instance + 4 + 4 * axisCount > table.size())
            break;
        bool isDefault = true;
        for (qsizetype k = 0; k < axisCount; ++k)
            isDefault = isDefault && QByteArrayView(table).sliced(instance + 4 + 4 * k, 4) ==
                                         QByteArrayView(table).mid(axes + k * axisSize + 8, 4);
        result.push_back({numberIn(table, instance), isDefault});
    }
    return result;
}

// Whether a variable font is taken in another weight than this one. The system can say that it has
// taken a weight and yet draw the letters of another one: if the default has no name among the
// others. It has no name to tell then either.
bool isOtherWeight(const QRawFont& font, int weight) {
    if (!font.styleName().isEmpty())
        return false;
    const QByteArray table = font.fontTable("fvar");
    const qsizetype axes = numberIn(table, 4);
    const qsizetype axisCount = numberIn(table, 8);
    const qsizetype axisSize = numberIn(table, 10);
    for (qsizetype i = 0; i < axisCount; ++i)
        if (const qsizetype axis = axes + i * axisSize;
            QByteArrayView(table).mid(axis, 4) == QByteArrayView("wght"))
            return numberIn(table, axis + 8) != weight;
    return false;
}

// What a font calls itself. It can have several names: "DejaVu Sans", "Condensed" is
// "DejaVu Sans Condensed", "Book" as well, and each of them in several languages. The system finds
// it by all of them, but tells only one of the font it has taken: which one can depend on the
// language of the system.
class Names {
public:
    explicit Names(const QRawFont& font) {
        const std::vector<NamedInstance> instances = instancesOf(font);
        const QHash<qsizetype, QStringList> names = namesOf(font, instances);
        for (std::size_t i = 0; i < kKinds.size(); ++i)
            m_names[i] = {names.value(kKinds[i].first), names.value(kKinds[i].second)};
        if (instances.empty())
            return;

        // These are the names of the default weight of a variable font. One that is taken by
        // another name has only its own, in the family that all of them are in.
        const auto taken = std::ranges::find_if(instances, [&](const NamedInstance& instance) {
            return names.value(instance.name).contains(font.styleName());
        });
        const bool isKnown = taken != instances.end();
        const bool isDefault =
            isKnown ? taken->isDefault : std::ranges::any_of(m_names, [&](const Pair& pair) {
                return pair.styles.contains(font.styleName());
            });
        Pair own{m_names[1].families.isEmpty() ? m_names[0].families : m_names[1].families,
                 isKnown ? names.value(taken->name) : QStringList()};
        if (!isDefault)
            m_names = {};
        m_names.back() = std::move(own);
    }

    [[nodiscard]] bool has(const QString& family) const {
        return std::ranges::any_of(m_names,
                                   [&](const Pair& names) { return isOneOf(names, family); });
    }
    [[nodiscard]] bool has(const QString& family, const QString& style) const {
        return std::ranges::any_of(m_names, [&](const Pair& names) {
            // Some end with a space, which the system lists as it is or without.
            return isOneOf(names, family) &&
                   std::ranges::any_of(names.styles, [&](const QString& name) {
                       return name.trimmed() == style.trimmed();
                   });
        });
    }

    // Those of the same kinds as this one, and those of the others. Nothing if it is none of them.
    struct Families {
        QStringList alike;
        QStringList others;
    };
    [[nodiscard]] Families familiesBeside(const QString& family) const {
        Families all;
        for (const Pair& names : m_names)
            (isOneOf(names, family) ? all.alike : all.others) << names.families;
        return all.alike.isEmpty() ? Families{} : all;
    }

private:
    // Family and style by the numbers of their kinds: for programs that know four styles in a
    // family, for all others, and by weight, width and slope alone.
    static constexpr std::array<std::pair<qsizetype, qsizetype>, 3> kKinds{
        {{1, 2}, {16, 17}, {21, 22}}};
    struct Pair {
        QStringList families;
        QStringList styles;
    };

    // Of these kinds and of the instances, by their numbers.
    static QHash<qsizetype, QStringList> namesOf(const QRawFont& font,
                                                 const std::vector<NamedInstance>& instances) {
        QHash<qsizetype, QStringList> names;
        for (const auto& [family, style] : kKinds) {
            names.insert(family, {});
            names.insert(style, {});
        }
        for (const NamedInstance& instance : instances)
            names.insert(instance.name, {});
        const QByteArray table = font.fontTable("name");
        const qsizetype count = numberIn(table, 2);
        const qsizetype texts = numberIn(table, 4);
        for (qsizetype i = 0; i < count; ++i) {
            const qsizetype record = 6 + 12 * i;
            const qsizetype platform = numberIn(table, record);
            // Unicode and Windows write two bytes for each character, the high one first. Those of
            // the old Macintosh are in both as well.
            if (platform != 0 && platform != 3)
                continue;
            const auto known = names.find(numberIn(table, record + 6));
            if (known == names.end())
                continue;
            const QByteArrayView bytes = QByteArrayView(table).mid(
                texts + numberIn(table, record + 10), numberIn(table, record + 8));
            QString name;
            for (qsizetype k = 0; k + 1 < bytes.size(); k += 2)
                name += QChar(static_cast<char16_t>(numberIn(bytes, k)));
            *known << name;
        }
        return names;
    }

    static bool isOneOf(const Pair& names, const QString& family) {
        return std::ranges::any_of(names.families,
                                   [&](const QString& name) { return isFamily(family, name); });
    }

    // By these kinds, and at last the names of a weight of a variable font.
    std::array<Pair, kKinds.size() + 1> m_names;
};

// The family in the list that has this as another of its names, for example in another language.
// Not every system looks for one by itself, and those take some other font then. Reads only one
// font of each family, so the name that a single weight has for itself is not found.
std::optional<QString> familyNamed([[maybe_unused]] const QString& name) {
#if defined(Q_OS_WIN) || defined(Q_OS_DARWIN)
    // The list of families stays the same if a font takes the place of another one.
    static std::atomic<int> changes = 0;
    [[maybe_unused]] static const auto connection = QObject::connect(
        qGuiApp, &QGuiApplication::fontDatabaseChanged, qGuiApp, [] { ++changes; },
        Qt::DirectConnection);
    static QMutex mutex;
    static QStringList known;
    static int seen = 0;
    // Empty for a name that several have. A weight with a family of its own often also has the name
    // of the family that the others are in. That is a name of the others in the first place.
    static std::array<QHash<QString, QString>, 2> listed;
    const int now = changes;
    const QStringList families = QFontDatabase::families();
    if (families.contains(name, Qt::CaseInsensitive))
        return std::nullopt;
    const QMutexLocker lock(&mutex);
    if (families != known || now != seen) {
        listed = {};
        for (const QString& family : families) {
            const QRawFont font = QRawFont::fromFont(fontAt({family, {}, QFont::Normal}, 1000));
            // None if it is a font that only stands for this one.
            const auto [alike, others] = Names(font).familiesBeside(family);
            for (const auto& [names, into] :
                 {std::tie(alike, listed.front()), std::tie(others, listed.back())})
                for (const QString& other : names) {
                    const auto at = into.tryEmplace(other.toCaseFolded(), family);
                    if (!at.inserted && *at.iterator != family)
                        at.iterator->clear();
                }
        }
        known = families;
        seen = now;
    }
    const QString key = name.toCaseFolded();
    const auto& in = listed.front().contains(key) ? listed.front() : listed.back();
    const QString found = in.value(key);
    return found.isEmpty() ? std::nullopt : std::optional(found);
#else
    return std::nullopt;
#endif
}

// The same font by the names the system lists, for one it knows by others. Nothing if it is not
// installed. The weight and the slant are not looked at.
std::optional<Face> asListed(const Face& face) {
    const QFont font = fontAt(face, 1000);
    const QFontInfo info(font);
    const Names names(QRawFont::fromFont(font));
    const bool isFound = isFamily(info.family(), face.family) || names.has(face.family);
    Face listed = face;
    listed.family = info.family();
    if (!isFound)
        if (const auto family = familyNamed(face.family)) {
            listed.family = *family;
            return asListed(listed);
        }
    if (face.style.isEmpty())
        return isFound ? std::optional(listed) : std::nullopt;
    const QStringList styles = QFontDatabase::styles(listed.family);
    listed.style = info.styleName();
    // It can repeat the name that was asked for, even if its list has another one.
    if (isFound && (listed.style == face.style || names.has(face.family, face.style)) &&
        styles.contains(listed.style))
        return listed;
    // The system does not look for a style by its other names and has taken some other one. One
    // weight can even have a family name of its own, which that other one does not have.
    for (const QString& style : styles) {
        listed.style = style;
        if (Names(QRawFont::fromFont(fontAt(listed, 1000))).has(face.family, face.style))
            return listed;
    }
    return std::nullopt;
}

// The one style that the system lists with this weight and slant. Empty if there is none, or if
// there are several, as with fonts that come in several widths: which one is wanted is not known.
QString onlyStyleFor(const QString& family, int weight, bool isItalic) {
    QString only;
    for (const QString& style : QFontDatabase::styles(family)) {
        // QFontDatabase::italic() does not count the oblique ones.
        if (QFontDatabase::weight(family, style) != weight ||
            (QFontDatabase::font(family, style, 10).style() != QFont::StyleNormal) != isItalic)
            continue;
        if (!only.isEmpty())
            return {};
        only = style;
    }
    return only;
}

// At the size of its own units, or nothing if it cannot be read.
std::optional<Font> fontOf(const QRawFont& probe, QFont font) {
    const double units = probe.isValid() ? unitsOf(probe) : 0.0;
    // Pixel sizes are whole numbers. Fonts use 1000 or 2048 units, or other
    // whole numbers, so nothing is lost.
    if (!(units >= 1.0 && units <= std::numeric_limits<int>::max()))
        return std::nullopt;
    font.setPixelSize(static_cast<int>(std::lround(units)));
    return Font{font, units,
                !probe.fontTable("CBDT").isEmpty() || !probe.fontTable("sbix").isEmpty()};
}

// The refusals name the family as it was asked for, which can be another name of the one in `face`.
doc::Result<Font> find(const Face& face, const QString& called) {
    const auto unreadable = [&] {
        return refusal("font_not_found",
                       QStringLiteral("The font \"%1\" cannot be read.").arg(called),
                       QStringLiteral("Choose an installed font."), "family");
    };
    const QFont asked = fontAt(face, 1000);
    const QRawFont probe = QRawFont::fromFont(asked);
    const auto taken = fontOf(probe, asked);
    if (!taken)
        return unreadable();

    // QFontInfo::exactMatch() is no help: it wants the weight to fit even if a style name
    // was given, and the maker to be part of the family.
    const QFontInfo info(taken->font);
    const Names names(probe);
    const auto byOtherNames = [&]() -> std::optional<Font> {
        const auto listed = asListed(face);
        if (!listed)
            return std::nullopt;
        const QFont other = fontAt(*listed, 1000);
        return fontOf(QRawFont::fromFont(other), other);
    };
    if (!isFamily(info.family(), face.family) && !names.has(face.family)) {
        if (!face.style.isEmpty())
            if (const auto found = byOtherNames())
                return *found;
        if (const auto family = familyNamed(face.family)) {
            Face other = face;
            other.family = *family;
            return find(other, called);
        }
        return refusal("font_not_found",
                       QStringLiteral("The font \"%1\" is not installed.").arg(called),
                       QStringLiteral("Choose an installed font. The system would take \"%1\" "
                                      "instead.")
                           .arg(info.family()),
                       "family");
    }
    if (!face.style.isEmpty()) {
        if (info.styleName() != face.style && !names.has(face.family, face.style)) {
            if (const auto found = byOtherNames())
                return *found;
            return refusal(
                "font_not_found",
                QStringLiteral("The font \"%1\" has no style \"%2\".").arg(called, face.style),
                stylesOf(info.family()), "style");
        }
        return *taken;
    }
    const bool isItalic = info.style() != QFont::StyleNormal;
    if (info.weight() == face.weight && isItalic == face.italic &&
        !isOtherWeight(probe, face.weight))
        return *taken;
    // The system can take another weight than the one it lists, where a family has a name that its
    // font gives only for older programs.
    if (const QString style = onlyStyleFor(info.family(), face.weight, face.italic);
        !style.isEmpty())
        if (const auto listed = find({info.family(), style, face.weight, face.italic}, called))
            return listed.value();
    if (info.weight() != face.weight)
        return refusal(
            "font_not_found",
            QStringLiteral("The font \"%1\" has no weight %2.").arg(called).arg(face.weight),
            stylesOf(info.family()), "weight");
    if (isItalic != face.italic)
        return refusal("font_not_found",
                       face.italic ? QStringLiteral("The font \"%1\" has no italic of weight %2.")
                                         .arg(called)
                                         .arg(face.weight)
                                   : QStringLiteral("The font \"%1\" has weight %2 only as italic.")
                                         .arg(called)
                                         .arg(face.weight),
                       stylesOf(info.family()), "italic");
    return refusal(
        "font_not_found",
        QStringLiteral("Weight %1 of the font \"%2\" cannot be drawn.")
            .arg(face.weight)
            .arg(called),
        QStringLiteral("The system lists it, but has only the letters of another weight. "
                       "Choose another weight or font."),
        "weight");
}

// Characters that only say how their neighbours are set: the format characters without the
// signs that enclose a number, which are drawn, and with the grapheme joiner and the
// variation selectors.
bool isInvisible(char32_t c) {
    const bool isDrawn = (c >= 0x0600 && c <= 0x0605) || c == 0x06DD || c == 0x070F ||
                         c == 0x0890 || c == 0x0891 || c == 0x08E2 || c == 0x110BD || c == 0x110CD;
    return (QChar::category(c) == QChar::Other_Format && !isDrawn) || c == 0x034F ||
           (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xE0100 && c <= 0xE01EF);
}

bool isBlank(char32_t c) {
    return QChar::isSpace(c) || isInvisible(c);
}

QString nameOf(QStringView letter) {
    QString name;
    for (const char32_t c : letter.toUcs4()) {
        if (isInvisible(c))
            continue;
        if (QChar::isSpace(c) || !QChar::isPrint(c))
            name +=
                QStringLiteral("U+%1").arg(static_cast<uint>(c), 4, 16, QLatin1Char('0')).toUpper();
        else
            name += QString::fromUcs4(&c, 1);
    }
    return name;
}

// Nothing a font could set, and a line separator would start a line that LF does not.
std::optional<doc::Error> controlCharacter(const QString& text) {
    // Qt would draw a sign for something unknown, if the font has one.
    if (!text.isValidUtf16())
        return refusal("invalid_format",
                       QStringLiteral("The text contains half a character (a lone surrogate)."), {},
                       "text");
    for (const QChar c : text) {
        const QChar::Category category = c.category();
        if (c == u'\n' || (category != QChar::Other_Control && category != QChar::Separator_Line &&
                           category != QChar::Separator_Paragraph))
            continue;
        return refusal("invalid_format",
                       QStringLiteral("The text contains the control character %1.")
                           .arg(nameOf(QStringView(&c, 1))),
                       QStringLiteral("Separate lines with LF alone, and use spaces for a tab."),
                       "text");
    }
    return std::nullopt;
}

// One line of text as Qt sets it, in units of the font, from x = 0 to the right.
class Line {
public:
    Line(const QString& text, const QFont& font) : m_text(shown(text)), m_layout(m_text, font) {
        QTextOption option;
        option.setWrapMode(QTextOption::NoWrap);
        m_layout.setTextOption(option);
        m_layout.beginLayout();
        m_line = m_layout.createLine();
        m_line.setNumColumns(std::numeric_limits<int>::max());
        m_line.setPosition({0.0, 0.0});
        m_layout.endLayout();
        m_runs = m_line.glyphRuns(-1, -1, kEverything);
        for (const QGlyphRun& run : m_runs)
            for (const qsizetype start : run.stringIndexes())
                m_starts.push_back(start);
        std::sort(m_starts.begin(), m_starts.end());
        m_starts.erase(std::unique(m_starts.begin(), m_starts.end()), m_starts.end());
        findAccented();
    }

    const QList<QGlyphRun>& runs() const { return m_runs; }
    double baseline() const { return m_line.ascent(); }
    // Of the pen, without the overhang of the last glyph that naturalTextWidth() adds, so
    // that the next text can start there.
    double advance() const { return m_line.horizontalAdvance(); }

    // As the font gives them, without kerning, and whichever way each letter is read.
    double summedAdvances() const {
        double sum = 0.0;
        for (const QGlyphRun& run : m_runs)
            for (const QPointF& advance : run.rawFont().advancesForGlyphIndexes(run.glyphIndexes()))
                sum += std::abs(advance.x());
        return sum;
    }

    // What the font sets as one unit, with its accents: the glyphs of a letter all have
    // the index of its first character.
    std::size_t letterAt(qsizetype start) const {
        return static_cast<std::size_t>(std::lower_bound(m_starts.begin(), m_starts.end(), start) -
                                        m_starts.begin());
    }
    std::size_t letters() const { return m_starts.size(); }
    // The first of the letters that carry each other's accents. A sign that nobody sees parts the
    // accent behind it from its letter, but the font still places it there.
    QList<qsizetype> accentedAt(const QList<qsizetype>& starts) const {
        QList<qsizetype> all;
        for (const qsizetype start : starts)
            all << static_cast<qsizetype>(m_accented[letterAt(start)]);
        return all;
    }
    QStringView letter(std::size_t which) const {
        return QStringView(m_text).sliced(m_starts[which], sizeOf(which));
    }

    struct Place {
        double left = 0.0;
        double advance = 0.0;
        std::size_t letter = 0;
        std::size_t letters = 1;  // from that one on, which stay together
        bool isInvisible = false; // and without an advance
    };
    // The letters from left to right, whichever way each is read. Nothing if they do not
    // cover the line without a gap, or nobody wants them any more.
    std::optional<std::vector<Place>> places(const GoesOn& goesOn) const {
        std::vector<Place> all;
        for (std::size_t i = 0; i < letters(); ++i) {
            // Qt looks through the whole line for each of them.
            if (!goesOn())
                return std::nullopt;
            // The rectangle of a run that the layout makes covers the advances, kerning
            // included. Cursor positions would not do: where the direction changes they
            // belong to the neighbour.
            const auto runs = m_line.glyphRuns(static_cast<int>(m_starts[i]),
                                               static_cast<int>(sizeOf(i)), kEverything);
            if (runs.isEmpty())
                return std::nullopt;
            QRectF box = runs.front().boundingRect();
            for (const QGlyphRun& run : runs) {
                const QRectF more = run.boundingRect();
                const double right = std::max(box.right(), more.right());
                box.setLeft(std::min(box.left(), more.left()));
                box.setRight(right);
            }
            all.push_back({box.left(), box.width(), i});
        }
        joinAccented(all);
        std::sort(all.begin(), all.end(), [](const Place& a, const Place& b) {
            return std::pair(a.left, a.advance) < std::pair(b.left, b.advance);
        });
        double end = 0.0;
        for (const Place& place : all) {
            // Those without a width can stand within letters that move as one.
            if (geom::isExactly(place.advance, 0.0) && place.left < end)
                continue;
            if (geom::isExactlyAtMost(kUnit, std::abs(place.left - end)))
                return std::nullopt;
            end = place.left + place.advance;
        }
        if (geom::isExactlyAtMost(kUnit, std::abs(end - advance())))
            return std::nullopt;
        for (Place& place : all) {
            const auto characters = letter(place.letter).toUcs4();
            place.isInvisible = place.letters == 1 && geom::isExactly(place.advance, 0.0) &&
                                std::all_of(characters.begin(), characters.end(),
                                            [](char32_t c) { return isInvisible(c); });
        }
        return all;
    }

private:
    // A soft hyphen shows only where a line ends. Qt 6.11 leaves out the others, and then numbers
    // the letters behind them as if they were not in the text either.
    static QString shown(QString text) {
        constexpr QChar kSoftHyphen(0xAD);
        const bool isLast = text.endsWith(kSoftHyphen);
        text.remove(kSoftHyphen);
        return isLast ? text + kSoftHyphen : text;
    }

    // Fonts say nothing finer than one unit.
    static constexpr double kUnit = 1.0;

    static constexpr QTextLayout::GlyphRunRetrievalFlags kEverything =
        QTextLayout::RetrieveGlyphIndexes | QTextLayout::RetrieveGlyphPositions |
        QTextLayout::RetrieveStringIndexes;

    qsizetype sizeOf(std::size_t which) const {
        return (which + 1 < m_starts.size() ? m_starts[which + 1] : m_text.size()) -
               m_starts[which];
    }

    // Letters that carry each other's accents move as one. Only where the direction changes between
    // them can others stand in between, and then each moves alone.
    void joinAccented(std::vector<Place>& all) const {
        std::vector<Place> joined;
        for (std::size_t first = 0, end = 0; first < all.size(); first = end) {
            Place whole = all[first];
            double sum = 0.0;
            for (; end < all.size() && m_accented[end] == m_accented[first]; ++end) {
                const double right =
                    std::max(whole.left + whole.advance, all[end].left + all[end].advance);
                whole.left = std::min(whole.left, all[end].left);
                whole.advance = right - whole.left;
                sum += all[end].advance;
            }
            whole.letters = end - first;
            if (geom::isExactlyLess(std::abs(whole.advance - sum), kUnit))
                joined.push_back(whole);
            else
                joined.insert(joined.end(), all.begin() + static_cast<std::ptrdiff_t>(first),
                              all.begin() + static_cast<std::ptrdiff_t>(end));
        }
        all = std::move(joined);
    }

    void findAccented() {
        std::size_t last = 0; // that is more than signs that nobody sees
        for (std::size_t i = 0; i < letters(); ++i) {
            m_accented.push_back(i);
            const auto characters = letter(i).toUcs4();
            const auto seen = std::find_if_not(characters.begin(), characters.end(),
                                               [](char32_t c) { return isInvisible(c); });
            if (seen == characters.end())
                continue;
            if (QChar::isMark(*seen))
                std::fill(m_accented.begin() + static_cast<std::ptrdiff_t>(last), m_accented.end(),
                          m_accented[last]);
            last = i;
        }
    }

    QString m_text;
    QTextLayout m_layout;
    QTextLine m_line;
    QList<QGlyphRun> m_runs;
    std::vector<qsizetype> m_starts;
    std::vector<std::size_t> m_accented; // for each letter
};

class Converter {
public:
    // Qt closes every contour of a glyph with a line back to its start, so the
    // builder adds none. Lines of zero length are left to the union, which drops
    // everything shorter than the tolerance.
    // One builder for each contour, from its move to the next: an optional builder
    // reused across contours made GCC 15 at -O3 report its storage as maybe
    // uninitialized (M1-18).
    // place: from the units of the path, with y down, to mm with y up.
    bool add(const QPainterPath& path, const geom::Transform& place) {
        m_place = place;
        const int count = path.elementCount();
        int i = 0;
        while (i < count) {
            const QPainterPath::Element start = path.elementAt(i);
            if (start.type != QPainterPath::MoveToElement)
                return false;
            geom::ContourBuilder builder(point(start));
            bool any = false;
            for (++i; i < count; ++i) {
                const QPainterPath::Element e = path.elementAt(i);
                if (e.type == QPainterPath::MoveToElement)
                    break;
                if (e.type == QPainterPath::LineToElement) {
                    builder.lineTo(point(e));
                } else if (e.type == QPainterPath::CurveToElement && i + 2 < count) {
                    builder.cubicTo(point(e), point(path.elementAt(i + 1)),
                                    point(path.elementAt(i + 2)));
                    i += 2;
                } else {
                    return false;
                }
                any = true;
            }
            if (any) {
                std::optional<geom::Contour> contour = builder.close();
                if (!contour)
                    return false;
                m_edges += contour->segments().size();
                m_contours.push_back(*std::move(contour));
            }
        }
        return true;
    }

    std::vector<geom::Contour> take() { return std::move(m_contours); }
    std::size_t edges() const { return m_edges; }

private:
    geom::Vec2 point(QPointF p) const { return m_place(geom::Vec2{p.x(), p.y()}); }

    geom::Transform m_place;
    std::vector<geom::Contour> m_contours;
    std::size_t m_edges = 0;
};

// How far every letter of a line moves, and the range their advances then cover.
struct Spread {
    std::vector<double> shifts;
    double left = 0.0;
    double right = 0.0;
    // Of the advance of every letter once it moved. Only if asked for.
    std::vector<double> middles = {};
};

std::optional<Spread> spread(const Line& line, double gap, const GoesOn& goesOn,
                             bool withMiddles = false) {
    Spread result{std::vector<double>(line.letters(), 0.0), 0.0, line.advance()};
    if (geom::isExactly(gap, 0.0) && !withMiddles)
        return result;
    const auto places = line.places(goesOn);
    if (!places)
        return std::nullopt;
    if (withMiddles)
        result.middles.assign(line.letters(), 0.0);
    double shift = 0.0;
    bool isFirst = true;
    for (const Line::Place& place : *places) {
        const auto setAll = [&](std::vector<double>& values, double value) {
            std::fill_n(values.begin() + static_cast<std::ptrdiff_t>(place.letter), place.letters,
                        value);
        };
        if (withMiddles)
            setAll(result.middles, place.left + shift + place.advance / 2.0);
        // One that only says how its neighbours are set gets no gap of its own.
        if (place.isInvisible)
            continue;
        const double left = place.left + shift;
        const double right = left + place.advance;
        // With a gap below zero the last letter can be the leftmost.
        if (!geom::isExactly(gap, 0.0)) {
            result.left = isFirst ? left : std::min(result.left, left);
            result.right = isFirst ? right : std::max(result.right, right);
        }
        isFirst = false;
        setAll(result.shifts, shift);
        shift += gap;
    }
    return result;
}

double startOf(const Spread& line, doc::TextAlign align) {
    switch (align) {
    case doc::TextAlign::Left:
        return line.left;
    case doc::TextAlign::Center:
        return (line.left + line.right) / 2.0;
    case doc::TextAlign::Right:
        return line.right;
    }
    return line.left;
}

doc::Result<Font> fontFor(const QString& text, const Face& face) {
    if (!qobject_cast<const QGuiApplication*>(QCoreApplication::instance()))
        return refusal("internal_error", QStringLiteral("Fonts need a QGuiApplication."), {},
                       "family");
    if (const auto error = controlCharacter(text))
        return *error;
    return find(face, face.family);
}

// So that uniting the letters takes less than 2 GB. The longest text of ornate letters that do not
// touch has about half as many.
constexpr std::size_t kMostPieces = 2000000;

// In mm. From here on the numbers may be too coarse to unite letters, whatever the font is.
constexpr double kFar = 1e8;

// Qt shapes at most 4096 units of UTF-16 at once. It cuts a longer line without looking: a letter
// of two units breaks into two signs for unknown letters, accents leave their letters, and kerning
// stops there.
constexpr qsizetype kLongestLine = 4096;
// It counts in 64ths of a unit of the font with 32 bits, and what lies beyond comes out at the
// other end. Half of that leaves room for the kerning.
constexpr double kWidestLine = double(1 << 24);

doc::Error tooLongLine(const QString& line, const QString& message) {
    qsizetype shown = std::min<qsizetype>(line.size(), 24);
    if (line.at(shown - 1).isHighSurrogate())
        --shown;
    return refusal("out_of_range", message.arg(line.first(shown)),
                   QStringLiteral("Break it into several texts, or into lines where a text can "
                                  "have them."),
                   "text");
}

// Before the line is shaped.
std::optional<doc::Error> tooManyIn(const QString& line) {
    if (line.size() <= kLongestLine)
        return std::nullopt;
    return tooLongLine(line,
                       QStringLiteral("The line that begins with \"%2\" is too long. A line can "
                                      "have at most %1 characters, and rare ones count twice.")
                           .arg(kLongestLine));
}

doc::Error tooWide(const QString& line) {
    return tooLongLine(
        line, QStringLiteral("The line that begins with \"%1\" is too long for this font."));
}

doc::Error cancelled() {
    return refusal("cancelled", QStringLiteral("The letters were not finished."), {}, "text");
}

// A glyph, and where it goes.
struct Placed {
    quint32 glyph = 0;
    geom::Transform place;

    friend bool operator==(const Placed&, const Placed&) = default;
    friend std::size_t qHash(const Placed& placed, std::size_t seed = 0) {
        const geom::Transform& t = placed.place;
        return qHashMulti(seed, placed.glyph, t.a, t.b, t.c, t.d, t.e, t.f);
    }
};

// Collects the letters of a text line by line.
class Letters {
public:
    Letters(const Face& face, const Font& font) : m_family(face.family), m_font(font) {}

    doc::Error failed(const char* message) const {
        return refusal("outline_failed", QString::fromLatin1(message).arg(m_family),
                       QStringLiteral("Choose another font."), "family");
    }
    doc::Error inseparable() const {
        return failed("The letters of the font \"%1\" cannot be told apart to space them.");
    }

    // placeOf(letter, pen) says where a glyph goes, as Converter::add() wants it. The pen is where
    // Qt sets the glyph, from the start of the line and above its baseline.
    template <typename PlaceOf>
    std::optional<doc::Error> add(const Line& line, const PlaceOf& placeOf, const GoesOn& goesOn) {
        for (const QGlyphRun& run : line.runs()) {
            const QRawFont raw = run.rawFont();
            const auto glyphs = run.glyphIndexes();
            const auto starts = run.stringIndexes();
            // Spaced text has a run for every letter, and the table can be large.
            if (!m_anchors || raw != m_tablesOf) {
                m_anchors.emplace(raw.fontTable("GPOS"));
                m_drawn.emplace(GlyfTables::of(raw));
                m_tablesOf = raw;
            }
            const auto positions =
                m_anchors->setRight(glyphs, line.accentedAt(starts), run.positions());
            for (qsizetype i = 0; i < glyphs.size(); ++i) {
                if (!goesOn())
                    return cancelled();
                const std::size_t which = line.letterAt(starts[i]);
                const QStringView letter = line.letter(which);
                // Without font merging a letter the font lacks becomes glyph 0, the box.
                if (glyphs[i] == 0) {
                    if (const QString name = nameOf(letter);
                        !name.isEmpty() && !m_missing.contains(name))
                        m_missing << name;
                    continue;
                }
                const auto drawn = m_drawn->path(glyphs[i]);
                const QPainterPath path = drawn ? *drawn : raw.pathForGlyph(glyphs[i]);
                if (path.isEmpty() && m_font.hasPictures) {
                    const auto characters = letter.toUcs4();
                    if (!std::all_of(characters.begin(), characters.end(), isBlank))
                        return failed("The font \"%1\" has pictures instead of outlines.");
                }
                const geom::Vec2 pen{positions[i].x(), line.baseline() - positions[i].y()};
                const geom::Transform place = placeOf(which, pen);
                // Many accents on one letter all lie on the same place. That looks like one of
                // them, but uniting them takes time with the square of their number.
                if (m_placed.contains({glyphs[i], place}))
                    continue;
                m_placed.insert({glyphs[i], place});
                if (!m_converter.add(path, place))
                    return failed("A letter of the font \"%1\" has an unusable outline.");
                // united() would refuse them too, but only once all of them are in memory.
                if (m_converter.edges() > kMostPieces)
                    return refusal("limit",
                                   QStringLiteral("The outlines of these letters have too many "
                                                  "points to be united."),
                                   QStringLiteral("Draw the text in several parts, or choose a "
                                                  "simpler font."),
                                   "text");
            }
        }
        return std::nullopt;
    }

    std::optional<doc::Error> missing() const {
        if (m_missing.isEmpty())
            return std::nullopt;
        return refusal("letters_missing",
                       QStringLiteral("The font \"%1\" has no %2.")
                           .arg(m_family, m_missing.join(QStringLiteral(", "))),
                       QStringLiteral("Choose a font that has these letters."), "text");
    }

    // Fonts fill by winding number. Contours of one letter, such as an ogonek on its
    // letter, and letters set close together may overlap. farBy is the argument that puts them
    // far away, if they are.
    doc::Result<std::vector<geom::Contour>> united(const GoesOn& goesOn, const char* farBy) {
        geom::PartsLimit limit{kMostPieces, kMostPieces};
        const geom::Region letters{m_converter.take(), geom::FillRule::NonZero};
        std::optional<std::vector<geom::Contour>> all =
            geom::mergeOverlaps(letters, [&](double) { return goesOn(); }, &limit);
        if (limit.isExceeded)
            return refusal("limit",
                           QStringLiteral("The letters cross each other too often to be united."),
                           QStringLiteral("Take more space between lines and letters, or draw "
                                          "the text in several parts."),
                           "text");
        if (!goesOn())
            return cancelled();
        const bool isFar = std::ranges::any_of(letters.contours, [](const geom::Contour& contour) {
            const geom::Bounds box = contour.bounds();
            return std::max({-box.min.x, -box.min.y, box.max.x, box.max.y}) > kFar;
        });
        if (!all && isFar)
            return refusal(
                "out_of_range",
                QStringLiteral("The letters are too far away or too large to be united."),
                QStringLiteral("Stay within %1 mm.").arg(kFar, 0, 'f', 0), farBy);
        if (!all)
            return refusal(
                "outline_failed",
                QStringLiteral("The letters of the font \"%1\" could not be united.").arg(m_family),
                QStringLiteral("Try another font or size."), "family");
        return *std::move(all);
    }

private:
    QString m_family;
    QRawFont m_tablesOf;
    std::optional<Anchors> m_anchors;
    std::optional<GlyfOutlines> m_drawn;
    const Font& m_font;
    Converter m_converter;
    QSet<Placed> m_placed;
    QStringList m_missing;
};

doc::Result<Outline> outlineAs(const QString& text, const Face& face, double size,
                               const Setting& setting, const GoesOn& goesOn) {
    const auto found = fontFor(text, face);
    if (!found)
        return found.error();
    const Font& font = found.value();
    const double scale = size / font.units;
    const double step = setting.lineSpacing ? *setting.lineSpacing * size
                                            : QFontMetricsF(font.font).lineSpacing() * scale;
    Letters letters(face, font);
    const QFont set = setApart(font.font, setting.letterSpacing);
    double width = 0.0;
    int number = 0;
    // One layout for each, as every line has a reading direction of its own.
    for (const QString& content : text.split(u'\n')) {
        if (!goesOn())
            return cancelled();
        const double baseline = -step * number++;
        if (auto error = tooManyIn(content))
            return *std::move(error);
        const Line line(content, set);
        if (line.summedAdvances() > kWidestLine)
            return tooWide(content);
        const auto spaced = spread(line, setting.letterSpacing * font.units, goesOn);
        if (!spaced)
            return goesOn() ? letters.inseparable() : cancelled();
        width = std::max(width, spaced->right - spaced->left);
        const double start = startOf(*spaced, setting.align);
        const auto placeOf = [&](std::size_t letter, geom::Vec2 pen) {
            return geom::Transform{scale,
                                   0.0,
                                   0.0,
                                   -scale,
                                   (pen.x + spaced->shifts[letter] - start) * scale,
                                   baseline + pen.y * scale};
        };
        if (const auto error = letters.add(line, placeOf, goesOn))
            return *error;
    }
    if (const auto error = letters.missing())
        return *error;
    auto united = letters.united(goesOn, "em");
    if (!united)
        return united.error();
    return Outline{std::move(united).value(), width * scale};
}

// Where on the reading curve a text of this width begins.
double beginOn(const geom::Contour& curve, double length, double width,
               const doc::CurveTextShape& shape) {
    const double end = curve.closed() ? 0.0 : length;
    switch (shape.align) {
    case doc::TextAlign::Left:
        return shape.offset;
    case doc::TextAlign::Center:
        return end / 2.0 + shape.offset - width / 2.0;
    case doc::TextAlign::Right:
        return end + shape.offset - width;
    }
    return shape.offset;
}

std::optional<doc::Error> tooLong(bool isClosed, double length, double width, double begin) {
    const double before = std::max(0.0, -begin);
    const double after = std::max(0.0, begin + width - length);
    const double most = geom::tol::kLength;
    if (isClosed ? geom::isAtMost(width, length, most)
                 : geom::isNothing(before, most) && geom::isNothing(after, most))
        return std::nullopt;
    const auto rounded = [](double value) { return QString::number(value, 'f', 2); };
    doc::Error error =
        refusal("text_too_long",
                geom::isMore(width, length, most)
                    ? QStringLiteral("The text is %1 mm long and the curve only %2 mm.")
                          .arg(rounded(width), rounded(length))
                    : QStringLiteral("The text reaches %1 mm beyond an end of the curve.")
                          .arg(rounded(std::max(before, after))),
                geom::isMore(width, length, most)
                    ? QStringLiteral("Take a smaller em or letter_spacing, or a longer curve.")
                    : QStringLiteral("Choose another offset or align."),
                geom::isMore(width, length, most) ? "em" : "offset");
    error.data = {{QStringLiteral("width"), width}, {QStringLiteral("length"), length}};
    if (!isClosed) {
        error.data[QStringLiteral("before")] = before;
        error.data[QStringLiteral("after")] = after;
    }
    return error;
}

bool isSize(double size) {
    return size > 0.0 && std::isfinite(size);
}

doc::Error badSize(double size, const char* argument) {
    return refusal("out_of_range",
                   QStringLiteral("The text size %1 is not a positive number.")
                       .arg(QString::number(size, 'g', 17)),
                   QStringLiteral("Give the height of the em square in mm."), argument);
}

} // namespace

FontName installedFont(const FontName& wanted, int weight, bool isItalic) {
    const auto listed = asListed({wanted.family, wanted.style, weight, isItalic});
    return listed ? FontName{listed->family, listed->style} : FontName{};
}

void forgetLanguage() {
    // The library that chooses the letters asks for the language once, when it is first used, and
    // stays with the answer.
    const char* const now = std::setlocale(LC_CTYPE, nullptr);
    const std::string before = now ? now : "C";
    std::setlocale(LC_CTYPE, "C");
    QTextLayout first(QStringLiteral("a"));
    first.beginLayout();
    first.createLine();
    first.endLayout();
    std::setlocale(LC_CTYPE, before.c_str());
}

doc::Result<Outline> outline(const QString& text, const Style& style) {
    if (!isSize(style.size))
        return badSize(style.size, "size");
    return outlineAs(text, {style.family, {}, style.bold ? 700 : 400, style.italic}, style.size, {},
                     toTheEnd);
}

doc::Result<std::vector<geom::Contour>> outlineOf(const doc::TextShape& shape,
                                                  const GoesOn& goesOn) {
    if (!isSize(shape.em))
        return badSize(shape.em, "em");
    auto made = outlineAs(shape.text, {shape.family, shape.style, shape.weight, shape.italic},
                          shape.em, {shape.align, shape.letterSpacing, shape.lineSpacing}, goesOn);
    if (!made)
        return made.error();
    return std::move(made).value().contours;
}

doc::Result<std::vector<geom::Contour>> outlineAlong(const doc::CurveTextShape& shape,
                                                     const GoesOn& goesOn) {
    if (!isSize(shape.em))
        return badSize(shape.em, "em");
    if (shape.text.contains(u'\n'))
        return refusal("invalid_format", QStringLiteral("Text along a curve has only one line."),
                       {}, "text");
    const Face face{shape.family, shape.style, shape.weight, shape.italic};
    const auto found = fontFor(shape.text, face);
    if (!found)
        return found.error();
    const Font& font = found.value();
    const double scale = shape.em / font.units;
    Letters letters(face, font);
    if (auto error = tooManyIn(shape.text))
        return *std::move(error);
    const Line line(shape.text, setApart(font.font, shape.letterSpacing));
    if (line.summedAdvances() > kWidestLine)
        return tooWide(shape.text);
    const auto spaced = spread(line, shape.letterSpacing * font.units, goesOn, true);
    if (!spaced)
        return goesOn() ? letters.inseparable() : cancelled();

    // Letters stand on the left of it and read along it.
    const geom::Contour curve =
        shape.side == doc::CurveSide::Left ? shape.curve : shape.curve.reversed();
    const geom::Track track(curve);
    if (!(track.length() > 0.0))
        return refusal("degenerate", QStringLiteral("The curve has no length."), {}, "along");
    const double width = (spaced->right - spaced->left) * scale;
    const double begin = beginOn(curve, track.length(), width, shape);
    const auto placeOf = [&](std::size_t letter, geom::Vec2 pen) {
        const double middle = spaced->middles[letter];
        const auto [point, along] = track.at(begin + (middle - spaced->left) * scale);
        const geom::Vec2 up{-along.y, along.x};
        const double ahead = (pen.x + spaced->shifts[letter] - middle) * scale;
        const double above = shape.distance + pen.y * scale;
        return geom::Transform{along.x * scale,
                               along.y * scale,
                               -up.x * scale,
                               -up.y * scale,
                               point.x + along.x * ahead + up.x * above,
                               point.y + along.y * ahead + up.y * above};
    };
    if (const auto error = letters.add(line, placeOf, goesOn))
        return *error;
    // A missing letter has a width that means nothing.
    if (const auto error = letters.missing())
        return *error;
    if (const auto error = tooLong(curve.closed(), track.length(), width, begin))
        return *error;
    return letters.united(goesOn, geom::isExactlyLess(kFar, std::abs(shape.distance)) ? "distance"
                                  : shape.em > kFar                                   ? "em"
                                                                                      : "along");
}

} // namespace hobel::text
