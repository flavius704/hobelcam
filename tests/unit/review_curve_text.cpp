// SPDX-License-Identifier: EUPL-1.2
// Where the letters of a text along a curve stand, worked out a second time from docs/hbl-format.md
// alone, sections "Text" and "Text along a curve", and compared with what draw.curvetext makes.
// Written before the code was read. Nothing of src/geom/track.* or src/text is used here to say
// what is right: lengths and directions come from a dense table of points of the curve, letters
// and advances from the font through Qt.
#include "doc/commands.h"
#include "doc/session.h"
#include "doc_samples.h"
#include "support/test_main.h"
#include "text/outline.h"

#include <QFontDatabase>
#include <QGlyphRun>
#include <QGuiApplication>
#include <QJsonArray>
#include <QPainterPath>
#include <QRawFont>
#include <QTest>
#include <QTextLayout>

#include <algorithm>
#include <cmath>
#include <map>
#include <random>
#include <vector>

using namespace hobel;

namespace {

constexpr double kPi = 3.14159265358979323846;
// The tolerance of the format for a text that just fits, written out on purpose.
constexpr double kFits = 1e-7;

struct P {
    double x = 0.0, y = 0.0;
};
P operator+(P a, P b) { return {a.x + b.x, a.y + b.y}; }
P operator-(P a, P b) { return {a.x - b.x, a.y - b.y}; }
P operator*(P a, double f) { return {a.x * f, a.y * f}; }
double size(P a) { return std::hypot(a.x, a.y); }

// ---- The curve

struct Piece {
    char kind = 'L'; // L, A or C
    P from, to;
    P handle1, handle2;
    double bulge = 0.0;

    P at(double t) const {
        if (kind == 'L')
            return from + (to - from) * t;
        if (kind == 'C') {
            const double u = 1.0 - t;
            return from * (u * u * u) + handle1 * (3 * u * u * t) + handle2 * (3 * u * t * t) +
                   to * (t * t * t);
        }
        // b = tan(sweep / 4), positive for counter-clockwise.
        const double sweep = 4.0 * std::atan(bulge);
        const P chord = to - from;
        const double radius = size(chord) / 2.0 / std::sin(std::abs(sweep) / 2.0);
        // The direction at the start is the chord turned back by half the sweep.
        const double first = std::atan2(chord.y, chord.x) - sweep / 2.0;
        const double side = sweep > 0 ? 1.0 : -1.0;
        const P centre = from + P{-std::sin(first), std::cos(first)} * (radius * side);
        const double angle = std::atan2(from.y - centre.y, from.x - centre.x) + sweep * t;
        return centre + P{std::cos(angle), std::sin(angle)} * radius;
    }
    P speed(double t) const {
        if (kind == 'L')
            return to - from;
        if (kind == 'C') {
            const double u = 1.0 - t;
            return (handle1 - from) * (3 * u * u) + (handle2 - handle1) * (6 * u * t) +
                   (to - handle2) * (3 * t * t);
        }
        const double sweep = 4.0 * std::atan(bulge);
        const P chord = to - from;
        const double radius = size(chord) / 2.0 / std::sin(std::abs(sweep) / 2.0);
        const double angle = std::atan2(chord.y, chord.x) - sweep / 2.0 + sweep * t;
        return P{std::cos(angle), std::sin(angle)} * (radius * std::abs(sweep));
    }
    Piece reversed() const { return {kind, to, from, handle2, handle1, -bulge}; }
};

struct Curve {
    std::vector<Piece> pieces;
    bool closed = false;

    P start() const { return pieces.front().from; }
    P end() const { return pieces.back().to; }
    Curve reversed() const {
        Curve back{{}, closed};
        for (auto p = pieces.rbegin(); p != pieces.rend(); ++p)
            back.pieces.push_back(p->reversed());
        return back;
    }
    geom::Contour contour() const {
        geom::ContourBuilder builder({start().x, start().y});
        for (const Piece& p : pieces) {
            const geom::Vec2 to{p.to.x, p.to.y};
            if (p.kind == 'L')
                builder.lineTo(to);
            else if (p.kind == 'A')
                builder.arcTo(to, p.bulge);
            else
                builder.cubicTo({p.handle1.x, p.handle1.y}, {p.handle2.x, p.handle2.y}, to);
        }
        return closed ? *builder.close() : *builder.open();
    }
};

// Length against parameter in many small steps.
class Ruler {
public:
    explicit Ruler(const Curve& curve) : m_curve(curve) {
        double sum = 0.0;
        for (std::size_t i = 0; i < curve.pieces.size(); ++i) {
            const Piece& p = curve.pieces[i];
            const int steps = p.kind == 'C' ? 4000 : 1;
            for (int k = 0; k < steps; ++k) {
                const double a = double(k) / steps, b = double(k + 1) / steps;
                const double step = simpson(p, a, b);
                if (step > 0.0)
                    m_steps.push_back({sum, sum + step, i, a, b});
                sum += step;
            }
        }
        m_length = sum;
    }
    double length() const { return m_length; }

    // The point at a length and the unit direction in which the curve leaves it, at the end of an
    // open curve the one in which it arrives.
    std::pair<P, P> at(double s) const {
        if (m_curve.closed) {
            s = std::fmod(s, m_length);
            if (s < 0.0)
                s += m_length;
        }
        const auto [p, t] = place(std::clamp(s, 0.0, m_length));
        // "Leaves": the direction a hair further on, so that rounding decides nothing. Behind a
        // cusp it turns with the root of the way, so the limit is as far from one hair as four
        // hairs are.
        constexpr double kHair = 2e-7;
        const auto direction = [&](double way) {
            double after = s + way;
            if (after >= m_length)
                after = m_curve.closed ? after - m_length : m_length - way;
            const auto [q, v] = place(after);
            const P d = m_curve.pieces[q].speed(v);
            return d * (1.0 / size(d));
        };
        const P d = direction(kHair) * 2.0 - direction(4 * kHair);
        return {m_curve.pieces[p].at(t), d * (1.0 / size(d))};
    }

private:
    struct Step {
        double from, to;
        std::size_t piece;
        double t0, t1;
    };
    static double simpson(const Piece& p, double a, double b) {
        return (size(p.speed(a)) + 4 * size(p.speed((a + b) / 2)) + size(p.speed(b))) * (b - a) /
               6.0;
    }
    std::pair<std::size_t, double> place(double s) const {
        auto step = std::upper_bound(m_steps.begin(), m_steps.end(), s,
                                     [](double v, const Step& x) { return v < x.to; });
        if (step == m_steps.end())
            --step;
        const double way = std::clamp(s - step->from, 0.0, step->to - step->from);
        const Piece& p = m_curve.pieces[step->piece];
        if (p.kind != 'C')
            return {step->piece, way / (step->to - step->from)};
        double low = step->t0, high = step->t1;
        for (int k = 0; k < 60; ++k) {
            const double middle = (low + high) / 2;
            (simpson(p, step->t0, middle) < way ? low : high) = middle;
        }
        return {step->piece, (low + high) / 2};
    }
    Curve m_curve;
    std::vector<Step> m_steps;
    double m_length = 0.0;
};

// ---- The letters

struct Letter {
    double left = 0.0;    // in em, without letter spacing
    double advance = 0.0; // in em
    QPainterPath shape;   // in em, y up, the origin on the baseline in the middle of the advance
};

// From left to right. One for everything the font sets as one, spaces included.
std::vector<Letter> lettersOf(const QString& family, const QString& text) {
    QFont font(family);
    font.setHintingPreference(QFont::PreferNoHinting);
    const double units = QRawFont::fromFont(font).unitsPerEm();
    font.setPixelSize(int(units));
    QTextLayout layout(text, font);
    QTextOption option;
    option.setUseDesignMetrics(true);
    option.setWrapMode(QTextOption::NoWrap);
    layout.setTextOption(option);
    layout.beginLayout();
    QTextLine line = layout.createLine();
    line.setLineWidth(1e6);
    layout.endLayout();

    // Glyphs by the character their cluster starts with.
    struct Glyph {
        QPointF at;
        QPainterPath path;
    };
    std::map<qsizetype, std::vector<Glyph>> clusters;
    const double baseline = line.y() + line.ascent();
    for (const QGlyphRun& run : layout.glyphRuns(-1, -1, QTextLayout::RetrieveAll)) {
        const auto glyphs = run.glyphIndexes();
        const auto places = run.positions();
        const auto from = run.stringIndexes();
        for (qsizetype i = 0; i < glyphs.size(); ++i)
            clusters[from[i]].push_back(
                {{places[i].x(), places[i].y() - baseline}, run.rawFont().pathForGlyph(glyphs[i])});
    }
    std::vector<Letter> letters;
    for (auto c = clusters.begin(); c != clusters.end(); ++c) {
        const auto next = std::next(c);
        const int first = int(c->first);
        const int last = next == clusters.end() ? int(text.size()) : int(next->first);
        const double a = line.cursorToX(first), b = line.cursorToX(last);
        Letter letter;
        letter.left = std::min(a, b) / units;
        letter.advance = std::abs(b - a) / units;
        const double middle = (a + b) / 2.0;
        letter.shape.setFillRule(Qt::WindingFill);
        for (const Glyph& g : c->second)
            letter.shape.addPath(QTransform(1.0 / units, 0, 0, -1.0 / units,
                                            (g.at.x() - middle) / units, -g.at.y() / units)
                                     .map(g.path));
        letters.push_back(letter);
    }
    std::sort(letters.begin(), letters.end(),
              [](const Letter& a, const Letter& b) { return a.left < b.left; });
    return letters;
}

// ---- The rules of the format

struct Setting {
    QString family, text;
    double em = 10.0;
    QString align = QStringLiteral("left");
    QString side = QStringLiteral("left");
    double spacing = 0.0, offset = 0.0, distance = 0.0;
};

struct Expected {
    double width = 0.0, length = 0.0, before = 0.0, after = 0.0;
    bool fits = false;
    std::vector<QPainterPath> letters;
};

// Moved apart, letters form no ligatures. The font is not told so here: a non-joiner between all
// Latin letters forbids them too. It has no width and is no letter of its own.
std::vector<Letter> settledLetters(const Setting& s) {
    if (s.spacing == 0.0)
        return lettersOf(s.family, s.text);
    QString kept;
    for (qsizetype i = 0; i < s.text.size(); ++i) {
        if (i > 0 && s.text[i - 1].script() == QChar::Script_Latin &&
            s.text[i].script() == QChar::Script_Latin)
            kept += QChar(0x200C);
        kept += s.text[i];
    }
    std::vector<Letter> letters = lettersOf(s.family, kept);
    std::erase_if(letters, [](const Letter& l) { return l.advance == 0.0 && l.shape.isEmpty(); });
    return letters;
}

Expected expect(const Setting& s, const Curve& curve) {
    const std::vector<Letter> letters = settledLetters(s);
    Expected e;
    std::vector<double> lefts;
    double low = 0.0, high = 0.0;
    for (std::size_t k = 0; k < letters.size(); ++k) {
        const double left = (letters[k].left + double(k) * s.spacing) * s.em;
        const double right = left + letters[k].advance * s.em;
        low = k == 0 ? left : std::min(low, left);
        high = k == 0 ? right : std::max(high, right);
        lefts.push_back(left);
    }
    e.width = high - low;
    const Ruler ruler(s.side == QStringLiteral("right") ? curve.reversed() : curve);
    e.length = ruler.length();
    double begin = s.offset;
    if (s.align == QStringLiteral("center"))
        begin += (curve.closed ? 0.0 : e.length / 2.0) - e.width / 2.0;
    else if (s.align == QStringLiteral("right"))
        begin += (curve.closed ? 0.0 : e.length) - e.width;
    e.before = std::max(0.0, -begin);
    e.after = std::max(0.0, begin + e.width - e.length);
    e.fits = curve.closed ? e.width <= e.length + kFits : e.before <= kFits && e.after <= kFits;
    for (std::size_t k = 0; k < letters.size(); ++k) {
        const double middle = begin + lefts[k] - low + letters[k].advance * s.em / 2.0;
        const auto [p, t] = ruler.at(middle);
        const P origin = p + P{-t.y, t.x} * s.distance;
        e.letters.push_back(QTransform(t.x * s.em, t.y * s.em, -t.y * s.em, t.x * s.em, origin.x,
                                       origin.y)
                                .map(letters[k].shape));
        e.letters.back().setFillRule(Qt::WindingFill);
    }
    return e;
}

// ---- Comparing

QPainterPath pathOf(const std::vector<geom::Contour>& contours) {
    QPainterPath path;
    path.setFillRule(Qt::OddEvenFill);
    for (const geom::Contour& c : contours) {
        path.moveTo(c.start().x, c.start().y);
        for (const geom::Segment& s : c.segments()) {
            if (s.kind() == geom::Segment::Kind::Cubic)
                path.cubicTo(s.control1().x, s.control1().y, s.control2().x, s.control2().y,
                             s.end().x, s.end().y);
            else
                path.lineTo(s.end().x, s.end().y);
        }
        path.closeSubpath();
    }
    return path;
}

struct Outline {
    std::vector<QPointF> corners; // where its segments meet
    struct Chord {
        QPointF a, b;
        double x0, x1, y0, y1;
    };
    std::vector<Chord> chords;

    void add(const QPainterPath& path) {
        QPointF at, first;
        const auto chord = [&](QPointF a, QPointF b) {
            chords.push_back({a, b, std::min(a.x(), b.x()), std::max(a.x(), b.x()),
                              std::min(a.y(), b.y()), std::max(a.y(), b.y())});
        };
        for (int i = 0; i < path.elementCount(); ++i) {
            const QPainterPath::Element e = path.elementAt(i);
            if (e.isMoveTo()) {
                if (i > 0 && at != first)
                    chord(at, first);
                at = first = e;
                continue;
            }
            if (e.isLineTo()) {
                chord(at, e);
                corners.push_back(e);
                at = e;
                continue;
            }
            const QPointF h1 = e, h2 = path.elementAt(i + 1), to = path.elementAt(i + 2);
            QPointF last = at;
            for (int k = 1; k <= 48; ++k) {
                const double t = k / 48.0, u = 1 - t;
                const QPointF p =
                    at * (u * u * u) + h1 * (3 * u * u * t) + h2 * (3 * u * t * t) + to * (t * t * t);
                chord(last, p);
                last = p;
            }
            at = to;
            corners.push_back(to);
            i += 2;
        }
        if (at != first)
            chord(at, first);
    }
    bool near(QPointF p, double limit) const {
        return std::any_of(chords.begin(), chords.end(), [&](const Chord& c) {
            if (p.x() < c.x0 - limit || p.x() > c.x1 + limit || p.y() < c.y0 - limit ||
                p.y() > c.y1 + limit)
                return false;
            const QPointF d = c.b - c.a;
            const double square = QPointF::dotProduct(d, d);
            const double t =
                square > 0 ? std::clamp(QPointF::dotProduct(p - c.a, d) / square, 0.0, 1.0) : 0.0;
            const QPointF off = p - c.a - d * t;
            return std::hypot(off.x(), off.y()) <= limit;
        });
    }
};

// Empty if both are the same letters at the same places.
QString difference(const Expected& e, const std::vector<geom::Contour>& made, std::mt19937& random,
                   double limit) {
    const QPainterPath have = pathOf(made);
    Outline ours, theirs;
    ours.add(have);
    for (const QPainterPath& letter : e.letters)
        theirs.add(letter);
    if (theirs.chords.empty() || ours.chords.empty())
        return theirs.chords.empty() == ours.chords.empty() ? QString() : QStringLiteral("empty");
    const auto say = [](const char* what, QPointF p) {
        return QStringLiteral("%1 at %2, %3").arg(QLatin1String(what)).arg(p.x()).arg(p.y());
    };
    // Every corner that was made lies on a letter.
    for (const QPointF p : ours.corners)
        if (!theirs.near(p, limit))
            return say("made something that is on no letter", p);
    const auto inside = [&](QPointF p) {
        return std::any_of(e.letters.begin(), e.letters.end(), [&](const QPainterPath& l) {
            return l.controlPointRect().contains(p) && l.contains(p);
        });
    };
    // Every corner of a letter that is on the edge of all of them together was made.
    for (const QPointF p : theirs.corners) {
        bool out = false, in = false;
        for (int k = 0; k < 12; ++k) {
            const double angle = 2 * kPi * k / 12 + 0.1;
            (inside(p + QPointF(std::cos(angle), std::sin(angle)) * (4 * limit)) ? in : out) = true;
        }
        if (in && out && !ours.near(p, 5 * limit)) // the edge crosses that circle
            return say("missing", p);
    }
    // And the same places are filled.
    std::uniform_int_distribution<std::size_t> letter(0, e.letters.size() - 1);
    std::uniform_real_distribution<double> part(-0.05, 1.05);
    for (int k = 0; k < 150; ++k) {
        const QRectF box = e.letters[letter(random)].controlPointRect();
        const QPointF p(box.x() + box.width() * part(random), box.y() + box.height() * part(random));
        if (inside(p) != have.contains(p) && !theirs.near(p, 4 * limit))
            return say("filled differently", p);
    }
    return {};
}

// ---- Asking the program

struct Answer {
    bool drawn = false;
    doc::Error error;
    std::vector<geom::Contour> contours;
    std::optional<doc::CurveTextShape> shape;
};

Answer ask(const Setting& s, const Curve& curve) {
    doc::Registry registry;
    if (!doc::addCurveTextCommands(registry, text::outlineAlong))
        return {};
    doc::Project project = test::emptyProject();
    doc::Path path;
    path.contours.push_back(curve.contour());
    project.next.object = 2;
    doc::insertObject(project, QStringLiteral("l1"), 0,
                      std::make_shared<const doc::Object>(
                          doc::Object{QStringLiteral("v1"), std::move(path), {}}));
    doc::Session session(registry, project);
    const auto done = session.run(QStringLiteral("draw.curvetext"),
                                  {{QStringLiteral("on"), QStringLiteral("s1")},
                                   {QStringLiteral("text"), s.text},
                                   {QStringLiteral("family"), s.family},
                                   {QStringLiteral("em"), s.em},
                                   {QStringLiteral("align"), s.align},
                                   {QStringLiteral("letter_spacing"), s.spacing},
                                   {QStringLiteral("along"), QStringLiteral("v1")},
                                   {QStringLiteral("offset"), s.offset},
                                   {QStringLiteral("side"), s.side},
                                   {QStringLiteral("distance"), s.distance}},
                                  doc::Author::Cli);
    Answer answer;
    if (!done) {
        answer.error = done.error();
        return answer;
    }
    const auto found = doc::findObject(session.project(), QStringLiteral("v2"));
    if (!found)
        return answer;
    const auto* made = std::get_if<doc::Path>(&found->object->content);
    if (!made)
        return answer;
    answer.drawn = true;
    answer.contours = made->contours;
    if (const auto* shape = std::get_if<doc::CurveTextShape>(&made->live))
        answer.shape = *shape;
    return answer;
}

QString told(const Setting& s, const Curve& curve) {
    QString text = QStringLiteral("%1 '%2' em %3 %4 %5 spacing %6 offset %7 distance %8 %9:")
                       .arg(s.family, s.text)
                       .arg(s.em, 0, 'g', 17)
                       .arg(s.align, s.side)
                       .arg(s.spacing, 0, 'g', 17)
                       .arg(s.offset, 0, 'g', 17)
                       .arg(s.distance, 0, 'g', 17)
                       .arg(curve.closed ? QStringLiteral("closed") : QStringLiteral("open"));
    for (const Piece& p : curve.pieces)
        text += QStringLiteral(" %1(%2,%3 %4,%5 %6,%7 %8,%9)")
                    .arg(QLatin1Char(p.kind))
                    .arg(p.from.x)
                    .arg(p.from.y)
                    .arg(p.handle1.x)
                    .arg(p.handle1.y)
                    .arg(p.handle2.x)
                    .arg(p.handle2.y)
                    .arg(p.to.x)
                    .arg(p.to.y) +
                (p.kind == 'A' ? QStringLiteral(" b=%1").arg(p.bulge) : QString());
    return text;
}

// Segments of no length are skipped, says the format. Whether the copy keeps them it leaves open.
Curve withoutEmpty(Curve curve) {
    std::erase_if(curve.pieces, [](const Piece& p) {
        return size(p.to - p.from) == 0.0 &&
               (p.kind != 'C' || (size(p.handle1 - p.from) == 0.0 && size(p.handle2 - p.to) == 0.0));
    });
    return curve;
}

// Compares one text. Empty if the program does what the format says.
QString judge(const Setting& s, const Curve& curve, std::mt19937& random, int* drawn = nullptr,
              double limit = 2e-4) {
    const Expected e = expect(s, curve);
    const Answer a = ask(s, curve);
    QString wrong;
    if (e.fits) {
        if (!a.drawn)
            wrong = QStringLiteral("refused with %1: %2").arg(a.error.code, a.error.message);
        else if (!a.shape || !(a.shape->curve == withoutEmpty(curve).contour()))
            wrong = QStringLiteral("the curve is not a copy");
        else
            wrong = difference(e, a.contours, random, limit);
        if (drawn)
            ++*drawn;
    } else if (a.drawn || a.error.code != QStringLiteral("text_too_long")) {
        wrong = a.drawn ? QStringLiteral("drawn, but does not fit") : a.error.code;
    } else {
        const auto number = [&](const char* name) {
            return a.error.data.value(QLatin1String(name)).toDouble(-1.0);
        };
        const auto close = [](double x, double y) { return std::abs(x - y) <= 1e-5; };
        if (!close(number("width"), e.width) || !close(number("length"), e.length) ||
            (!curve.closed &&
             (!close(number("before"), e.before) || !close(number("after"), e.after))))
            wrong = QStringLiteral("other numbers: width %1 length %2 before %3 after %4")
                        .arg(e.width)
                        .arg(e.length)
                        .arg(e.before)
                        .arg(e.after);
    }
    return wrong.isEmpty() ? wrong : wrong + QStringLiteral("\n  ") + told(s, curve);
}

// ---- Curves to try

double between(std::mt19937& random, double low, double high) {
    return std::uniform_real_distribution<double>(low, high)(random);
}
int whole(std::mt19937& random, int low, int high) {
    return std::uniform_int_distribution<int>(low, high)(random);
}

Curve randomCurve(std::mt19937& random) {
    Curve curve;
    P at{between(random, 0, 300), between(random, 0, 300)};
    const P first = at;
    const auto near = [&](P p, double reach) {
        return p + P{between(random, -reach, reach), between(random, -reach, reach)};
    };
    const int count = whole(random, 1, 6);
    for (int i = 0; i < count; ++i) {
        const P to = near(at, 70);
        switch (whole(random, 0, 8)) {
        case 0:
        case 1:
            curve.pieces.push_back({'L', at, to, {}, {}, 0.0});
            break;
        case 2:
        case 3:
            curve.pieces.push_back(
                {'A', at, to, {}, {}, (whole(random, 0, 1) ? 1 : -1) * between(random, 0.02, 1.0)});
            break;
        case 4: // loops are frequent with handles this long
            curve.pieces.push_back({'C', at, to, near(at, 120), near(at, 120), 0.0});
            break;
        case 5: { // a cusp in the middle: the two inner differences cancel the outer ones
            const P h1 = near(at, 80);
            curve.pieces.push_back({'C', at, to, h1, at + h1 - to, 0.0});
            break;
        }
        case 6: // a handle on its own end
            curve.pieces.push_back({'C', at, to, at, near(to, 40), 0.0});
            break;
        case 7:
            curve.pieces.push_back({'C', at, to, near(at, 40), to, 0.0});
            break;
        case 8: // no length, then a line
            curve.pieces.push_back({'L', at, at, {}, {}, 0.0});
            curve.pieces.push_back({'C', at, at, at, at, 0.0});
            curve.pieces.push_back({'L', at, to, {}, {}, 0.0});
            break;
        }
        at = to;
    }
    if (whole(random, 0, 1)) {
        curve.closed = true;
        curve.pieces.push_back({'L', at, first, {}, {}, 0.0});
    }
    return curve;
}

Curve polyline(const std::vector<P>& points, bool closed) {
    Curve curve{{}, closed};
    for (std::size_t i = 1; i < points.size(); ++i)
        curve.pieces.push_back({'L', points[i - 1], points[i], {}, {}, 0.0});
    if (closed)
        curve.pieces.push_back({'L', points.back(), points.front(), {}, {}, 0.0});
    return curve;
}

} // namespace

class ReviewCurveText : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void lettersAgreeWithTheFont();
    void anyCurve_data();
    void anyCurve();
    void corners();
    void cusps();
    void nodeInTheMiddle();
    void startOfClosed();
    void lettersOverEachOther();
    void justFits();
    void ligatures();

private:
    QStringList m_families;
};

void ReviewCurveText::initTestCase() {
    const QStringList installed = QFontDatabase::families();
    for (const char* name : {"DejaVu Sans", "Noto Sans", "Liberation Serif"})
        if (installed.contains(QLatin1String(name)))
            m_families << QLatin1String(name);
    if (m_families.isEmpty())
        QSKIP("None of the fonts is installed");
}

// The table of letters above is itself checked against the plain advances of the font, which know
// nothing of layouts.
void ReviewCurveText::lettersAgreeWithTheFont() {
    for (const QString& family : m_families) {
        const QString text = QStringLiteral("H on x");
        const auto letters = lettersOf(family, text);
        QCOMPARE(letters.size(), std::size_t(text.size()));
        QFont font(family);
        font.setHintingPreference(QFont::PreferNoHinting);
        QRawFont raw = QRawFont::fromFont(font);
        raw.setPixelSize(raw.unitsPerEm());
        const auto glyphs = raw.glyphIndexesForString(text);
        const auto advances = raw.advancesForGlyphIndexes(glyphs, QRawFont::UseDesignMetrics);
        double left = 0.0;
        for (std::size_t i = 0; i < letters.size(); ++i) {
            QVERIFY(std::abs(letters[i].left - left) < 0.02); // kerning
            QVERIFY(std::abs(letters[i].advance - advances[qsizetype(i)].x() / raw.unitsPerEm()) <
                    0.02);
            left += advances[qsizetype(i)].x() / raw.unitsPerEm();
        }
    }
}

void ReviewCurveText::anyCurve_data() {
    QTest::addColumn<int>("seed");
    for (int seed = 1; seed <= 8; ++seed)
        QTest::addRow("seed %d", seed) << seed;
}

void ReviewCurveText::anyCurve() {
    QFETCH(int, seed);
    std::mt19937 random{unsigned(seed)};
    const QStringList texts{QStringLiteral("HOBEL"), QStringLiteral("AVATAR To. We"),
                            QStringLiteral("office affine flat"),
                            // Accents that Qt puts in their places, as those are asked of it.
                            QStringLiteral("x\u0303q\u0323\u0303 e\u0308M"),
                            QStringLiteral("\u0104\u017Euolas i\u0161"),
                            QStringLiteral("  two  spaces "), QStringLiteral("i"),
                            QStringLiteral("\u05E9\u05DC\u05D5\u05DD")};
    int drawn = 0;
    QStringList wrong;
    for (int round = 0; round < 40; ++round) {
        Setting s;
        s.family = m_families[whole(random, 0, int(m_families.size()) - 1)];
        s.text = texts[whole(random, 0, int(texts.size()) - 1)];
        // Only one of the three has Hebrew letters.
        if (s.text == texts.back() && s.family != QStringLiteral("DejaVu Sans"))
            s.text = texts.front();
        s.em = between(random, 3, 14);
        s.align = QStringList{QStringLiteral("left"), QStringLiteral("center"),
                              QStringLiteral("right")}[whole(random, 0, 2)];
        s.side = whole(random, 0, 1) ? QStringLiteral("left") : QStringLiteral("right");
        if (whole(random, 0, 1))
            s.spacing = between(random, -0.3, 0.6);
        s.distance = whole(random, 0, 2) ? between(random, -8, 8) : 0.0;
        const Curve curve = randomCurve(random);
        const Expected plain = expect(s, curve);
        if (curve.closed) {
            s.offset = between(random, -2.5, 2.5) * plain.length;
        } else {
            // Mostly where it fits.
            const double room = plain.length - plain.width;
            const double begin = between(random, 0, 1) * room;
            const double usual = s.align == QStringLiteral("left")     ? 0.0
                                 : s.align == QStringLiteral("center") ? room / 2.0
                                                                       : room;
            s.offset = whole(random, 0, 5) ? begin - usual : between(random, -40, 40);
        }
        const QString why = judge(s, curve, random, &drawn);
        if (!why.isEmpty())
            wrong << why;
    }
    QVERIFY2(wrong.isEmpty(), qPrintable(QString::number(wrong.size()) + QStringLiteral(" wrong\n") +
                                         wrong.join(QLatin1Char('\n'))));
    QVERIFY(drawn >= 20);
}

// The middle of a letter exactly on a corner stands along the segment that starts there, also
// beside segments of no length and whichever way rounding goes.
void ReviewCurveText::corners() {
    std::mt19937 random{11};
    int drawn = 0;
    for (int round = 0; round < 60; ++round) {
        const double angle = between(random, 0, 6.28);
        const P a{between(random, 0, 100), between(random, 0, 100)};
        const P corner = a + P{std::cos(angle), std::sin(angle)} * between(random, 15, 60);
        const P b = corner + P{between(random, 15, 60), between(random, 15, 60)};
        Curve curve = polyline({a, corner, b}, round % 3 == 0);
        if (round % 2)
            curve.pieces.insert(curve.pieces.begin() + 1,
                                {{'L', corner, corner, {}, {}, 0.0},
                                 {'C', corner, corner, corner, corner, 0.0}});
        Setting s;
        s.family = m_families.front();
        s.text = QStringLiteral("F");
        s.side = round % 4 < 2 ? QStringLiteral("left") : QStringLiteral("right");
        s.distance = 1.5;
        const Expected e = expect(s, curve);
        double at = size(corner - a);
        if (s.side == QStringLiteral("right"))
            at = e.length - at;
        s.offset = at - e.width / 2.0;
        const QString why = judge(s, curve, random, &drawn);
        QVERIFY2(why.isEmpty(), qPrintable(why));
    }
    QCOMPARE(drawn, 60);
}

// At a cusp the derivative is zero and the curve turns back: the letter goes on along it.
void ReviewCurveText::cusps() {
    std::mt19937 random{12};
    for (int round = 0; round < 40; ++round) {
        const P a{between(random, 0, 100), between(random, 0, 100)};
        const P b = a + P{between(random, 40, 80), between(random, -20, 20)};
        // The mirror image of one half in the axis of the other, so that the cusp is in the middle
        // of the length.
        const P middle = (a + b) * 0.5;
        const P along = (b - a) * 0.5;
        const P up = P{-along.y, along.x} * between(random, 1.0, 2.0);
        const Curve curve{{{'C', a, b, middle + along + up, middle - along + up, 0.0}}, false};
        Setting s;
        s.family = m_families.front();
        s.text = QStringLiteral("F");
        s.align = QStringLiteral("center");
        s.side = round % 2 ? QStringLiteral("left") : QStringLiteral("right");
        s.distance = between(random, -3, 3);
        QVERIFY(size(curve.pieces[0].speed(0.5)) < 1e-9);
        const QString why = judge(s, curve, random);
        QVERIFY2(why.isEmpty(), qPrintable(why));
    }
}

// The notch of a heart: a node in the middle of a symmetric curve with both handles on it. Rounding
// puts the middle letter some 1e-14 mm in front of the node or behind it.
void ReviewCurveText::nodeInTheMiddle() {
    std::mt19937 random{16};
    QStringList wrong;
    for (int round = 0; round < 60; ++round) {
        const P a{between(random, 0, 100), between(random, 0, 100)};
        const P b = a + P{between(random, 40, 80), between(random, -20, 20)};
        const P along = (b - a) * 0.5;
        const P up = P{-along.y, along.x} * between(random, 1.0, 2.0);
        const P node = (a + b) * 0.5 + up * 0.5;
        const double aside = between(random, -0.4, 0.4), high = between(random, 0.3, 1.0);
        const Curve curve{{{'C', a, node, a + along * aside + up * high, node, 0.0},
                           {'C', node, b, node, b - along * aside + up * high, 0.0}},
                          false};
        Setting s;
        s.family = m_families.front();
        s.text = QStringLiteral("F");
        s.align = QStringLiteral("center");
        s.side = round % 2 ? QStringLiteral("left") : QStringLiteral("right");
        s.distance = between(random, -3, 3);
        const QString why = judge(s, curve, random);
        if (!why.isEmpty())
            wrong << why;
    }
    QVERIFY2(wrong.isEmpty(), qPrintable(QString::number(wrong.size()) + QStringLiteral(" wrong\n") +
                                         wrong.join(QLatin1Char('\n'))));
}

// One letter with its middle on the start point, whose first segment is a cubic with its handle on
// the start point.
void ReviewCurveText::startOfClosed() {
    std::mt19937 random{13};
    for (int round = 0; round < 40; ++round) {
        const P a{between(random, 0, 100), between(random, 0, 100)};
        const P b = a + P{between(random, 40, 80), between(random, -20, 20)};
        const P c = a + P{between(random, -20, 20), between(random, 40, 80)};
        Curve curve{{{'C', a, b, a, b + P{0, 20}, 0.0},
                     {'A', b, c, {}, {}, between(random, 0.1, 1.0)},
                     {'C', c, a, c + P{-20, 0}, a, 0.0}},
                    true};
        Setting s;
        s.family = m_families.front();
        s.text = QStringLiteral("F");
        s.align = QStringLiteral("center");
        s.side = round % 2 ? QStringLiteral("left") : QStringLiteral("right");
        s.offset = (round % 5 - 2) * Ruler(curve).length();
        const QString why = judge(s, curve, random);
        QVERIFY2(why.isEmpty(), qPrintable(why));
    }
}

// Closer than their own width the letters go backwards. The width is still the range they cover.
void ReviewCurveText::lettersOverEachOther() {
    std::mt19937 random{14};
    for (const double spacing : {-1.0, -0.8, -0.6})
        for (const char* align : {"left", "center", "right"})
            for (const char* side : {"left", "right"}) {
                Setting s;
                s.family = m_families.front();
                s.text = QStringLiteral("iMlT");
                s.spacing = spacing;
                s.align = QLatin1String(align);
                s.side = QLatin1String(side);
                const Curve curve{{{'A', {0, 0}, {60, 10}, {}, {}, 0.6}}, false};
                const QString why = judge(s, curve, random);
                QVERIFY2(why.isEmpty(), qPrintable(why));
            }
}

void ReviewCurveText::justFits() {
    std::mt19937 random{15};
    Setting s;
    s.family = m_families.front();
    s.text = QStringLiteral("HOBEL");
    const double width = expect(s, polyline({{0, 0}, {200, 0}}, false)).width;
    for (const double over : {-1e-3, 0.0, 0.8e-7, 1.3e-7, 1e-3}) {
        // On a line as long as the text, on both ends, and round a square.
        for (const char* align : {"left", "center", "right"}) {
            s.align = QLatin1String(align);
            for (const double way : {-1.0, 1.0}) {
                const Curve line = polyline({{0, 0}, {200, 0}}, false);
                const double room = 200.0 - width;
                const double usual = align[0] == 'l' ? 0.0 : align[0] == 'c' ? room / 2 : room;
                s.offset = way < 0 ? -over - usual : room + over - usual;
                const Expected e = expect(s, line);
                QCOMPARE(e.fits, over < 1e-7);
                const QString why = judge(s, line, random);
                QVERIFY2(why.isEmpty(), qPrintable(why));
            }
            s.offset = 3.0;
            const double side = (width - over) / 4;
            const Curve square = polyline({{0, 0}, {side, 0}, {side, side}, {0, side}}, true);
            QCOMPARE(expect(s, square).fits, over < 1e-7);
            const QString why = judge(s, square, random);
            QVERIFY2(why.isEmpty(), qPrintable(why));
        }
    }
}

// One letter at letter_spacing 0, on its own at any other, however small.
void ReviewCurveText::ligatures() {
    std::mt19937 random(40);
    const Curve bow{{{'C', {0, 0}, {160, 20}, {40, 90}, {90, -50}, 0.0}}, false};
    bool any = false;
    for (const QString& family : m_families)
        for (const char* text : {"fi", "ffi", "waffle fjord", "fil\u00E9 fl"})
            for (const double spacing : {0.0, 1e-9, 0.05, -0.05, -1.0, 2.0})
                for (const char* side : {"left", "right"}) {
                    Setting s;
                    s.family = family;
                    s.text = QString::fromUtf8(text);
                    s.em = 4.0;
                    s.spacing = spacing;
                    s.side = QLatin1String(side);
                    s.align = QStringLiteral("center");
                    const QString why = judge(s, bow, random);
                    QVERIFY2(why.isEmpty(), qPrintable(why));
                    any = any || lettersOf(family, s.text).size() < std::size_t(s.text.size());
                }
    if (!any)
        QSKIP("None of the fonts has a ligature");
}

int main(int argc, char** argv) {
    std::vector<char*> arguments(argv, argv + argc);
    char platform[] = "-platform";
    char offscreen[] = "offscreen";
    arguments.push_back(platform);
    arguments.push_back(offscreen);
    int count = static_cast<int>(arguments.size());
    QGuiApplication app(count, arguments.data());
    if (!test::applyTestLocale())
        return 1;
    ReviewCurveText test;
    return QTest::qExec(&test, hobel::test::withOutput(QCoreApplication::arguments()));
}

#include "review_curve_text.moc"
