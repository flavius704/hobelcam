// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <vector>

// What an agent sees of the commands: a short list of tools for common work, and two that
// reach everything else. Descriptions and schemas come from the registry.
namespace hobel::mcp {

// Items in a list if the caller does not say how many. Commands give up to 1024, which fills
// an agent's memory.
inline constexpr int kShortList = 50;

struct Tool {
    enum class Kind { Command, DescribeCommands, RunCommand, ChangedIds };

    QString name;
    QString title;
    Kind kind = Kind::Command;
    const doc::Command* command = nullptr; // of Kind::Command
    // For checking a call and making the schema: the arguments that the tool takes, with
    // "project" or "path" before those of the command.
    doc::Command face;
    bool onlyReads = false;
    bool destroys = false; // what undo does not bring back

    QJsonObject description() const; // for tools/list
};

class Tools {
public:
    // The registry must outlive this.
    explicit Tools(const doc::Registry& commands);

    // Always in the same order.
    const std::vector<Tool>& all() const { return m_tools; }
    const Tool* find(const QString& name) const;

private:
    std::vector<Tool> m_tools;
};

// Advice for a model that is about to use the tools.
QString instructions(const QStringList& folders);

// All commands with their summaries, or everything about those named.
doc::Result<QJsonObject> describeCommands(const doc::Registry& commands, const QJsonArray& names);

// Puts kShortList for every "limit" that is not given, also in the steps of a batch.
QJsonObject withShortLists(const doc::Registry& commands, const doc::Command& command,
                           QJsonObject args);

// The result of a command from the reply of the host: the fields of the command, and for a
// change also the revision and what was created, changed and deleted. Long lists of ids are
// cut, also in the steps of a batch. "truncated" and "counts" say so for what was created, changed
// and deleted, and "ids_total" says how many "ids" there were. `args` are those of the call, which
// name the commands of the steps.
QJsonObject commandResult(const doc::Registry& commands, const doc::Command& command,
                          const QJsonObject& args, const QJsonObject& reply);

} // namespace hobel::mcp
