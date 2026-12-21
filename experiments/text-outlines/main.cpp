// SPDX-License-Identifier: EUPL-1.2
// Experiment M0-05, not product code. Usage: text_outlines check|survey|families|dump [family]
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QFontInfo>
#include <QGlyphRun>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QRawFont>
#include <QTextLayout>
#include <QTextStream>

#include <algorithm>
#include <cmath>

namespace {

QTextStream out(stdout);

QFont makeFont(const QString& family, int pixels, bool kerning = true) {
    QFont font(family);
    font.setPixelSize(pixels);
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setStyleStrategy(QFont::NoFontMerging);
    font.setKerning(kerning);
    return font;
}

QPainterPath outline(const QFont& font, const QString& text) {
    QPainterPath path;
    path.addText(0, 0, font, text);
    return path;
}

// The same text through layout and glyph runs, which also gives glyph numbers.
struct Shaped {
    QPainterPath path;
    qreal width = 0;
    qsizetype missing = 0;
    QStringList families;
};

Shaped shape(const QFont& font, const QString& text) {
    Shaped result;
    QTextLayout layout(text, font);
    layout.beginLayout();
    QTextLine line = layout.createLine();
    line.setLineWidth(1e9);
    layout.endLayout();
    result.width = line.naturalTextWidth();
    const auto runs = line.glyphRuns();
    for (const QGlyphRun& run : runs) {
        const QRawFont raw = run.rawFont();
        result.families << raw.familyName();
        const auto glyphs = run.glyphIndexes();
        const auto positions = run.positions();
        for (qsizetype i = 0; i < glyphs.size(); ++i) {
            result.missing += glyphs[i] == 0;
            result.path.addPath(
                raw.pathForGlyph(glyphs[i]).translated(positions[i] - QPointF(0, line.ascent())));
        }
    }
    return result;
}

struct Counts {
    int contours = 0, lines = 0, cubics = 0, open = 0;
};

Counts count(const QPainterPath& path) {
    Counts c;
    QPointF start, last;
    const auto finish = [&] { c.open += c.contours > 0 && start != last; };
    for (int i = 0; i < path.elementCount(); ++i) {
        const QPainterPath::Element e = path.elementAt(i);
        if (e.type == QPainterPath::MoveToElement) {
            finish();
            ++c.contours;
            start = e;
        } else if (e.type == QPainterPath::LineToElement) {
            ++c.lines;
        } else if (e.type == QPainterPath::CurveToElement) {
            ++c.cubics;
        }
        last = e;
    }
    finish();
    return c;
}

// Share of the inked pixels that change between the two fill rules.
double fillRuleDifference(QPainterPath path) {
    const QRectF box = path.boundingRect();
    if (box.isEmpty())
        return 0;
    const double scale = 400 / std::max(box.width(), box.height());
    QImage images[2];
    for (int i = 0; i < 2; ++i) {
        images[i] = QImage(402, 402, QImage::Format_Grayscale8);
        images[i].fill(0);
        path.setFillRule(i ? Qt::WindingFill : Qt::OddEvenFill);
        QPainter painter(&images[i]);
        painter.translate(1, 1);
        painter.scale(scale, scale);
        painter.translate(-box.topLeft());
        painter.fillPath(path, Qt::white);
    }
    int differ = 0, inked = 0;
    for (int y = 0; y < 402; ++y) {
        for (int x = 0; x < 402; ++x) {
            const bool a = images[0].constScanLine(y)[x] > 127;
            const bool b = images[1].constScanLine(y)[x] > 127;
            differ += a != b;
            inked += b;
        }
    }
    return inked ? double(differ) / inked : 0;
}

// How often the outline winds around a point, from the angles seen along it.
int winding(const QPainterPath& path, QPointF point) {
    double angle = 0;
    const auto polygons = path.toSubpathPolygons();
    for (const QPolygonF& polygon : polygons) {
        for (qsizetype i = 0; i < polygon.size(); ++i) {
            const QPointF a = polygon[i] - point;
            const QPointF b = polygon[(i + 1) % polygon.size()] - point;
            angle += std::atan2(a.x() * b.y() - a.y() * b.x(), QPointF::dotProduct(a, b));
        }
    }
    return int(std::lround(angle / (2 * M_PI)));
}

// Area covered twice, in em², and the widest row of it, in em.
void overlap(const QPainterPath& path, double em, double& area, double& widest) {
    const QRectF box = path.boundingRect();
    const int steps = 250;
    const double dx = box.width() / steps, dy = box.height() / steps;
    int cells = 0, longest = 0;
    for (int y = 0; y < steps; ++y) {
        int run = 0;
        for (int x = 0; x < steps; ++x) {
            const QPointF p(box.left() + (x + 0.5) * dx, box.top() + (y + 0.5) * dy);
            run = std::abs(winding(path, p)) > 1 ? run + 1 : 0;
            cells += run > 0;
            longest = std::max(longest, run);
        }
    }
    area = cells * dx * dy / (em * em);
    widest = longest * dx / em;
}

// Largest distance between matching points once both are scaled to 1 mm per em.
double difference(const QPainterPath& a, double emA, const QPainterPath& b, double emB) {
    if (a.elementCount() != b.elementCount())
        return INFINITY;
    double worst = 0;
    for (int i = 0; i < a.elementCount(); ++i) {
        const QPointF d = QPointF(a.elementAt(i)) / emA - QPointF(b.elementAt(i)) / emB;
        worst = std::max(worst, std::hypot(d.x(), d.y()));
    }
    return worst;
}

const QString kLithuanian = QStringLiteral("ĄČĘĖĮŠŲŪŽąčęėįšųūž");

void check(const QString& family) {
    const QFontInfo info(makeFont(family, 100));
    const QRawFont raw = QRawFont::fromFont(makeFont(family, 100));
    const int em = int(raw.unitsPerEm());
    out << "\n== " << family << ": got " << info.family() << ", exact " << info.exactMatch()
        << ", units per em " << em << "\n";
    const QFont font = makeFont(family, em);

    const Shaped letters = shape(font, kLithuanian);
    out << "Lithuanian: glyphs missing " << letters.missing << "\n";
    for (const QString& text :
         {QStringLiteral("O"), QStringLiteral("B"), QStringLiteral("i"), kLithuanian}) {
        const Counts c = count(outline(font, text));
        out << "  " << text << ": contours " << c.contours << ", lines " << c.lines << ", cubics "
            << c.cubics << ", open " << c.open << "\n";
    }
    out << "  letters that change with the fill rule:";
    for (const QChar letter : kLithuanian) {
        const double d = fillRuleDifference(outline(font, letter));
        if (d > 0.0005) {
            double area = 0, widest = 0;
            overlap(outline(font, letter), em, area, widest);
            out << "\n    " << letter << ": " << QString::number(100 * d, 'f', 2)
                << "% of the ink, covered twice " << area << " em², up to " << widest << " em wide";
        }
    }
    out << "\n";
    for (const char* pair : {"AV", "To", "HH"}) {
        const QString text = QString::fromLatin1(pair);
        out << "  " << text << " width with kerning " << shape(font, text).width << ", without "
            << shape(makeFont(family, em, false), text).width << "\n";
    }

    const QString sample = QStringLiteral("AVĄžuolas Šš 0123");
    const QPainterPath exact = outline(font, sample);
    out << "  addText against glyph runs: " << difference(exact, em, shape(font, sample).path, em)
        << " em\n";
    double fraction = 0;
    const QPainterPath glyph = raw.fromFont(font).pathForGlyph(raw.glyphIndexesForString("S")[0]);
    for (int i = 0; i < glyph.elementCount(); ++i) {
        const QPainterPath::Element e = glyph.elementAt(i);
        if (e.type == QPainterPath::MoveToElement)
            fraction = std::max(fraction, std::abs(e.x - std::round(e.x)));
    }
    out << "  start points of S off whole font units by " << fraction << "\n";
    for (int pixels : {10, 12, 100, 1000, 4 * em})
        out << "  size " << pixels << " px against " << em
            << " px: " << difference(outline(makeFont(family, pixels), sample), pixels, exact, em)
            << " em\n";
}

void survey() {
    int families = 0, withLetters = 0, withOverlap = 0, withOpen = 0, bitmap = 0;
    QStringList examples;
    QElapsedTimer timer;
    timer.start();
    const auto all = QFontDatabase::families();
    for (const QString& family : all) {
        ++families;
        if (!QFontDatabase::isSmoothlyScalable(family)) {
            ++bitmap;
            continue;
        }
        const QFont font = makeFont(family, 1000);
        const Shaped letters = shape(font, kLithuanian);
        if (letters.missing || letters.path.isEmpty())
            continue;
        ++withLetters;
        withOpen += count(letters.path).open > 0;
        QString hit;
        for (const QChar letter : kLithuanian + QStringLiteral("ABRQ48")) {
            if (fillRuleDifference(outline(font, letter)) > 0.0005)
                hit += letter;
        }
        if (!hit.isEmpty()) {
            ++withOverlap;
            if (examples.size() < 12)
                examples << family + QStringLiteral(" (") + hit + QStringLiteral(")");
        }
    }
    out << "families " << families << ", not scalable " << bitmap
        << ", with all Lithuanian letters " << withLetters
        << ", of these with overlapping contours " << withOverlap << ", with open contours "
        << withOpen << ", seconds " << timer.elapsed() / 1000.0 << "\n"
        << examples.join(QStringLiteral(", ")) << "\n";
}

} // namespace

int main(int argc, char** argv) {
    QElapsedTimer timer;
    timer.start();
    QGuiApplication app(argc, argv);
    const QString mode = app.arguments().value(1, QStringLiteral("check"));
    const QString family = app.arguments().value(2);
    if (mode == QStringLiteral("survey")) {
        survey();
        return 0;
    }
    if (mode == QStringLiteral("families")) {
        out << app.platformName() << "\n" << QFontDatabase::families().join(QChar(u'\n')) << "\n";
        return 0;
    }
    if (mode == QStringLiteral("dump")) {
        const QPainterPath path = outline(makeFont(family, 1000), QStringLiteral("AVĄžuolas"));
        for (int i = 0; i < path.elementCount(); ++i) {
            const QPainterPath::Element e = path.elementAt(i);
            out << int(e.type) << " " << QString::number(e.x, 'g', 17) << " "
                << QString::number(e.y, 'g', 17) << "\n";
        }
        return 0;
    }
    outline(makeFont(QStringLiteral("DejaVu Sans"), 1000), QStringLiteral("A"));
    out << "platform " << app.platformName() << ", first outline after " << timer.elapsed()
        << " ms, families " << QFontDatabase::families().size() << "\n";
    for (const char* name : {"DejaVu Sans", "Noto Sans", "Liberation Sans", "No Such Font"})
        check(QString::fromLatin1(name));
    const Shaped merged = shape(QFont(QStringLiteral("DejaVu Sans")), QStringLiteral("Aก"));
    out << "\nwith font merging Aก uses: " << merged.families.join(QStringLiteral(", "))
        << ", missing " << merged.missing << "\n";
    const Shaped plain = shape(makeFont(QStringLiteral("DejaVu Sans"), 100), QStringLiteral("Aก"));
    out << "without: " << plain.families.join(QStringLiteral(", ")) << ", missing " << plain.missing
        << "\n";
}
