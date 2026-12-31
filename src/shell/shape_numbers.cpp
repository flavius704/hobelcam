// SPDX-License-Identifier: EUPL-1.2
#include "shell/shape_numbers.h"

#include "geom/compare.h"
#include "geom/tolerance.h"
#include "shell/number_text.h"

#include <QCoreApplication>
#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string_view>
#include <tuple>
#include <utility>

namespace hobel::shell {
namespace {

using Shape = DrawTool::Shape;

constexpr double kPercent = 100.0;
constexpr double kFullTurn = 360.0;

struct Say {
    Q_DECLARE_TR_FUNCTIONS(hobel::shell::ShapeNumbers)
};

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

const DrawTool& toolFor(Shape shape) {
    if (shape == Shape::CurveText)
        return textTool(true);
    return *std::ranges::find(drawTools(), shape, &DrawTool::shape);
}

// By its kind in the project, or nothing for one that has no numbers.
std::optional<Shape> shapeOf(const QString& kind) {
    if (kind == u"rectangle")
        return Shape::Rectangle;
    // One that was stretched is called so too, and has two sizes.
    if (kind == u"circle" || kind == u"ellipse")
        return Shape::Ellipse;
    if (kind == u"polygon")
        return Shape::Polygon;
    if (kind == u"star")
        return Shape::Star;
    if (kind == u"text")
        return Shape::Text;
    if (kind == u"curvetext")
        return Shape::CurveText;
    return std::nullopt;
}

const char* commandFor(Shape shape) {
    switch (shape) {
    case Shape::Rectangle:
        return "shape.rectangle";
    case Shape::Circle:
    case Shape::Ellipse:
        return "shape.ellipse";
    case Shape::Polygon:
        return "shape.polygon";
    case Shape::Star:
        return "shape.star";
    case Shape::Text:
        return "shape.text";
    case Shape::CurveText:
        return "shape.curvetext";
    case Shape::Arc:
    case Shape::Line:
    case Shape::Curve:
        break; // these are ordinary paths
    }
    return "";
}

std::optional<geom::Transform> transformOf(const QJsonValue& value) {
    const QJsonArray m = value.toArray();
    if (m.size() != 6)
        return std::nullopt;
    return geom::Transform{m[0].toDouble(), m[1].toDouble(), m[2].toDouble(),
                           m[3].toDouble(), m[4].toDouble(), m[5].toDouble()};
}

// The commands take one turn to each side.
double withinATurn(double degrees) {
    return geom::isExactlyLess(kFullTurn, std::abs(degrees)) ? std::remainder(degrees, kFullTurn)
                                                             : degrees;
}

} // namespace

std::optional<ShapeNumbers> ShapeNumbers::of(const QJsonObject& object, QString& why) {
    why.clear();
    const QString kind = object.value(text("kind")).toString();
    const QJsonObject shape = object.value(text("shape")).toObject();
    const auto matrix = transformOf(shape.value(text("matrix")));
    const auto drawn = shapeOf(kind);
    if (kind == u"group")
        why = Say::tr("This is a group. Ungroup it to change the shapes in it.");
    else if (kind == u"path")
        why = Say::tr("This is an ordinary path, which has no numbers. Its nodes can be changed.");
    else if (!drawn || !matrix || object.contains(text("stored_kind")))
        why = Say::tr("A newer version of the program made this shape. Here it can only be moved "
                      "and transformed.");
    if (!why.isEmpty())
        return std::nullopt;
    ShapeNumbers numbers(object.value(text("id")).toString(), shape, *matrix);
    numbers.m_tool = &toolFor(*drawn);
    numbers.work();
    if (numbers.m_numbers.empty()) {
        why = Say::tr("This ellipse was slanted, so its width and height no longer say how it "
                      "looks. It can still be transformed.");
        return std::nullopt;
    }
    return numbers;
}

ShapeNumbers::ShapeNumbers(doc::Id id, QJsonObject shape, const geom::Transform& matrix)
    : m_id(std::move(id)), m_shape(std::move(shape)), m_matrix(matrix),
      m_scaleX(std::hypot(matrix.a, matrix.b)),
      // The same to the last digit where circles stay circles: equal sides must give equal radii.
      m_scaleY(matrix.keepsCircles() ? m_scaleX : std::hypot(matrix.c, matrix.d)) {}

double ShapeNumbers::stored(const char* name) const {
    return m_shape.value(text(name)).toDouble();
}

void ShapeNumbers::work() {
    m_numbers.clear();
    const Shape shape = m_tool->shape;
    if (shape == Shape::Ellipse || shape == Shape::Circle) {
        const doc::EllipseShape radii{.rx = stored("rx"), .ry = stored("ry")};
        const bool isCircle = radii.isRound() && m_matrix.keepsCircles();
        m_tool = &toolFor(isCircle ? Shape::Circle : Shape::Ellipse);
        // The two radii are the largest and the smallest one only at a right angle.
        const double across = m_matrix.a * m_matrix.c + m_matrix.b * m_matrix.d;
        if (!isCircle &&
            geom::isSomething(std::abs(across), geom::tol::kSmooth * m_scaleX * m_scaleY))
            return;
    }
    // The first two are the place, which the tools that move are for. Along a line there is none.
    for (const PathField& field : m_tool->fields.subspan(shape == Shape::CurveText ? 0 : 2))
        m_numbers.push_back({&field, onSheet(field)});
    if (!m_tool->isText())
        return;
    m_lettering = Lettering{
        m_shape.value(text("text")).toString(),
        m_shape.value(text("family")).toString(),
        m_shape.value(text("style")).toString(),
        m_shape.value(text("weight")).toInt(400),
        m_shape.value(text("italic")).toBool(),
        doc::alignNamed(m_shape.value(text("align")).toString()).value_or(doc::TextAlign::Left),
        doc::sideNamed(m_shape.value(text("side")).toString()).value_or(doc::CurveSide::Left)};
}

std::optional<double> ShapeNumbers::onSheet(const PathField& field) const {
    const std::string_view name = field.name;
    if (name == "width" || name == "height") {
        const bool isWidth = name == "width";
        const double scale = isWidth ? m_scaleX : m_scaleY;
        return scale * (m_tool->shape == Shape::Rectangle ? stored(field.name)
                                                          : 2.0 * stored(isWidth ? "rx" : "ry"));
    }
    if (name == "vertices" || name == "tips")
        return stored(field.name);
    if (name == "inner")
        return kPercent * stored("inner") / stored("outer");
    if (name == "letter-spacing" || name == "line-spacing")
        return kPercent * stored(field.argument);
    // Stretched to one side, the shape has no one radius, size or direction.
    if (!m_matrix.keepsCircles())
        return std::nullopt;
    if (name == "diameter")
        return 2.0 * m_scaleX * stored("rx");
    if (name == "angle") {
        const double turned = std::atan2(m_matrix.b, m_matrix.a) * 180.0 / std::numbers::pi;
        const double angle = stored("angle");
        return withinATurn(turned + (m_matrix.determinant() < 0.0 ? -angle : angle));
    }
    if (name == "size")
        return m_scaleX * stored("em");
    if (name == "distance" || name == "offset")
        return m_scaleX * stored(field.argument);
    return m_scaleX * stored(m_tool->shape == Shape::Star ? "outer" : "radius");
}

void ShapeNumbers::store(const PathField& field, double value, QJsonObject& args) const {
    const std::string_view name = field.name;
    if (name == "width" || name == "height") {
        const bool isWidth = name == "width";
        const double here = value / (isWidth ? m_scaleX : m_scaleY);
        if (m_tool->shape == Shape::Rectangle)
            args.insert(text(field.name), here);
        else
            args.insert(text(isWidth ? "rx" : "ry"), 0.5 * here);
    } else if (name == "vertices" || name == "tips") {
        args.insert(text(field.name), qint64(value));
    } else if (name == "inner") {
        // The outer one comes first.
        const double outer = args.value(text("outer")).toDouble(stored("outer"));
        args.insert(text("inner"), outer * value / kPercent);
    } else if (name == "letter-spacing" || name == "line-spacing") {
        args.insert(text(field.argument), value / kPercent);
    } else if (name == "diameter") {
        for (const char* radius : {"rx", "ry"})
            args.insert(text(radius), 0.5 * value / m_scaleX);
    } else if (name == "angle") {
        const double turned = std::atan2(m_matrix.b, m_matrix.a) * 180.0 / std::numbers::pi;
        const double back = m_matrix.determinant() < 0.0 ? turned - value : value - turned;
        args.insert(text("angle"), withinATurn(back));
    } else if (name == "size") {
        args.insert(text("em"), value / m_scaleX);
    } else if (name == "distance" || name == "offset") {
        args.insert(text(field.argument), value / m_scaleX);
    } else if (m_tool->shape == Shape::Star) {
        // The person knows the inner one as a part of this one, and that part stays.
        const double outer = value / m_scaleX;
        args.insert(text("outer"), outer);
        args.insert(text("inner"), stored("inner") * (outer / stored("outer")));
    } else {
        args.insert(text("radius"), value / m_scaleX);
    }
}

QString ShapeNumbers::whyOff() const {
    const bool areAll =
        std::ranges::all_of(m_numbers, [](const Number& each) { return each.value.has_value(); });
    return areAll ? QString()
                  : Say::tr("This shape was stretched to one side, so not all of its numbers say "
                            "how it looks. The others can be changed.");
}

std::optional<ShapeNumbers::Call>
ShapeNumbers::call(const std::vector<std::optional<double>>& typed,
                   const std::optional<Rewritten>& rewritten, QString& why) const {
    why.clear();
    Call call{text(commandFor(m_tool->shape)), {}};
    for (std::size_t i = 0; i < std::min(typed.size(), m_numbers.size()); ++i) {
        const Number& number = m_numbers[i];
        // What is there already is no change, and would be a step to undo.
        if (!typed[i] || !number.value || geom::isSame(*typed[i], *number.value))
            continue;
        if (!fits(*typed[i], *number.field)) {
            why = toolText(number.field->label) + u' ' + whatItNeeds(*number.field);
            return std::nullopt;
        }
        store(*number.field, *typed[i], call.args);
    }
    if (m_tool->shape == Shape::Rectangle && !call.args.isEmpty()) {
        const auto becomes = [&](const char* name) {
            return call.args.value(text(name)).toDouble(stored(name));
        };
        const double most = 0.5 * std::min(becomes("width"), becomes("height"));
        const double radius = becomes("radius");
        // These are from before the matrix, and the tolerance is one on the sheet.
        if (geom::isMore(radius, most, geom::tol::kSamePoint / m_matrix.largestScale())) {
            why = call.args.contains(text("radius"))
                      ? Say::tr("The corner radius can be at most half of the shorter side.")
                      : Say::tr("That is too small for the corners. Their radius can be at most "
                                "half of the shorter side.");
            return std::nullopt;
        }
        // Turning and scaling back leaves the last digits a little off.
        if (geom::isExactlyLess(most, radius))
            call.args.insert(text("radius"), most);
    }
    if (m_lettering && rewritten) {
        const Lettering& now = rewritten->now;
        const Lettering& shown = rewritten->shown;
        if (now.text != shown.text)
            call.args.insert(text("text"), now.text);
        if (now.align != shown.align)
            call.args.insert(text("align"), doc::alignName(now.align));
        if (now.side != shown.side)
            call.args.insert(text("side"), doc::sideName(now.side));
        const auto fontOf = [](const Lettering& each) {
            return std::tie(each.family, each.style, each.weight, each.isItalic);
        };
        // The letters are made anew for each change, and one that is missing cannot make them.
        if (fontOf(now) != fontOf(shown) ||
            (!rewritten->hasFont && (rewritten->isFontChosen || !call.args.isEmpty()))) {
            call.args.insert(text("family"), now.family);
            call.args.insert(text("style"), now.style);
            call.args.insert(text("weight"), now.weight);
            call.args.insert(text("italic"), now.isItalic);
        }
        if (now.text.isEmpty())
            why = Say::tr("A text needs at least one letter.");
        else if (doc::charactersIn(now.text) > doc::kMostTextCharacters)
            why = Say::tr("The text can have at most %1 characters.").arg(doc::kMostTextCharacters);
        else if (m_tool->shape == Shape::CurveText && now.text.contains(u'\n'))
            why = Say::tr("A text along a line cannot have a line break.");
        if (!why.isEmpty())
            return std::nullopt;
    }
    if (call.args.isEmpty())
        return std::nullopt;
    return call;
}

ShapeNumbers ShapeNumbers::after(const Call& call) const {
    ShapeNumbers next = *this;
    // The arguments have the names that the values have in the project.
    for (auto each = call.args.begin(); each != call.args.end(); ++each)
        next.m_shape.insert(each.key(), each.value());
    next.work();
    return next;
}

} // namespace hobel::shell
