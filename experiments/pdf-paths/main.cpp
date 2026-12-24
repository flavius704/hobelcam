// SPDX-License-Identifier: EUPL-1.2
#include "page_paths.h"

#include <QCoreApplication>
#include <QFile>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

// pdf_paths report FILE...   what each file holds, without names, colours or places
// pdf_paths names FILE       the names of the layers too
// pdf_paths points FILE      every painted path, for compare.py

namespace {

constexpr double kMmPerPoint = 25.4 / 72.0;

struct Counts {
    int paths = 0, filled = 0, stroked = 0, dashed = 0;
    int contours = 0, closed = 0, touching = 0; // touching: ends where it starts, no "h"
    int lines = 0, curves = 0;
    int arcs = 0;     // curves that are arcs of a circle within 0.01 mm
    int straight = 0; // curves that are lines within 0.001 mm
    int tiny = 0;     // lines and curves shorter than 0.01 mm
    int twice = 0;    // paths with the same pieces as an earlier one
    int outside = 0;  // paths that reach beyond the page
};

pdf::Point at(const std::array<pdf::Point, 4>& c, double t) {
    const double s = 1.0 - t;
    const double k[4] = {s * s * s, 3 * s * s * t, 3 * s * t * t, t * t * t};
    pdf::Point p;
    for (std::size_t i = 0; i < 4; ++i) {
        p.x += k[i] * c[i].x;
        p.y += k[i] * c[i].y;
    }
    return p;
}

double gap(pdf::Point a, pdf::Point b) {
    return std::hypot(a.x - b.x, a.y - b.y);
}

double fromLine(pdf::Point p, pdf::Point a, pdf::Point b) {
    const double length = gap(a, b);
    if (length == 0.0)
        return gap(p, a);
    return std::abs((b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x)) / length;
}

// Through both ends and the middle, then measured in between. Points, not mm.
bool isArc(const std::array<pdf::Point, 4>& c, double tolerance) {
    const pdf::Point a = c[0], m = at(c, 0.5), b = c[3];
    const double d = 2 * ((m.x - a.x) * (b.y - a.y) - (m.y - a.y) * (b.x - a.x));
    if (std::abs(d) < 1e-9)
        return false;
    const double mm = (m.x - a.x) * (m.x - a.x) + (m.y - a.y) * (m.y - a.y);
    const double bb = (b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y);
    const pdf::Point centre{a.x + ((b.y - a.y) * mm - (m.y - a.y) * bb) / d,
                            a.y + ((m.x - a.x) * bb - (b.x - a.x) * mm) / d};
    const double radius = gap(centre, a);
    for (int i = 1; i < 32; ++i)
        if (std::abs(gap(centre, at(c, i / 32.0)) - radius) > tolerance)
            return false;
    return true;
}

void count(const pdf::Path& path, const pdf::Page& page, Counts& n) {
    ++n.paths;
    n.filled += path.isFilled;
    n.stroked += path.isStroked;
    n.dashed += path.isStroked && path.isDashed;
    pdf::Point now, start;
    bool isOpen = false, isOutside = false;
    const auto end = [&] {
        if (isOpen && gap(now, start) * kMmPerPoint < 0.001)
            ++n.touching;
        isOpen = false;
    };
    for (const pdf::Piece& piece : path.pieces) {
        const pdf::Point to = piece.kind == 'c' ? piece.points[2] : piece.points[0];
        if (piece.kind == 'm') {
            end();
            ++n.contours;
            start = to;
            isOpen = true;
        } else if (piece.kind == 'h') {
            ++n.closed;
            isOpen = false;
            now = start;
            continue;
        } else {
            const std::array<pdf::Point, 4> curve{now, piece.points[0], piece.points[1],
                                                  piece.points[2]};
            const double size = piece.kind == 'l' ? gap(now, to)
                                                  : gap(now, curve[1]) + gap(curve[1], curve[2]) +
                                                        gap(curve[2], to);
            n.tiny += size * kMmPerPoint < 0.01;
            if (piece.kind == 'l') {
                ++n.lines;
            } else {
                ++n.curves;
                if (std::max(fromLine(curve[1], now, to), fromLine(curve[2], now, to)) *
                        kMmPerPoint <
                    0.001)
                    ++n.straight;
                else
                    n.arcs += isArc(curve, 0.01 / kMmPerPoint);
            }
        }
        now = to;
        isOutside = isOutside || now.x < -0.01 || now.y < -0.01 || now.x > page.width + 0.01 ||
                    now.y > page.height + 0.01;
    }
    end();
    n.outside += isOutside;
}

bool samePieces(const pdf::Path& a, const pdf::Path& b) {
    return std::equal(a.pieces.begin(), a.pieces.end(), b.pieces.begin(), b.pieces.end(),
                      [](const pdf::Piece& p, const pdf::Piece& q) {
                          bool same = p.kind == q.kind;
                          for (std::size_t i = 0; i < 3; ++i)
                              same = same && gap(p.points[i], q.points[i]) * kMmPerPoint < 0.001;
                          return same;
                      });
}

void report(const pdf::File& file, bool names) {
    for (int p = 0; p < pageCount(file); ++p) {
        const pdf::Page page = readPage(file, p);
        std::printf("page %d: %.2f x %.2f mm, %zu paths, %zu layers\n", p + 1,
                    page.width * kMmPerPoint, page.height * kMmPerPoint, page.paths.size(),
                    page.layers.size());
        std::map<int, Counts> byLayer;
        std::map<QByteArray, int> strokes, fills;
        std::map<double, int> widths;
        int clipped = 0, cut = 0;
        for (std::size_t i = 0; i < page.paths.size(); ++i) {
            const pdf::Path& path = page.paths[i];
            Counts& n = byLayer[path.layers.empty() ? -1 : path.layers.back()];
            count(path, page, n);
            clipped += path.clips > 0;
            cut += path.isCut;
            for (std::size_t j = 0; j < i; ++j)
                if (samePieces(page.paths[j], path)) {
                    ++n.twice;
                    break;
                }
            if (path.isStroked) {
                ++strokes[path.stroke];
                ++widths[std::round(path.width * kMmPerPoint * 1000) / 1000];
            }
            if (path.isFilled)
                ++fills[path.fill];
        }
        for (std::size_t l = 0; l < page.layers.size(); ++l)
            if (!byLayer.contains(static_cast<int>(l)))
                byLayer[static_cast<int>(l)] = {};
        for (const auto& [layer, n] : byLayer) {
            if (layer < 0) {
                std::printf("  no layer:");
            } else {
                const pdf::Layer& found = page.layers[static_cast<std::size_t>(layer)];
                std::printf("  layer %d%s%s:", layer + 1,
                            names ? qPrintable(u" \"" + found.name + u'"') : "",
                            found.isVisible ? "" : " (hidden)");
            }
            std::printf(" %d paths (%d filled, %d stroked, %d dashed, %d drawn before, %d beyond "
                        "the page)\n    %d contours (%d closed, %d more end at their start), %d "
                        "lines, %d curves (%d arcs, %d straight), %d pieces under 0.01 mm\n",
                        n.paths, n.filled, n.stroked, n.dashed, n.twice, n.outside, n.contours,
                        n.closed, n.touching, n.lines, n.curves, n.arcs, n.straight, n.tiny);
        }
        std::printf("  %zu stroke colours, %zu fill colours, %d paths under a clip, %d reach "
                    "beyond it\n",
                    strokes.size(), fills.size(), clipped, cut);
        std::printf("  stroke widths in mm:");
        for (const auto& [width, times] : widths)
            std::printf(" %g (%d)", width, times);
        std::printf("\n");
        for (auto it = page.skipped.begin(); it != page.skipped.end(); ++it)
            std::printf("  skipped: %d %s\n", it.value(), qPrintable(it.key()));
    }
    for (const QString& note : file.notes())
        std::printf("  note: %s\n", qPrintable(note));
}

void printPoints(const pdf::File& file) {
    for (int p = 0; p < pageCount(file); ++p)
        for (const pdf::Page page = readPage(file, p); const pdf::Path& path : page.paths)
            // Filled and stroked is two paths to compare.py's other reader.
            for (const char kind : {'f', 's'}) {
                if (!(kind == 'f' ? path.isFilled : path.isStroked))
                    continue;
                std::printf("%c", kind);
                for (const pdf::Piece& piece : path.pieces) {
                    std::printf(" %c", piece.kind);
                    for (int i = 0; i < (piece.kind == 'c' ? 3 : piece.kind == 'h' ? 0 : 1); ++i)
                        std::printf(" %.4f %.4f", piece.points[static_cast<std::size_t>(i)].x,
                                    page.height - piece.points[static_cast<std::size_t>(i)].y);
                }
                std::printf("\n");
            }
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList arguments = QCoreApplication::arguments();
    const QString action = arguments.value(1);
    if (arguments.size() < 3 ||
        !QStringList{QStringLiteral("report"), QStringLiteral("names"), QStringLiteral("points")}
             .contains(action)) {
        std::fprintf(stderr, "usage: pdf_paths report|names|points FILE...\n");
        return 2;
    }
    int number = 0;
    for (const QString& path : arguments.sliced(2)) {
        QFile in(path);
        if (!in.open(QIODevice::ReadOnly)) {
            std::fprintf(stderr, "file %d cannot be opened\n", ++number);
            return 1;
        }
        const pdf::File file(in.readAll());
        if (action == u"points") {
            printPoints(file);
            continue;
        }
        std::printf("file %d\n", ++number);
        report(file, action == u"names");
    }
    return 0;
}
