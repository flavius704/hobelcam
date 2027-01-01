// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/project_client.h"

#include <cstdint>
#include <memory>
#include <optional>

namespace hobel::test {

// Asks the host something, and says once it has answered and the window shows everything that had
// happened until then. What another program did is in the answer before it is in the picture, so
// it is not enough that the window shows all it knows of.
class UpToDate {
public:
    explicit UpToDate(shell::ProjectClient& client) {
        client.command(QStringLiteral("project.info"), {}, [at = m_answered](const auto& outcome) {
            const auto* result = std::get_if<QJsonObject>(&outcome);
            *at = result ? result->value(QStringLiteral("revision")).toInteger() : 0;
        });
    }
    bool isAnswered() const { return m_answered->has_value(); }
    // A project that is started again has another client.
    bool isShownBy(const shell::ProjectClient& client) const {
        return isAnswered() && client.view() && client.view()->revision >= **m_answered &&
               client.view()->revision == client.seen();
    }

private:
    std::shared_ptr<std::optional<std::int64_t>> m_answered =
        std::make_shared<std::optional<std::int64_t>>();
};

} // namespace hobel::test
