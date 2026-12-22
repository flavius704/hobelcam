// SPDX-License-Identifier: EUPL-1.2
#include "io/json.h"

namespace hobel::io {

ParsedJson parseJson(QByteArray text) {
    strictjson::ParsedJson parsed = strictjson::parseJson(std::move(text));
    if (!parsed.error)
        return {std::nullopt, std::move(parsed.root)};
    strictjson::JsonError& error = *parsed.error;
    return {FileError{std::move(error.code),
                      std::move(error.message),
                      {},
                      error.measured,
                      error.allowed,
                      error.offset},
            {}};
}

} // namespace hobel::io
