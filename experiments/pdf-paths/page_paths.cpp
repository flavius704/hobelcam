// SPDX-License-Identifier: EUPL-1.2
#include "page_paths.h"

#include <QStringDecoder>

#include <algorithm>
#include <cmath>
#include <utility>

namespace pdf {

namespace {

constexpr int kDeepestForm = 20;
constexpr std::size_t kMostStates = 10000;

double numberOf(const Object& object, double otherwise = 0.0) {
    const double* n = object.number();
    return n ? *n : otherwise;
}

std::optional<std::vector<double>> numbers(const File& file, const Object& object,
                                           std::size_t count) {
    const Array* array = object.array();
    if (!array || array->size() != count)
        return std::nullopt;
    std::vector<double> all;
    for (const Object& item : *array)
        all.push_back(numberOf(file.resolve(item)));
    return all;
}

QString textOf(const QByteArray& bytes) {
    if (bytes.startsWith("\xFE\xFF"))
        return QStringDecoder(QStringDecoder::Utf16BE).decode(bytes.sliced(2));
    if (bytes.startsWith("\xEF\xBB\xBF"))
        return QString::fromUtf8(bytes.sliced(3));
    return QString::fromLatin1(bytes); // PDFDocEncoding differs in a few signs
}

// With what a page inherits from the nodes above it.
void collectPages(const File& file, const Object& node, Dict inherited, int depth,
                  std::vector<Dict>& pages) {
    const Dict* dict = node.dict();
    if (!dict || depth > 50 || pages.size() > 10000)
        return;
    for (const char* key : {"Resources", "MediaBox", "CropBox", "Rotate"})
        if (const auto found = dict->find(key); found != dict->end())
            inherited[key] = found->second;
    const Object kids = file.get(*dict, "Kids");
    if (kids.array()) {
        for (const Object& kid : *kids.array())
            collectPages(file, file.resolve(kid), inherited, depth + 1, pages);
        return;
    }
    Dict page = *dict;
    page.insert(inherited.begin(), inherited.end());
    pages.push_back(std::move(page));
}

std::vector<Dict> pagesOf(const File& file) {
    std::vector<Dict> pages;
    if (const Object root = file.get(file.trailer(), "Root"); root.dict())
        collectPages(file, file.get(*root.dict(), "Pages"), {}, 0, pages);
    return pages;
}

struct Bounds {
    double left = -1e30, bottom = -1e30, right = 1e30, top = 1e30;
};

// Of the control points, so a curve may stay further inside.
Bounds boundsOf(const std::vector<Piece>& pieces) {
    Bounds b{1e30, 1e30, -1e30, -1e30};
    for (const Piece& piece : pieces)
        for (int i = 0; i < (piece.kind == 'h' ? 0 : piece.kind == 'c' ? 3 : 1); ++i) {
            const Point p = piece.points[static_cast<std::size_t>(i)];
            b = {std::min(b.left, p.x), std::min(b.bottom, p.y), std::max(b.right, p.x),
                 std::max(b.top, p.y)};
        }
    return b;
}

struct State {
    Matrix matrix;
    double width = 1.0;
    bool isDashed = false;
    QByteArray fill = "g 0", stroke = "g 0";
    QByteArray fillSpace, strokeSpace;
    int clips = 0;
    Bounds clip;
};

class Interpreter {
public:
    Interpreter(const File& file, Page& page) : m_file(file), m_page(page) { readLayers(); }

    void start(const Matrix& matrix) { m_state.matrix = matrix; }

    void run(const QByteArray& content, const Dict& resources, int depth) {
        Lexer lexer(content);
        Array operands;
        while (auto object = lexer.next()) {
            const QByteArray word = object->word();
            if (word.isEmpty()) {
                operands.push_back(*std::move(object));
                continue;
            }
            if (word == "BI")
                skipInlineImage(lexer, content);
            else
                apply(word, operands, resources, depth);
            operands.clear();
        }
    }

private:
    void skip(const QString& what) { ++m_page.skipped[what]; }

    void readLayers() {
        const Object root = m_file.get(m_file.trailer(), "Root");
        const Object properties = root.dict() ? m_file.get(*root.dict(), "OCProperties") : Object{};
        if (!properties.dict())
            return;
        const Object groups = m_file.get(*properties.dict(), "OCGs");
        const Object setting = m_file.get(*properties.dict(), "D");
        const auto listed = [&](const char* key) {
            std::vector<int> all;
            const Object list = setting.dict() ? m_file.get(*setting.dict(), key) : Object{};
            if (list.array())
                for (const Object& item : *list.array())
                    if (const auto* r = std::get_if<Reference>(&item.value))
                        all.push_back(r->number);
            return all;
        };
        const auto on = listed("ON"), off = listed("OFF");
        const bool isOff =
            setting.dict() && m_file.get(*setting.dict(), "BaseState").name() == "OFF";
        if (!groups.array())
            return;
        for (const Object& item : *groups.array()) {
            const auto* r = std::get_if<Reference>(&item.value);
            const Object group = m_file.resolve(item);
            if (!r || !group.dict())
                continue;
            const Object name = m_file.get(*group.dict(), "Name");
            const auto* bytes = std::get_if<QByteArray>(&name.value);
            const auto has = [&](const std::vector<int>& list) {
                return std::find(list.begin(), list.end(), r->number) != list.end();
            };
            m_groups[r->number] = static_cast<int>(m_page.layers.size());
            m_page.layers.push_back(
                {bytes ? textOf(*bytes) : QString(), isOff ? has(on) : !has(off)});
        }
    }

    // -1: not in a layer. A membership dictionary (OCMD) counts as its first group.
    int layerOf(const Object& object) {
        if (const auto* r = std::get_if<Reference>(&object.value))
            if (const auto known = m_groups.constFind(r->number); known != m_groups.constEnd())
                return *known;
        const Object target = m_file.resolve(object);
        if (!target.dict() || m_file.get(*target.dict(), "Type").name() != "OCMD")
            return -1;
        const auto members = target.dict()->find("OCGs");
        if (members == target.dict()->end())
            return -1;
        skip(QStringLiteral("layer membership rules (OCMD), taken as their first layer"));
        const Object list = m_file.resolve(members->second);
        const Object first =
            list.array() && !list.array()->empty() ? list.array()->front() : members->second;
        const auto* r = std::get_if<Reference>(&first.value);
        return r ? m_groups.value(r->number, -1) : -1;
    }

    static Object named(const File& file, const Dict& resources, const char* kind,
                        const QByteArray& name) {
        const Object all = file.get(resources, kind);
        if (!all.dict())
            return {};
        const auto found = all.dict()->find(name);
        return found == all.dict()->end() ? Object{} : found->second; // the reference itself
    }

    void add(char kind, std::array<Point, 3> points) {
        for (Point& p : points)
            p = m_state.matrix.map(p);
        if (kind == 'm' && !m_path.empty() && m_path.back().kind == 'm')
            m_path.pop_back();
        m_path.push_back({kind, points});
    }

    void paint(bool fill, bool stroke, bool evenOdd) {
        if (!m_path.empty() && m_path.back().kind == 'm')
            m_path.pop_back();
        if (!m_path.empty() && (fill || stroke)) {
            Path path;
            path.pieces = m_path;
            path.isFilled = fill;
            path.isStroked = stroke;
            path.isEvenOdd = evenOdd;
            const Matrix& m = m_state.matrix;
            path.width = m_state.width * std::sqrt(std::abs(m.a * m.d - m.b * m.c));
            path.isDashed = m_state.isDashed;
            path.fill = m_state.fill;
            path.stroke = m_state.stroke;
            path.clips = m_state.clips;
            const Bounds own = boundsOf(m_path);
            constexpr double kSlack = 0.01;
            path.isCut = own.left < m_state.clip.left - kSlack ||
                         own.bottom < m_state.clip.bottom - kSlack ||
                         own.right > m_state.clip.right + kSlack ||
                         own.top > m_state.clip.top + kSlack;
            for (const int layer : m_marks)
                if (layer >= 0)
                    path.layers.push_back(layer);
            m_page.paths.push_back(std::move(path));
        } else if (!m_path.empty() && !m_clips) {
            skip(QStringLiteral("paths neither filled nor stroked"));
        }
        if (m_clips) {
            ++m_state.clips;
            const Bounds more = boundsOf(m_path);
            Bounds& clip = m_state.clip;
            clip = {std::max(clip.left, more.left), std::max(clip.bottom, more.bottom),
                    std::min(clip.right, more.right), std::min(clip.top, more.top)};
            skip(m_path.size() == 5 ? QStringLiteral("clipping paths, with four corners")
                                    : QStringLiteral("clipping paths of another shape"));
        }
        m_clips = false;
        m_path.clear();
    }

    void drawObject(const QByteArray& name, const Dict& resources, int depth) {
        const Object object = m_file.resolve(named(m_file, resources, "XObject", name));
        const Stream* stream = object.stream();
        if (!stream)
            return skip(QStringLiteral("objects that are missing"));
        const Dict& dict = *stream->dict;
        const QByteArray kind = m_file.get(dict, "Subtype").name();
        if (kind == "Image")
            return skip(QStringLiteral("images"));
        if (kind != "Form" || depth >= kDeepestForm)
            return skip(QStringLiteral("objects of another kind"));
        const auto content = m_file.data(*stream);
        if (!content)
            return skip(QStringLiteral("forms that cannot be read"));
        const State saved = m_state;
        const std::vector<State> stack = std::exchange(m_stack, {});
        const std::vector<int> marks = m_marks;
        if (const auto m = numbers(m_file, m_file.get(dict, "Matrix"), 6))
            m_state.matrix =
                then({(*m)[0], (*m)[1], (*m)[2], (*m)[3], (*m)[4], (*m)[5]}, m_state.matrix);
        if (const auto group = dict.find("OC"); group != dict.end())
            m_marks.push_back(layerOf(group->second));
        ++m_state.clips; // its BBox
        const Object own = m_file.get(dict, "Resources");
        run(*content, own.dict() ? *own.dict() : resources, depth + 1);
        m_state = saved;
        m_stack = stack;
        m_marks = marks;
    }

    void skipInlineImage(Lexer& lexer, const QByteArray& content) {
        skip(QStringLiteral("images"));
        while (auto object = lexer.next())
            if (object->word() == "ID")
                break;
        // The data can hold anything, "EI" between spaces included; that is rare.
        qsizetype at = lexer.at();
        while ((at = content.indexOf("EI", at + 1)) >= 0) {
            const auto isGap = [&](qsizetype i) {
                return i >= content.size() || QByteArrayView(" \n\r\t").contains(content[i]);
            };
            if (isGap(at - 1) && isGap(at + 2))
                break;
        }
        lexer.moveTo(at < 0 ? content.size() : at + 2);
    }

    static QByteArray described(const QByteArray& space, const Array& operands) {
        QByteArray text = space;
        for (const Object& operand : operands)
            text += ' ' + (operand.number() ? QByteArray::number(*operand.number(), 'g', 6)
                                            : operand.name());
        return text;
    }

    void apply(const QByteArray& word, const Array& operands, const Dict& resources, int depth) {
        const auto n = [&](std::size_t i) {
            return i < operands.size() ? numberOf(operands[i]) : 0.0;
        };
        const auto p = [&](std::size_t i) { return Point{n(i), n(i + 1)}; };
        const auto needs = [&](std::size_t count) {
            if (operands.size() >= count)
                return true;
            skip(QStringLiteral("operators without their numbers"));
            return false;
        };
        // Drawing needs a current point; without one the file is damaged.
        const auto hasPoint = [&] {
            if (!m_path.empty())
                return true;
            skip(QStringLiteral("lines without a start"));
            return false;
        };

        if (word == "q") {
            if (m_stack.size() < kMostStates)
                m_stack.push_back(m_state);
        } else if (word == "Q") {
            if (!m_stack.empty()) {
                m_state = m_stack.back();
                m_stack.pop_back();
            }
        } else if (word == "cm") {
            if (needs(6))
                m_state.matrix = then({n(0), n(1), n(2), n(3), n(4), n(5)}, m_state.matrix);
        } else if (word == "w") {
            m_state.width = n(0);
        } else if (word == "d") {
            m_state.isDashed =
                !operands.empty() && operands[0].array() && !operands[0].array()->empty();
        } else if (word == "gs") {
            const Object setting =
                operands.empty()
                    ? Object{}
                    : m_file.resolve(named(m_file, resources, "ExtGState", operands[0].name()));
            if (setting.dict() && setting.dict()->contains("LW"))
                m_state.width = numberOf(m_file.get(*setting.dict(), "LW"), 1.0);
        } else if (word == "m") {
            if (needs(2)) {
                add('m', {p(0)});
                m_at = m_start = p(0);
            }
        } else if (word == "l") {
            if (needs(2) && hasPoint()) {
                reopen();
                add('l', {p(0)});
                m_at = p(0);
            }
        } else if (word == "c") {
            if (needs(6) && hasPoint())
                curve(p(0), p(2), p(4));
        } else if (word == "v") {
            if (needs(4) && hasPoint())
                curve(m_at, p(0), p(2));
        } else if (word == "y") {
            if (needs(4) && hasPoint())
                curve(p(0), p(2), p(2));
        } else if (word == "h") {
            close();
        } else if (word == "re") {
            if (needs(4)) {
                const double x = n(0), y = n(1), w = n(2), h = n(3);
                add('m', {Point{x, y}});
                add('l', {Point{x + w, y}});
                add('l', {Point{x + w, y + h}});
                add('l', {Point{x, y + h}});
                m_at = m_start = {x, y};
                close();
            }
        } else if (word == "S") {
            paint(false, true, false);
        } else if (word == "s") {
            close();
            paint(false, true, false);
        } else if (word == "f" || word == "F") {
            paint(true, false, false);
        } else if (word == "f*") {
            paint(true, false, true);
        } else if (word == "B") {
            paint(true, true, false);
        } else if (word == "B*") {
            paint(true, true, true);
        } else if (word == "b") {
            close();
            paint(true, true, false);
        } else if (word == "b*") {
            close();
            paint(true, true, true);
        } else if (word == "n") {
            paint(false, false, false);
        } else if (word == "W" || word == "W*") {
            m_clips = true;
        } else if (word == "g" || word == "rg" || word == "k") {
            m_state.fill = described(word, operands);
        } else if (word == "G" || word == "RG" || word == "K") {
            m_state.stroke = described(word.toLower(), operands);
        } else if (word == "cs") {
            m_state.fillSpace = operands.empty() ? QByteArray() : operands[0].name();
            m_state.fill = m_state.fillSpace;
        } else if (word == "CS") {
            m_state.strokeSpace = operands.empty() ? QByteArray() : operands[0].name();
            m_state.stroke = m_state.strokeSpace;
        } else if (word == "sc" || word == "scn") {
            m_state.fill = described(m_state.fillSpace, operands);
        } else if (word == "SC" || word == "SCN") {
            m_state.stroke = described(m_state.strokeSpace, operands);
        } else if (word == "Do") {
            if (!operands.empty())
                drawObject(operands[0].name(), resources, depth);
        } else if (word == "sh") {
            skip(QStringLiteral("shadings"));
        } else if (word == "Tj" || word == "TJ" || word == "'" || word == "\"") {
            skip(QStringLiteral("pieces of text"));
        } else if (word == "BMC") {
            m_marks.push_back(-1);
        } else if (word == "BDC") {
            int layer = -1;
            if (operands.size() == 2 && operands[0].name() == "OC")
                layer = layerOf(operands[1].name().isEmpty()
                                    ? operands[1]
                                    : named(m_file, resources, "Properties", operands[1].name()));
            m_marks.push_back(layer);
        } else if (word == "EMC") {
            if (!m_marks.empty())
                m_marks.pop_back();
        }
        // The rest sets how text and lines look, or belongs to Type 3 fonts.
    }

    void curve(Point first, Point second, Point end) {
        reopen();
        add('c', {first, second, end});
        m_at = end;
    }

    void close() {
        if (m_path.empty() || m_path.back().kind == 'h')
            return;
        m_path.push_back({'h', {}});
        m_at = m_start;
    }

    // After "h" a path goes on from its start, without an "m".
    void reopen() {
        if (m_path.back().kind == 'h')
            add('m', {m_start});
    }

    const File& m_file;
    Page& m_page;
    QHash<int, int> m_groups;
    State m_state;
    std::vector<State> m_stack;
    std::vector<int> m_marks; // the marked content around, with its layer or -1
    std::vector<Piece> m_path;
    Point m_at, m_start; // before the matrix
    bool m_clips = false;
};

} // namespace

Matrix then(const Matrix& m, const Matrix& n) {
    return {m.a * n.a + m.b * n.c, m.a * n.b + m.b * n.d,       m.c * n.a + m.d * n.c,
            m.c * n.b + m.d * n.d, m.e * n.a + m.f * n.c + n.e, m.e * n.b + m.f * n.d + n.f};
}

int pageCount(const File& file) {
    return static_cast<int>(pagesOf(file).size());
}

Page readPage(const File& file, int index) {
    Page page;
    const std::vector<Dict> pages = pagesOf(file);
    if (index < 0 || static_cast<std::size_t>(index) >= pages.size())
        return page;
    const Dict& dict = pages[static_cast<std::size_t>(index)];
    auto box = numbers(file, file.get(dict, "CropBox"), 4);
    if (!box)
        box = numbers(file, file.get(dict, "MediaBox"), 4);
    if (!box)
        box = std::vector<double>{0, 0, 612, 792};
    const double unit = numberOf(file.get(dict, "UserUnit"), 1.0);
    const double left = std::min((*box)[0], (*box)[2]), bottom = std::min((*box)[1], (*box)[3]);
    const double width = std::abs((*box)[2] - (*box)[0]) * unit;
    const double height = std::abs((*box)[3] - (*box)[1]) * unit;
    Matrix matrix{unit, 0, 0, unit, -left * unit, -bottom * unit};
    const int turns = ((static_cast<int>(numberOf(file.get(dict, "Rotate"))) / 90) % 4 + 4) % 4;
    if (turns == 1) // clockwise
        matrix = then(matrix, {0, -1, 1, 0, 0, width});
    else if (turns == 2)
        matrix = then(matrix, {-1, 0, 0, -1, width, height});
    else if (turns == 3)
        matrix = then(matrix, {0, 1, -1, 0, height, 0});
    page.width = turns % 2 == 0 ? width : height;
    page.height = turns % 2 == 0 ? height : width;

    // Several streams are one, and a word never goes across their border.
    QByteArray content;
    const Object contents = file.get(dict, "Contents");
    const auto append = [&](const Object& object) {
        if (const Stream* stream = object.stream())
            if (const auto bytes = file.data(*stream))
                content += *bytes + '\n';
    };
    if (contents.array())
        for (const Object& item : *contents.array())
            append(file.resolve(item));
    else
        append(contents);

    Interpreter interpreter(file, page);
    interpreter.start(matrix);
    const Object resources = file.get(dict, "Resources");
    interpreter.run(content, resources.dict() ? *resources.dict() : Dict{}, 0);
    if (const Object notes = file.get(dict, "Annots"); notes.array() && !notes.array()->empty())
        page.skipped[QStringLiteral("annotations")] = static_cast<int>(notes.array()->size());
    return page;
}

} // namespace pdf
