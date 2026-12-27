// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QJsonObject>
#include <QString>

#include <cassert>
#include <optional>
#include <utility>
#include <variant>

namespace hobel::doc {

// What a project can have too much of.
enum class ProjectLimit { Objects, Segments };

// Why a command was refused. Agents act on `code`, people read `message`, and
// `hint` says how to fix the call when that is known.
struct Error {
    // Stable, lower case with underscores, for example "out_of_range". Never
    // changed or translated once released.
    QString code;
    QString message;
    QString hint;
    // The argument at fault, or empty.
    QString argument;
    // In a batch, which step was refused, counted from zero.
    std::optional<int> step = std::nullopt;
    // What else a program needs to act on it, such as the ids that are at fault. The
    // protocol sends these beside the code.
    QJsonObject data = {};
    // Set if the project would go past this limit. A batch looks for the step that did, and it is
    // not sent.
    std::optional<ProjectLimit> limit = std::nullopt;

    friend bool operator==(const Error&, const Error&) = default;
};

// Either a value or an Error. std::expected would do the same but needs C++23.
template <typename T> class [[nodiscard]] Result {
public:
    Result(T value) : m_content(std::in_place_index<0>, std::move(value)) {}
    Result(Error error) : m_content(std::in_place_index<1>, std::move(error)) {}

    explicit operator bool() const { return m_content.index() == 0; }
    const T& value() const& {
        assert(*this);
        return *std::get_if<0>(&m_content);
    }
    T&& value() && {
        assert(*this);
        return std::move(*std::get_if<0>(&m_content));
    }
    const Error& error() const {
        assert(!*this);
        return *std::get_if<1>(&m_content);
    }

private:
    std::variant<T, Error> m_content;
};

} // namespace hobel::doc
