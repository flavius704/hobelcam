// SPDX-License-Identifier: EUPL-1.2
#include "io/pdf_content.h"

#include "geom/tolerance.h"

#include <QHash>
#include <QSet>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <memory>
#include <utility>

namespace hobel::io::pdf {
namespace {

using geom::Segment;
using geom::Transform;
using geom::Vec2;

constexpr int kDeepestForm = 16;
constexpr std::size_t kMostSaved = 1024;  // states and marks. Real files have about ten
constexpr std::size_t kMostOperands = 64; // 33 are allowed
// Of memory, for one instruction. No program writes one that takes a thousandth of it.
constexpr qint64 kMostForOperands = qint64(64) << 20;
constexpr qsizetype kLongestKind = 200;   // bytes, in a note
constexpr qint64 kWorkForName = 200;      // of a layer or colour space, for each stays known
constexpr qint64 kWorkForWord = 3; // beside its bytes: a short one takes as long as a long one
constexpr qint64 kWorkForInstruction = 16; // beside its words, as looking it up takes longer
constexpr qint64 kWorkForForm = 200;      // beside its bytes, so that empty ones cost something

enum class Operator {
    Move,
    Line,
    Curve,
    CurveFromHere,
    CurveToEnd,
    Close,
    Rectangle,
    Stroke,
    CloseStroke,
    Fill,
    FillStroke,
    CloseFillStroke,
    EndPath,
    Clip,
    Save,
    Restore,
    Matrix,
    Dash,
    Settings,
    StrokeSpace,
    FillSpace,
    StrokeColour,
    FillColour,
    StrokeGrey,
    FillGrey,
    StrokeRgb,
    FillRgb,
    StrokeCmyk,
    FillCmyk,
    Object,
    Shading,
    Text,
    Mark,
    MarkWith,
    EndMark,
    InlineImage,
    Ignored
};

const QHash<QByteArray, Operator>& operators() {
    static const QHash<QByteArray, Operator> all = [] {
        QHash<QByteArray, Operator> names{{"m", Operator::Move},
                                          {"l", Operator::Line},
                                          {"c", Operator::Curve},
                                          {"v", Operator::CurveFromHere},
                                          {"y", Operator::CurveToEnd},
                                          {"h", Operator::Close},
                                          {"re", Operator::Rectangle},
                                          {"S", Operator::Stroke},
                                          {"s", Operator::CloseStroke},
                                          {"f", Operator::Fill},
                                          {"F", Operator::Fill},
                                          {"f*", Operator::Fill},
                                          {"B", Operator::FillStroke},
                                          {"B*", Operator::FillStroke},
                                          {"b", Operator::CloseFillStroke},
                                          {"b*", Operator::CloseFillStroke},
                                          {"n", Operator::EndPath},
                                          {"W", Operator::Clip},
                                          {"W*", Operator::Clip},
                                          {"q", Operator::Save},
                                          {"Q", Operator::Restore},
                                          {"cm", Operator::Matrix},
                                          {"d", Operator::Dash},
                                          {"gs", Operator::Settings},
                                          {"CS", Operator::StrokeSpace},
                                          {"cs", Operator::FillSpace},
                                          {"SC", Operator::StrokeColour},
                                          {"SCN", Operator::StrokeColour},
                                          {"sc", Operator::FillColour},
                                          {"scn", Operator::FillColour},
                                          {"G", Operator::StrokeGrey},
                                          {"g", Operator::FillGrey},
                                          {"RG", Operator::StrokeRgb},
                                          {"rg", Operator::FillRgb},
                                          {"K", Operator::StrokeCmyk},
                                          {"k", Operator::FillCmyk},
                                          {"Do", Operator::Object},
                                          {"sh", Operator::Shading},
                                          {"Tj", Operator::Text},
                                          {"TJ", Operator::Text},
                                          {"'", Operator::Text},
                                          {"\"", Operator::Text},
                                          {"BMC", Operator::Mark},
                                          {"BDC", Operator::MarkWith},
                                          {"EMC", Operator::EndMark},
                                          {"BI", Operator::InlineImage}};
        // They change how lines and text look, but not where a path is.
        for (const char* const name :
             {"w",  "J",  "j",  "M",  "ri", "i",  "BT", "ET", "Tc", "Tw", "Tz", "TL", "Tf",
              "Tr", "Ts", "Td", "TD", "Tm", "T*", "d0", "d1", "MP", "DP", "BX", "EX"})
            names.insert(name, Operator::Ignored);
        return names;
    }();
    return all;
}

struct Colouring {
    ColourSpacePointer space = ColourSpace::grey();
    Paint paint;
};

struct State {
    Transform matrix;
    Colouring stroke, fill;
    bool isDashed = false;
    geom::Bounds clip;
    bool clipIsBox = true;
};

struct Form {
    std::shared_ptr<const Dictionary> dictionary;
    QByteArray content;
    std::optional<Groups::Membership> group;
};

std::vector<double> numbersOf(const Array* array) {
    std::vector<double> result;
    if (array)
        for (const Value& each : *array)
            result.push_back(each.number().value_or(0.0));
    return result;
}

bool contains(const geom::Bounds& outer, const geom::Bounds& inner) {
    // Programs write what is clipped and the clip with different rounding.
    constexpr double kGap = geom::tol::kJoinGap;
    return inner.empty() ||
           (inner.min.x >= outer.min.x - kGap && inner.min.y >= outer.min.y - kGap &&
            inner.max.x <= outer.max.x + kGap && inner.max.y <= outer.max.y + kGap);
}

geom::Bounds common(const geom::Bounds& a, const geom::Bounds& b) {
    return {{std::max(a.min.x, b.min.x), std::max(a.min.y, b.min.y)},
            {std::min(a.max.x, b.max.x), std::min(a.max.y, b.max.y)}};
}

geom::Bounds boundsOf(const std::vector<Subpath>& path) {
    geom::Bounds box;
    for (const Subpath& subpath : path)
        for (const Segment& segment : subpath.segments)
            box.include(segment.bounds());
    return box;
}

// A box with its sides along those of the sheet.
bool isBox(const std::vector<Subpath>& path) {
    if (path.size() != 1)
        return path.empty();
    int sides = 0;
    const auto isStraight = [&](Vec2 from, Vec2 to) {
        const bool isAcross = std::abs(from.y - to.y) <= geom::tol::kSamePoint;
        const bool isUp = std::abs(from.x - to.x) <= geom::tol::kSamePoint;
        sides += !(isAcross && isUp);
        return isAcross || isUp;
    };
    const std::vector<Segment>& all = path.front().segments;
    return std::ranges::all_of(all,
                               [&](const Segment& segment) {
                                   return segment.kind() == Segment::Kind::Line &&
                                          isStraight(segment.start(), segment.end());
                               }) &&
           isStraight(all.back().end(), all.front().start()) && sides <= 4;
}

// The place after the "EI" that ends a picture in the middle of the instructions. Its bytes can
// contain these letters as well, so what follows has to look like text.
qsizetype endOfImage(QByteArrayView content, qsizetype from) {
    for (qsizetype at = content.indexOf("EI", from); at >= 0; at = content.indexOf("EI", at + 1)) {
        const QByteArrayView after =
            content.sliced(at + 2, std::min<qsizetype>(content.size() - at - 2, 16));
        if (at > 0 && isSpace(content[at - 1]) && (after.empty() || isSpace(after.front())) &&
            std::ranges::all_of(after, [](char c) { return isSpace(c) || (c >= ' ' && c <= '~'); }))
            return at + 2;
    }
    return content.size();
}

class Drawing {
public:
    Drawing(File& file, const Groups& groups, const ContentOptions& options, ImportBuilder& builder,
            const std::function<bool(PaintedPath&&)>& paint)
        : m_file(file), m_groups(groups), m_builder(builder), m_paint(paint),
          m_workLeft(options.mostWork), m_mostWork(options.mostWork), m_paths(options.paths),
          m_pathsToSheet(options.pathsToSheet), m_pathsWithin(options.pathsWithin) {}

    bool draw(QByteArrayView content, const Value& resources, State state,
              std::optional<std::size_t> group, int depth);

    std::optional<Transform> matrixOf(const Dictionary& dictionary);

private:
    // One run through the instructions of a page or form.
    struct Run {
        QByteArrayView content;
        const Value& resources;
        State state;
        int depth;
        std::vector<Value> operands;
        std::vector<State> saved;
        std::size_t savedBeyond = 0;
        struct Mark {
            std::optional<std::size_t> group; // the layer that counts
            std::optional<qint64> path = {};  // where in m_paths what is painted next begins
            bool isPainted = false;           // that one already
        };
        std::vector<Mark> marks; // those not ended yet
        std::size_t marksBeyond = 0;
        std::vector<Subpath> path;
        std::optional<Vec2> start, current; // on the sheet
        bool startsAnew = true;             // the next line begins a new part of the path
        bool clips = false;
        qint64 segments = 0; // of the path
    };

    bool carryOut(Operator what, Run& run, Lexer& lexer);
    bool addSegment(Run& run, const Segment& segment);
    bool close(Run& run);
    std::vector<Subpath> takePath(Run& run);
    bool finish(Run& run, bool stroke, bool fill);
    std::optional<qint64> exactPathAt(const QByteArray& mark) const;
    std::optional<bool> makeExactPath(Run& run, qint64 from);
    std::optional<bool> readExactPath(Run& run, const char*& at);
    bool isAlike(const geom::Bounds& exact, const geom::Bounds& rounded) const;
    bool drawObject(Run& run);
    void clipTo(State& state, const std::vector<Subpath>& path);
    void setSpace(Run& run, Colouring& colouring);
    void setColour(Run& run, Colouring& colouring);
    void setDevice(Run& run, Colouring& colouring, const ColourSpacePointer& space);
    void readSettings(Run& run);
    std::optional<std::size_t> innerGroup(std::optional<std::size_t> outer,
                                          const std::optional<Groups::Membership>& inner);
    std::shared_ptr<const Form> formAt(const Value& reference, Stream&& stream);
    void mistake() { m_builder.note("instructions"); }
    bool work(qint64 amount);

    // The things of one kind that the page has given names, or null.
    std::shared_ptr<const Dictionary> resources(const Run& run, const char* kind) {
        if (!run.resources.dictionary())
            return nullptr;
        const Value all = m_file.resolved(*run.resources.dictionary(), kind);
        const auto* const it = std::get_if<std::shared_ptr<const Dictionary>>(&all.value);
        return it ? *it : nullptr;
    }
    Value named(const Run& run, const char* kind, const QByteArray& name) {
        const auto all = resources(run, kind);
        return all ? entry(*all, name.constData()) : Value{};
    }

    File& m_file;
    const Groups& m_groups;
    ImportBuilder& m_builder;
    const std::function<bool(PaintedPath&&)>& m_paint;
    qint64 m_workLeft;
    qint64 m_mostWork;
    QByteArrayView m_paths;
    Transform m_pathsToSheet;
    double m_pathsWithin;
    QHash<qint64, std::shared_ptr<const Form>> m_forms;
    QSet<qint64> m_open; // the forms that are being drawn
    // By the dictionary that names them, which is kept so that its address stays its own.
    struct NamedSpace {
        std::shared_ptr<const Dictionary> owner;
        ColourSpacePointer space;
    };
    QHash<std::pair<const void*, QByteArray>, NamedSpace> m_spaces;
    struct NamedGroup {
        std::shared_ptr<const Dictionary> owner;
        std::optional<Groups::Membership> membership;
    };
    QHash<std::pair<const void*, QByteArray>, NamedGroup> m_namedGroups;
    qint64 m_segments = 0; // of the paths that are being made, also in the forms around this one
};

bool Drawing::work(qint64 amount) {
    m_workLeft -= amount;
    if (m_workLeft >= 0)
        return true;
    m_builder.fail(
        "limit",
        QStringLiteral("The page takes more work than %1 bytes of instructions.").arg(m_mostWork));
    return false;
}

std::optional<Transform> Drawing::matrixOf(const Dictionary& dictionary) {
    const Value matrix = m_file.resolved(dictionary, "Matrix");
    if (matrix.isNull())
        return Transform{};
    const Array* const all = matrix.array();
    if (!all || all->size() != 6)
        return {};
    std::array<double, 6> v{};
    for (std::size_t i = 0; i < v.size(); ++i)
        v[i] = m_file.resolved((*all)[i]).number().value_or(0.0);
    return Transform{v[0], v[1], v[2], v[3], v[4], v[5]};
}

bool Drawing::draw(QByteArrayView content, const Value& resources, State state,
                   std::optional<std::size_t> group, int depth) {
    if (!work(content.size() + kWorkForForm))
        return false;
    Run run{content, resources, std::move(state), depth, {}, {}, 0, {{group}}, 0, {}, {}, {},
            true,    false};
    Lexer lexer(content, Lexer::References::Unread);
    // For each instruction again, as they are given back after it.
    qint64 takenBefore = 0;
    lexer.takeAtMost(kMostForOperands);
    qint64 paid = 0;
    const auto pay = [&] {
        const qint64 due = kWorkForWord * lexer.reads() + lexer.readAgain();
        return work(due - std::exchange(paid, due));
    };
    while (auto next = lexer.nextOfSeveral()) {
        if (lexer.takeBadNumber())
            mistake();
        if (!pay())
            return false;
        const QByteArray word = next->word();
        if (word.isEmpty()) {
            // Not one by one, as all the others move.
            if (run.operands.size() == 2 * kMostOperands)
                run.operands.erase(run.operands.begin(), run.operands.begin() + kMostOperands);
            run.operands.push_back(std::move(*next));
            continue;
        }
        if (!work(kWorkForInstruction))
            return false;
        const auto found = operators().constFind(word);
        if (found == operators().cend())
            mistake();
        else if (!carryOut(*found, run, lexer))
            return false;
        if (lexer.taken() - takenBefore > kMostForOperands)
            mistake(); // Some were left out.
        run.operands.clear();
        lexer.forgetParts();
        takenBefore = lexer.taken();
        lexer.takeAtMost(kMostForOperands);
    }
    takePath(run); // one that was never painted no longer counts
    return pay();
}

bool Drawing::carryOut(Operator what, Run& run, Lexer& lexer) {
    State& state = run.state;
    // The last operands count, if there are too many.
    const auto numbers = [&]<std::size_t N>(std::array<double, N>& into) {
        if (run.operands.size() < N)
            return false;
        for (std::size_t i = 0; i < N; ++i) {
            const auto value = run.operands[run.operands.size() - N + i].number();
            if (!value)
                return false;
            into[i] = *value;
        }
        return true;
    };
    const auto point = [&](double x, double y) { return state.matrix(Vec2{x, y}); };

    switch (what) {
    case Operator::Move: {
        std::array<double, 2> v{};
        if (!numbers(v)) {
            mistake();
            return true;
        }
        run.start = run.current = point(v[0], v[1]);
        run.startsAnew = true;
        return true;
    }
    case Operator::Line: {
        std::array<double, 2> v{};
        if (!numbers(v) || !run.current) {
            mistake();
            return true;
        }
        return addSegment(run, Segment::line(*run.current, point(v[0], v[1])));
    }
    case Operator::Curve: {
        std::array<double, 6> v{};
        if (!numbers(v) || !run.current) {
            mistake();
            return true;
        }
        return addSegment(run, Segment::cubic(*run.current, point(v[0], v[1]), point(v[2], v[3]),
                                              point(v[4], v[5])));
    }
    case Operator::CurveFromHere:
    case Operator::CurveToEnd: {
        std::array<double, 4> v{};
        if (!numbers(v) || !run.current) {
            mistake();
            return true;
        }
        const Vec2 given = point(v[0], v[1]);
        const Vec2 end = point(v[2], v[3]);
        return addSegment(run, what == Operator::CurveFromHere
                                   ? Segment::cubic(*run.current, *run.current, given, end)
                                   : Segment::cubic(*run.current, given, end, end));
    }
    case Operator::Close:
        return close(run);
    case Operator::Rectangle: {
        std::array<double, 4> v{};
        if (!numbers(v)) {
            mistake();
            return true;
        }
        const std::array corners{point(v[0], v[1]), point(v[0] + v[2], v[1]),
                                 point(v[0] + v[2], v[1] + v[3]), point(v[0], v[1] + v[3])};
        run.start = run.current = corners[0];
        run.startsAnew = true;
        for (std::size_t i = 1; i < corners.size(); ++i)
            if (!addSegment(run, Segment::line(corners[i - 1], corners[i])))
                return false;
        return close(run);
    }
    case Operator::Stroke:
        return finish(run, true, false);
    case Operator::CloseStroke:
        return close(run) && finish(run, true, false);
    case Operator::Fill:
        return finish(run, false, true);
    case Operator::FillStroke:
        return finish(run, true, true);
    case Operator::CloseFillStroke:
        return close(run) && finish(run, true, true);
    case Operator::EndPath:
        return finish(run, false, false);
    case Operator::Clip:
        run.clips = true; // from after the path is painted
        return true;
    case Operator::Save:
        if (run.saved.size() < kMostSaved)
            run.saved.push_back(state);
        else
            ++run.savedBeyond;
        return true;
    case Operator::Restore:
        if (run.savedBeyond > 0) {
            --run.savedBeyond;
        } else if (run.saved.empty()) {
            mistake();
        } else {
            state = std::move(run.saved.back());
            run.saved.pop_back();
        }
        return true;
    case Operator::Matrix: {
        std::array<double, 6> v{};
        if (numbers(v))
            state.matrix = compose(state.matrix, Transform{v[0], v[1], v[2], v[3], v[4], v[5]});
        else
            mistake();
        return true;
    }
    case Operator::Dash: {
        const Array* const lengths =
            run.operands.size() < 2 ? nullptr : run.operands[run.operands.size() - 2].array();
        if (!lengths)
            mistake();
        else
            state.isDashed =
                std::ranges::any_of(numbersOf(lengths), [](double x) { return x > 0; });
        return true;
    }
    case Operator::Settings:
        readSettings(run);
        return true;
    case Operator::StrokeSpace:
        setSpace(run, state.stroke);
        return true;
    case Operator::FillSpace:
        setSpace(run, state.fill);
        return true;
    case Operator::StrokeColour:
        setColour(run, state.stroke);
        return true;
    case Operator::FillColour:
        setColour(run, state.fill);
        return true;
    case Operator::StrokeGrey:
        setDevice(run, state.stroke, ColourSpace::grey());
        return true;
    case Operator::FillGrey:
        setDevice(run, state.fill, ColourSpace::grey());
        return true;
    case Operator::StrokeRgb:
        setDevice(run, state.stroke, ColourSpace::rgb());
        return true;
    case Operator::FillRgb:
        setDevice(run, state.fill, ColourSpace::rgb());
        return true;
    case Operator::StrokeCmyk:
        setDevice(run, state.stroke, ColourSpace::cmyk());
        return true;
    case Operator::FillCmyk:
        setDevice(run, state.fill, ColourSpace::cmyk());
        return true;
    case Operator::Object:
        return drawObject(run);
    case Operator::Shading:
        m_builder.note("unsupported", QStringLiteral("shading"));
        return true;
    case Operator::Text:
        m_builder.note("unsupported", QStringLiteral("text"));
        return true;
    case Operator::Mark:
    case Operator::MarkWith: {
        Run::Mark mark = run.marks.back();
        if (what == Operator::MarkWith && run.operands.size() >= 2 &&
            run.operands[run.operands.size() - 2].name() == "OC") {
            const QByteArray name = run.operands.back().name();
            if (const auto all = resources(run, "Properties")) {
                const std::pair<const void*, QByteArray> key(all.get(), name);
                auto known = m_namedGroups.constFind(key);
                if (known == m_namedGroups.cend()) {
                    if (!work(kWorkForName))
                        return false;
                    known = m_namedGroups.insert(
                        key, {all, m_groups.of(m_file, entry(*all, name.constData()))});
                }
                mark.group = innerGroup(mark.group, known->membership);
            }
        }
        if (what == Operator::Mark && !run.operands.empty())
            if (const auto from = exactPathAt(run.operands.back().name())) {
                mark.path = from;
                mark.isPainted = false;
            }
        if (run.marks.size() < kMostSaved)
            run.marks.push_back(mark);
        else
            ++run.marksBeyond;
        return true;
    }
    case Operator::EndMark:
        if (run.marksBeyond > 0)
            --run.marksBeyond;
        else if (run.marks.size() > 1)
            run.marks.pop_back();
        else
            mistake();
        return true;
    case Operator::InlineImage: {
        m_builder.note("unsupported", QStringLiteral("image"));
        while (const auto next = lexer.next())
            if (next->word() == "ID")
                break;
        lexer.moveTo(endOfImage(run.content, lexer.at()));
        return true;
    }
    case Operator::Ignored:
        return true;
    }
    return true;
}

// ---- Paths

bool Drawing::addSegment(Run& run, const Segment& segment) {
    if (run.startsAnew)
        run.path.emplace_back();
    run.startsAnew = false;
    run.path.back().segments.push_back(segment);
    run.current = segment.end();
    ++run.segments;
    return m_builder.hasRoomFor(++m_segments);
}

bool Drawing::close(Run& run) {
    // Twice does no harm, and a point alone has nothing to close.
    if (run.startsAnew || run.path.empty())
        return true;
    const bool goesOn =
        run.current == run.start || addSegment(run, Segment::line(*run.current, *run.start));
    run.path.back().closed = true;
    run.startsAnew = true;
    return goesOn;
}

std::vector<Subpath> Drawing::takePath(Run& run) {
    m_segments -= std::exchange(run.segments, 0);
    return std::exchange(run.path, {});
}

bool Drawing::finish(Run& run, bool stroke, bool fill) {
    std::vector<Subpath> path = takePath(run);
    const bool isPoint = path.empty() && run.start;
    const bool clips = std::exchange(run.clips, false);
    run.start = run.current = std::nullopt;
    run.startsAnew = true;
    if (path.empty()) {
        if (isPoint && (stroke || fill))
            m_builder.note("vanished", QStringLiteral("path"));
        return true;
    }
    State& state = run.state;
    stroke = stroke && !state.stroke.paint.isNothing;
    fill = fill && !state.fill.paint.isNothing;
    const State before = state;
    if (clips)
        clipTo(state, path);
    if (!stroke && !fill) {
        if (!clips)
            m_builder.note("invisible", QStringLiteral("path"));
        return true;
    }
    PaintedPath painted;
    painted.isClipped = !before.clipIsBox || !contains(before.clip, boundsOf(path));
    painted.subpaths = std::move(path);
    // Ghostscript keeps some forms once for all their uses, and what is written between their marks
    // is only the place of the first one.
    if (Run::Mark& mark = run.marks.back(); mark.path && run.depth == 0) {
        if (mark.isPainted)
            return true;
        const auto isMade = makeExactPath(run, *mark.path);
        std::vector<Subpath> exact = takePath(run);
        run.start = run.current = std::nullopt;
        run.startsAnew = true;
        if (isMade && !*isMade)
            return false;
        painted.isExact = isMade && isAlike(boundsOf(exact), boundsOf(painted.subpaths));
        if (painted.isExact)
            painted.subpaths = std::move(exact);
        mark.isPainted = painted.isExact;
    }
    if (stroke)
        painted.stroke = before.stroke.paint;
    if (fill)
        painted.fill = before.fill.paint;
    painted.isDashed = stroke && before.isDashed;
    painted.group = run.marks.back().group;
    return m_paint(std::move(painted));
}

std::optional<qint64> Drawing::exactPathAt(const QByteArray& mark) const {
    const QByteArrayView start = "HobelPath";
    if (!mark.startsWith(start))
        return {};
    bool isNumber = false;
    const qint64 from = mark.sliced(start.size()).toLongLong(&isNumber);
    if (!isNumber || from < 0 || from >= m_paths.size())
        return {};
    return from;
}

bool Drawing::isAlike(const geom::Bounds& exact, const geom::Bounds& rounded) const {
    return !exact.empty() && !rounded.empty() &&
           geom::distance(exact.min, rounded.min) <= m_pathsWithin &&
           geom::distance(exact.max, rounded.max) <= m_pathsWithin;
}

// Makes the path of the run. False if it was stopped, and nothing if it is not one.
std::optional<bool> Drawing::makeExactPath(Run& run, qint64 from) {
    const char* const begin = m_paths.data() + from;
    const char* at = begin;
    const auto isMade = readExactPath(run, at);
    // Also if it was none, or a damaged one could be read again and again.
    return work(at - begin) ? isMade : false;
}

std::optional<bool> Drawing::readExactPath(Run& run, const char*& at) {
    const char* const end = m_paths.data() + m_paths.size();
    while (end - at >= 2 && *at != 'e') {
        const char what = *at;
        at += 2;
        const std::size_t count = what == 'c' ? 3 : what == 'm' || what == 'l' ? 1 : 0;
        std::array<Vec2, 3> points;
        for (std::size_t i = 0; i < count; ++i) {
            std::array<qint64, 2> steps{};
            for (qint64& step : steps) {
                const auto read = std::from_chars(at, end, step);
                if (read.ec != std::errc() || read.ptr == end)
                    return {};
                at = read.ptr + 1;
            }
            points[i] = m_pathsToSheet(Vec2{double(steps[0]), double(steps[1])});
        }
        bool goesOn = true;
        if (what == 'm') {
            run.start = run.current = points[0];
            run.startsAnew = true;
        } else if (!run.current) {
            return {};
        } else if (what == 'l') {
            goesOn = addSegment(run, Segment::line(*run.current, points[0]));
        } else if (what == 'c') {
            goesOn = addSegment(run, Segment::cubic(*run.current, points[0], points[1], points[2]));
        } else if (what == 'h') {
            goesOn = close(run);
        } else {
            return {};
        }
        if (!goesOn)
            return false;
    }
    if (at == end || *at != 'e')
        return {};
    return true;
}

void Drawing::clipTo(State& state, const std::vector<Subpath>& path) {
    state.clip = common(state.clip, boundsOf(path));
    state.clipIsBox = state.clipIsBox && isBox(path);
}

// ---- Colours and settings

void Drawing::setDevice(Run& run, Colouring& colouring, const ColourSpacePointer& space) {
    colouring.space = space;
    setColour(run, colouring);
}

void Drawing::setSpace(Run& run, Colouring& colouring) {
    if (run.operands.empty()) {
        mistake();
        return;
    }
    const auto all = resources(run, "ColorSpace");
    const std::pair<const void*, QByteArray> key(all.get(), run.operands.back().name());
    auto known = m_spaces.constFind(key);
    if (known == m_spaces.cend()) {
        if (!work(kWorkForName))
            return;
        known = m_spaces.insert(
            key, {all, ColourSpace::from(m_file, Value{Name{key.second}}, all.get())});
    }
    colouring.space = known->space;
    if (colouring.space && !work(colouring.space->work()))
        return;
    colouring.paint = colouring.space ? colouring.space->first() : Paint{};
    if (!colouring.space)
        mistake();
}

void Drawing::setColour(Run& run, Colouring& colouring) {
    std::vector<double> values;
    for (const Value& each : run.operands)
        if (const auto value = each.number())
            values.push_back(*value);
    if (values.empty() && (run.operands.empty() || run.operands.back().name().isEmpty())) {
        mistake();
        return;
    }
    // Of a space that is not known, the number of values tells what it most likely is.
    if (!colouring.space)
        colouring.space = values.size() == 3   ? ColourSpace::rgb()
                          : values.size() == 4 ? ColourSpace::cmyk()
                                               : ColourSpace::grey();
    if (work(colouring.space->work()))
        colouring.paint = colouring.space->paint(values);
}

void Drawing::readSettings(Run& run) {
    const Value settings =
        run.operands.empty() ? Value{}
                             : m_file.resolved(named(run, "ExtGState", run.operands.back().name()));
    if (!settings.dictionary()) {
        mistake();
        return;
    }
    const Value dash = m_file.resolved(*settings.dictionary(), "D");
    if (!dash.array() || dash.array()->empty())
        return;
    const Value lengths = m_file.resolved(dash.array()->front());
    if (const Array* const all = lengths.array())
        run.state.isDashed = std::ranges::any_of(
            all->begin(), all->begin() + std::min<std::ptrdiff_t>(std::ssize(*all), 64),
            [](const Value& each) { return each.number().value_or(0.0) > 0.0; });
}

// ---- Layers and forms

std::optional<std::size_t> Drawing::innerGroup(std::optional<std::size_t> outer,
                                               const std::optional<Groups::Membership>& inner) {
    if (!inner)
        return outer;
    if (inner->byRule)
        m_builder.note("layer_rules");
    // What is in a hidden layer stays hidden, whatever layer is in it.
    const bool staysHidden = outer && !m_groups.all()[*outer].visible;
    return staysHidden ? outer : inner->group;
}

std::shared_ptr<const Form> Drawing::formAt(const Value& reference, Stream&& stream) {
    const qint64 number = reference.reference() ? reference.reference()->number : -1;
    if (const auto known = m_forms.constFind(number); known != m_forms.cend())
        return *known;
    auto form = std::make_shared<Form>();
    form->dictionary = stream.dictionary;
    const auto content = m_file.unpacked(stream);
    if (content)
        form->content = content->bytes;
    if (!content || !content->isWhole)
        m_builder.note("damaged_parts");
    if (const Value& own = entry(*form->dictionary, "OC"); !own.isNull())
        form->group = m_groups.of(m_file, own);
    m_forms.insert(number, form);
    return form;
}

bool Drawing::drawObject(Run& run) {
    const QByteArray name = run.operands.empty() ? QByteArray() : run.operands.back().name();
    const Value reference = named(run, "XObject", name);
    auto stream = m_file.stream(reference);
    if (!stream || !stream->dictionary) {
        m_builder.note("missing_form", QString::fromUtf8(name));
        return true;
    }
    const QByteArray kind = m_file.resolved(*stream->dictionary, "Subtype").name();
    if (kind != "Form") {
        // One can be drawn very often, and its kind be a name of any length.
        m_builder.note("unsupported", kind == "Image" ? QStringLiteral("image")
                                                      : QString::fromUtf8(kind.left(kLongestKind)));
        return true;
    }
    const qint64 number = reference.reference() ? reference.reference()->number : -1;
    if (run.depth >= kDeepestForm || m_open.contains(number)) {
        m_builder.note("recursive_form", QString::fromUtf8(name));
        return true;
    }
    const std::shared_ptr<const Form> form = formAt(reference, std::move(*stream));
    const Dictionary& dictionary = *form->dictionary;
    const auto matrix = matrixOf(dictionary);
    if (!matrix) {
        m_builder.note("invalid", QStringLiteral("form"));
        return true;
    }
    State state = run.state;
    state.matrix = compose(state.matrix, *matrix);
    const Value box = m_file.resolved(dictionary, "BBox");
    if (box.array() && box.array()->size() == 4) {
        std::array<double, 4> v{};
        for (std::size_t i = 0; i < v.size(); ++i)
            v[i] = m_file.resolved((*box.array())[i]).number().value_or(0.0);
        const std::array corners{Vec2{v[0], v[1]}, Vec2{v[2], v[1]}, Vec2{v[2], v[3]},
                                 Vec2{v[0], v[3]}};
        Subpath outline;
        for (std::size_t i = 1; i < corners.size(); ++i)
            outline.segments.push_back(
                Segment::line(state.matrix(corners[i - 1]), state.matrix(corners[i])));
        clipTo(state, {outline});
    }
    const std::optional<std::size_t> group = innerGroup(run.marks.back().group, form->group);
    Value inner = m_file.resolved(dictionary, "Resources");
    if (!inner.dictionary()) // old files leave them to the page
        inner = run.resources;
    m_open.insert(number);
    // They can be large, and each form in a form has its own.
    run.operands.clear();
    const bool goesOn = draw(form->content, inner, std::move(state), group, run.depth + 1);
    m_open.remove(number);
    return goesOn;
}

} // namespace

bool drawPage(File& file, const Page& page, const Groups& groups, const ContentOptions& options,
              ImportBuilder& builder, const std::function<bool(PaintedPath&&)>& paint) {
    QByteArray content;
    const auto take = [&](const Value& reference) {
        const auto stream = file.stream(reference);
        const auto part = stream ? file.unpacked(*stream) : std::nullopt;
        if (part)
            content += part->bytes;
        // An instruction never reaches from one part into the next.
        content += '\n';
        if (!part || !part->isWhole)
            builder.note("damaged_parts");
    };
    const Value& contents = entry(*page.dictionary, "Contents");
    const Value list = file.resolved(contents);
    if (const Array* const all = list.array())
        std::ranges::for_each(*all, take);
    else if (!contents.isNull()) // a page may be empty
        take(contents);

    Drawing drawing(file, groups, options, builder, paint);
    State state;
    state.matrix = options.toSheet;
    state.clip = options.page;
    const Value resources = file.resolved(page.resources);
    return drawing.draw(content, resources, std::move(state), {}, 0);
}

} // namespace hobel::io::pdf
