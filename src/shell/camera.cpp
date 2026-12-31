// SPDX-License-Identifier: EUPL-1.2
#include "shell/camera.h"

#include "geom/compare.h"
#include "geom/tolerance.h"

#include <algorithm>
#include <cmath>

namespace hobel::shell {
namespace {

// From the largest sheet in a small window to a pixel as large as the error of a curve. Closer
// there is nothing true to see.
constexpr double kSmallestScale = 100.0 / doc::kLargestDimension;
constexpr double kLargestScale = 1.0 / geom::tol::kCurve;
constexpr double kMargin = 24.0;

} // namespace

QPointF Camera::toCanvas(geom::Vec2 point) const {
    return {m_origin.x() + point.x * m_scale, m_origin.y() - point.y * m_scale};
}

geom::Vec2 Camera::toSheet(QPointF point) const {
    return {(point.x() - m_origin.x()) / m_scale, (m_origin.y() - point.y()) / m_scale};
}

QTransform Camera::transform() const {
    return {m_scale, 0.0, 0.0, -m_scale, m_origin.x(), m_origin.y()};
}

void Camera::zoom(double factor, QPointF at) {
    const double scale = std::clamp(m_scale * factor, kSmallestScale, kLargestScale);
    m_origin = at + (m_origin - at) * (scale / m_scale);
    m_scale = scale;
}

void Camera::fit(doc::Size sheet, QSizeF canvas) {
    geom::Bounds area;
    area.include(geom::Vec2{});
    area.include(geom::Vec2{sheet.width, sheet.height});
    fitArea(area, canvas);
}

void Camera::fitArea(const geom::Bounds& area, QSizeF canvas) {
    const double width = std::max(canvas.width() - 2.0 * kMargin, 1.0);
    const double height = std::max(canvas.height() - 2.0 * kMargin, 1.0);
    // A straight line has no height, which is no reason to divide by zero.
    m_scale = std::clamp(std::min(width / std::max(area.width(), geom::tol::kCurve),
                                  height / std::max(area.height(), geom::tol::kCurve)),
                         kSmallestScale, kLargestScale);
    m_origin = {0.5 * canvas.width() - 0.5 * (area.min.x + area.max.x) * m_scale,
                0.5 * canvas.height() + 0.5 * (area.min.y + area.max.y) * m_scale};
}

double Camera::stepsPerMm() const {
    return std::pow(10.0, std::ceil(std::log10(m_scale)));
}

double roundedTo(double value, double perMm) {
    if (geom::isExactly(perMm, 0.0))
        return value;
    // Divided by a whole number either way, or 0.1 does not come out as 0.1.
    if (perMm >= 1.0)
        return std::round(value * perMm) / perMm;
    const double step = std::round(1.0 / perMm);
    return std::round(value / step) * step;
}

} // namespace hobel::shell
