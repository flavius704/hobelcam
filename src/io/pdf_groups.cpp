// SPDX-License-Identifier: EUPL-1.2
#include "io/pdf_groups.h"

#include <QSet>
#include <QStringDecoder>

#include <algorithm>
#include <array>

namespace hobel::io::pdf {
namespace {

constexpr int kDeepestOrder = 32;
constexpr int kMostSteps = 1'000'000;

// Where PDFDocEncoding differs from Latin-1 (annex D.3).
constexpr std::array<char16_t, 8> kFrom18{0x02D8, 0x02C7, 0x02C6, 0x02D9,
                                          0x02DD, 0x02DB, 0x02DA, 0x02DC};
constexpr std::array<char16_t, 33> kFrom80{
    0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x0192, 0x2044, 0x2039, 0x203A, 0x2212,
    0x2030, 0x201E, 0x201C, 0x201D, 0x2018, 0x2019, 0x201A, 0x2122, 0xFB01, 0xFB02, 0x0141,
    0x0152, 0x0160, 0x0178, 0x017D, 0x0131, 0x0142, 0x0153, 0x0161, 0x017E, 0xFFFD, 0x20AC};

// The groups in the order of the file, with those in lists inside the list.
// `steps` keeps a list that contains itself several times from taking forever.
void collect(File& file, const Value& value, int depth, int& steps, std::vector<qint64>& into) {
    // Counted for the whole file too: each name of a rule goes through its list again.
    if (--steps < 0 || !file.charge(1))
        return;
    // Asked before it is resolved: a group is known by its number.
    if (const Reference* const reference = value.reference())
        if (file.resolved(value).dictionary()) {
            into.push_back(reference->number);
            return;
        }
    const Value list = file.resolved(value);
    if (const Array* const all = list.array(); all && depth < kDeepestOrder)
        for (const Value& each : *all)
            collect(file, each, depth + 1, steps, into);
}

} // namespace

QString textFrom(const QByteArray& bytes) {
    if (bytes.startsWith("\xFE\xFF") || bytes.startsWith("\xFF\xFE")) {
        QStringDecoder decode(QStringDecoder::Utf16, QStringDecoder::Flag::Stateless);
        return decode(bytes);
    }
    if (bytes.startsWith("\xEF\xBB\xBF"))
        return QString::fromUtf8(bytes.sliced(3));
    QString text;
    for (const char c : bytes) {
        const auto code = static_cast<unsigned char>(c);
        if (code >= 0x18 && code < 0x18 + kFrom18.size())
            text += QChar(kFrom18[code - 0x18U]);
        else if (code >= 0x80 && code < 0x80 + kFrom80.size())
            text += QChar(kFrom80[code - 0x80U]);
        else
            text += QChar(char16_t(code));
    }
    return text;
}

Groups::Groups(File& file) {
    const Value properties = file.resolved(file.catalog(), "OCProperties");
    if (!properties.dictionary())
        return;
    const Value initial = file.resolved(*properties.dictionary(), "D");
    static const Dictionary none;
    const Dictionary& settings = initial.dictionary() ? *initial.dictionary() : none;
    const auto list = [&](const Dictionary& from, const char* key) {
        std::vector<qint64> numbers;
        int steps = kMostSteps;
        collect(file, entry(from, key), 0, steps, numbers);
        return numbers;
    };
    std::vector<qint64> order = list(settings, "Order");
    std::ranges::reverse(order);
    // Those that are missing there have no place in the list the user sees.
    const std::vector<qint64> all = list(*properties.dictionary(), "OCGs");
    order.insert(order.end(), all.begin(), all.end());

    const bool visible = file.resolved(settings, "BaseState").name() != "OFF";
    for (const qint64 number : order) {
        if (m_byNumber.contains(number))
            continue;
        const Value group = file.resolved(Value{Reference{number, 0}});
        const Value name = file.resolved(*group.dictionary(), "Name");
        // Many can point to one name, and each keeps its own copy.
        if (name.string() && !file.charge(name.string()->size()))
            break;
        m_byNumber.insert(number, m_all.size());
        m_all.push_back({name.string() ? textFrom(*name.string()).trimmed() : QString(), visible});
    }
    const auto each = [&](const char* key, auto&& change) {
        for (const qint64 number : list(settings, key))
            if (const auto it = m_byNumber.constFind(number); it != m_byNumber.cend())
                change(m_all[*it]);
    };
    each("ON", [](Group& group) { group.visible = true; });
    each("OFF", [](Group& group) { group.visible = false; });
    each("Locked", [](Group& group) { group.locked = true; });
}

std::optional<Groups::Membership> Groups::of(File& file, const Value& reference) const {
    if (const Reference* const it = reference.reference())
        if (const auto known = m_byNumber.constFind(it->number); known != m_byNumber.cend())
            return Membership{*known, false};
    const Value rule = file.resolved(reference);
    if (!rule.dictionary())
        return {};
    const Value& groups = entry(*rule.dictionary(), "OCGs");
    std::vector<qint64> numbers;
    int steps = kMostSteps;
    collect(file, groups, 0, steps, numbers);
    for (const qint64 number : numbers)
        if (const auto known = m_byNumber.constFind(number); known != m_byNumber.cend()) {
            const QByteArray policy = file.resolved(*rule.dictionary(), "P").name();
            const bool isPlain = numbers.size() == 1 && policy != "AllOff" && policy != "AnyOff" &&
                                 entry(*rule.dictionary(), "VE").isNull();
            return Membership{*known, !isPlain};
        }
    return {};
}

} // namespace hobel::io::pdf
