// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>
#include <variant>
#include <vector>

// From the words typed after `hobel` to a call that has passed the registry, or to a text that
// was asked for. Nothing here knows any command but the two with a short form, project.batch and
// project.import.
namespace hobel::cli {

struct TypedCall {
    const doc::Command* command = nullptr;
    QString project;      // the path as it was typed
    QJsonObject args;     // files in it have absolute paths, as the host runs elsewhere
    QJsonObject controls; // those of doc::controlFields()
    // For `hobel batch`: the line of each step, counted from 1.
    std::vector<int> lines;
};

// What --help, --version and `hobel reference` print.
struct Information {
    QString text;
};

struct TypedError {
    doc::Error error;
    std::optional<int> line; // of `hobel batch`
};

// Reads standard input to its end. Called only for `hobel batch`.
using Input = std::function<doc::Result<QByteArray>()>;

std::variant<TypedCall, Information, TypedError>
readTyped(const doc::Registry& commands, const QStringList& words, const Input& input);

// Whether the words ask for JSON, also if there is something else wrong with them.
bool asksForJson(const QStringList& words);

// `--corner-radius` for corner_radius.
QString optionFor(const QString& argument);

} // namespace hobel::cli
