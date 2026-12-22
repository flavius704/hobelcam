// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/zip.h"
#include "json/json.h"

// The JSON of the entries in .hbl files, with errors like those of everything else in them.
namespace hobel::io {

using strictjson::JsonValue;
using strictjson::JsonWriter;
using strictjson::utf8Less;

struct ParsedJson {
    std::optional<FileError> error; // has an offset and no entry
    JsonValue root;
};

ParsedJson parseJson(QByteArray text);

} // namespace hobel::io
