// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "hobel/host_call.h"
#include "hobel/typed_call.h"

#include <QByteArray>
#include <QJsonObject>
#include <QStringList>

// `hobel <group> <action> <project.hbl> ...`, made from the registry (see
// docs/command-line.md). It is a client like the window: a host carries out the command.
namespace hobel::cli {

// Listed in docs/command-line.md and in `hobel --help`. Scripts rely on them.
enum class Exit { Done = 0, Refused = 1, BadArguments = 2, MissingConverter = 3, Internal = 4 };

struct Answer {
    Exit exit = Exit::Done;
    QByteArray output;   // for stdout, only the result
    QByteArray messages; // for stderr
};

struct Setup {
    QString program; // the absolute path of `hobel`, to start hosts with
    Input input;
    CallTimes times;
};

// `words` are those after the name of the program.
Answer runCommandLine(const doc::Registry& commands, const QStringList& words, const Setup& setup);

// A failure around a command, for stderr in the form that `words` ask for.
Answer failure(const QStringList& words, Exit exit, const proto::RpcError& error);

// The result as people read it: a line for each field, in the order it is declared, and one
// for each item of a list of objects. Control characters from a file never reach the terminal.
QString readable(const std::vector<doc::Field>& fields, const QJsonObject& result);

} // namespace hobel::cli
