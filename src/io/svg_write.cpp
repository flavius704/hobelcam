// SPDX-License-Identifier: EUPL-1.2
#include "io/svg_write.h"

#include "geom/compare.h"
#include "geom/tolerance.h"
#include "io/export_shapes.h"
#include "io/hbl_format.h"

#include <cmath>
#include <limits>
#include <map>
#include <numbers>

namespace hobel::io {

namespace {

using geom::Segment;
using geom::Vec2;

// Of lines, in mm: thin, but still there when the whole sheet is on the screen.
constexpr double kLineWidth = 0.25;

class Writer {
public:
    explicit Writer(const doc::Sheet& sheet) : m_sheet(sheet) {}

    Exported write();

private:
    // SVG counts y downwards from the upper edge.
    Vec2 onPage(Vec2 p) const { return roundedPoint({p.x, m_sheet.size.height - p.y}); }
    void add(const doc::Layer& layer);
    void add(const doc::Object& object, int depth);
    void add(const doc::Path& path);
    void addData(const geom::Contour& contour);
    void addArc(const Segment& arc);
    void addPoint(Vec2 onPage) {
        m_out += decimalText(onPage.x);
        m_out += ',';
        m_out += decimalText(onPage.y);
    }
    void addName(const QString& name);

    const doc::Sheet& m_sheet;
    QByteArray m_out;
    std::map<QString, qint64> m_outlines; // by kind
    qint64 m_names = 0;
};

Exported Writer::write() {
    const QByteArray width = decimalText(m_sheet.size.width);
    const QByteArray height = decimalText(m_sheet.size.height);
    m_out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<svg xmlns=\"http://www.w3.org/2000/svg\""
            " xmlns:inkscape=\"http://www.inkscape.org/namespaces/inkscape\""
            " xmlns:sodipodi=\"http://sodipodi.sourceforge.net/DTD/sodipodi-0.dtd\""
            " version=\"1.1\" width=\"" +
            width + "mm\" height=\"" + height + "mm\" viewBox=\"0 0 " + width + ' ' + height +
            "\">\n";
    for (const doc::LayerPtr& layer : m_sheet.layers)
        add(*layer);
    m_out += "</svg>\n";

    Exported result;
    result.bytes = std::move(m_out);
    for (const auto& [kind, count] : m_outlines)
        result.notes.push_back(
            {QStringLiteral("outlines"), kind, count,
             QStringLiteral("Objects of the kind \"%1\" are in the file as outlines.").arg(kind)});
    if (m_names > 0)
        result.notes.push_back({QStringLiteral("names"),
                                {},
                                m_names,
                                QStringLiteral("The names of some layers have characters that an "
                                               "SVG file cannot hold. They were replaced.")});
    return result;
}

void Writer::add(const doc::Layer& layer) {
    m_out += "<g id=\"" + layer.id.toUtf8() + "\" inkscape:groupmode=\"layer\" inkscape:label=\"";
    addName(layer.name);
    m_out += '"';
    if (!layer.visible)
        m_out += " style=\"display:none\"";
    if (layer.locked)
        m_out += " sodipodi:insensitive=\"true\"";
    m_out += " fill=\"none\" stroke=\"" + colourText(layer.colour).toUtf8() + "\" stroke-width=\"" +
             decimalText(kLineWidth) + "\">\n";
    for (const doc::ObjectPtr& object : layer.objects)
        add(*object, 1);
    m_out += "</g>\n";
}

void Writer::addName(const QString& name) {
    QString text;
    text.reserve(name.size());
    bool replaced = false;
    for (qsizetype i = 0; i < name.size(); ++i) {
        const bool pair =
            name[i].isHighSurrogate() && i + 1 < name.size() && name[i + 1].isLowSurrogate();
        const QStringView character = QStringView(name).mid(i, pair ? 2 : 1);
        if (isXmlText(character)) {
            text += character;
        } else {
            text += QChar(QChar::ReplacementCharacter);
            replaced = true;
        }
        if (pair)
            ++i;
    }
    if (replaced)
        ++m_names;
    // An XML reader makes spaces of these in an attribute.
    m_out += text.toHtmlEscaped()
                 .replace(u'\t', QStringLiteral("&#9;"))
                 .replace(u'\n', QStringLiteral("&#10;"))
                 .replace(u'\r', QStringLiteral("&#13;"))
                 .toUtf8();
}

void Writer::add(const doc::Object& object, int depth) {
    const QByteArray start = QByteArray(depth, ' ');
    const QByteArray id = " id=\"" + object.id.toUtf8() + '"';
    if (const auto* group = std::get_if<doc::Group>(&object.content)) {
        m_out += start + "<g" + id + ">\n";
        for (const doc::ObjectPtr& child : group->children)
            add(*child, depth + 1);
        m_out += start + "</g>\n";
        return;
    }
    const auto& path = std::get<doc::Path>(object.content);
    if (std::holds_alternative<doc::TextShape>(path.live) ||
        std::holds_alternative<doc::CurveTextShape>(path.live) ||
        std::holds_alternative<doc::UnknownShape>(path.live))
        ++m_outlines[kindName(path.live)];
    std::optional<Circle> circle;
    if (path.contours.size() == 1)
        circle = wholeCircle(path.contours.front());
    if (circle) {
        const Vec2 centre = onPage(circle->centre);
        m_out += start + "<circle" + id + " cx=\"" + decimalText(centre.x) + "\" cy=\"" +
                 decimalText(centre.y) + "\" r=\"" + decimalText(circle->radius) + "\"/>\n";
        return;
    }
    m_out += start + "<path" + id + " d=\"";
    add(path);
    m_out += "\"/>\n";
}

void Writer::add(const doc::Path& path) {
    for (std::size_t i = 0; i < path.contours.size(); ++i) {
        if (i > 0)
            m_out += ' ';
        addData(path.contours[i]);
    }
}

void Writer::addData(const geom::Contour& contour) {
    m_out += 'M';
    addPoint(onPage(contour.start()));
    const std::vector<Segment>& segments = contour.segments();
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const Segment& segment = segments[i];
        switch (segment.kind()) {
        case Segment::Kind::Line:
            // Z draws the last one.
            if (contour.closed() && i + 1 == segments.size() && i > 0)
                break;
            m_out += " L";
            addPoint(onPage(segment.end()));
            break;
        case Segment::Kind::Arc:
            addArc(segment);
            break;
        case Segment::Kind::Cubic:
            m_out += " C";
            addPoint(onPage(segment.control1()));
            m_out += ' ';
            addPoint(onPage(segment.control2()));
            m_out += ' ';
            addPoint(onPage(segment.end()));
            break;
        }
    }
    if (contour.closed())
        m_out += " Z";
}

// SVG gives an arc by its ends and its radius. Close to half a turn the last digit of the
// radius moves the centre by far more than itself. So arcs are written in parts of at most a
// third of a turn. Exactly half a turn is safe too, as long as the radius is not above half
// the distance: a smaller one grows until it fits.
void Writer::addArc(const Segment& arc) {
    constexpr double kLargestPart = 2.0 * std::numbers::pi / 3.0;
    const double chord = geom::distance(arc.start(), arc.end());
    const double height = 0.5 * std::abs(arc.bulge()) * chord;
    if (geom::isNothing(height)) {
        m_out += " L";
        addPoint(onPage(arc.end()));
        return;
    }
    const char* const sense = arc.bulge() > 0.0 ? " 0 0 0 " : " 0 0 1 ";
    const auto part = [&](double radius, Vec2 end) {
        const QByteArray text = decimalText(radius);
        m_out += " A" + text + ',' + text + sense;
        addPoint(end);
    };
    const Vec2 end = onPage(arc.end());
    if (geom::isSame(height, 0.5 * chord, 0.5 * geom::tol::kSamePoint)) {
        const Vec2 start = onPage(arc.start());
        const double half = 0.5 * geom::distance(start, end);
        double radius = roundedLength(half);
        // Whoever reads this may come to a distance that differs in the last digits. Only
        // along an axis there is nothing to round.
        const bool exact = geom::isExactly(radius, half) &&
                           (geom::isExactly(start.x, end.x) || geom::isExactly(start.y, end.y));
        constexpr double kLess = 1.0 - 8.0 * std::numeric_limits<double>::epsilon();
        if (!exact && radius > half * kLess)
            radius = roundedLength(half * kLess - std::pow(10.0, -kDecimals));
        part(radius, end);
        return;
    }
    const int parts = static_cast<int>(std::ceil(std::abs(arc.sweep()) / kLargestPart));
    for (int i = 1; i <= parts; ++i)
        part(arc.radius(), i == parts ? end : onPage(arc.pointAt(double(i) / parts)));
}

} // namespace

Exported writeSvg(const doc::Sheet& sheet) {
    return Writer(sheet).write();
}

} // namespace hobel::io
