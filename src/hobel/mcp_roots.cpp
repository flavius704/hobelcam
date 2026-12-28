// SPDX-License-Identifier: EUPL-1.2
#include "hobel/mcp_roots.h"

#include "doc/system_path.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>

#include <algorithm>
#include <utility>

namespace hobel::mcp {
namespace {

using doc::Error;
using doc::Field;
using doc::Result;
using doc::ValueType;

QString text(const char* ascii) {
    return QString::fromLatin1(ascii);
}

bool isWithin(const QString& path, const QString& folder) {
    return path == folder || path.startsWith(folder.endsWith(u'/') ? folder : folder + u'/');
}

// Follows the links of the part that exists. Empty if a link leads nowhere: writing through it
// would make a file at a place that was not looked at. So it is with a place whose name cannot be
// told, as that is a name of another one.
QString resolved(const QString& absolute) {
    QString at = QDir::cleanPath(absolute);
    QString rest;
    while (true) {
        const QFileInfo info(at);
        if (info.exists()) {
            const QString real = doc::behindLinks(at).value_or(QString());
            if (real.isEmpty() || rest.isEmpty())
                return real;
            return (real.endsWith(u'/') ? real : real + u'/') + rest;
        }
        const QString above = info.path();
        if (info.isSymLink() || above == at)
            return {};
        rest = rest.isEmpty() ? info.fileName() : info.fileName() + u'/' + rest;
        at = above;
    }
}

} // namespace

Result<Roots> Roots::of(const QStringList& folders) {
    if (folders.isEmpty())
        return Error{text("missing_argument"),
                     text("At least one directory is needed."),
                     text("Give it with --root <directory>."),
                     {}};
    QStringList real;
    for (const QString& folder : folders) {
        const QFileInfo info(folder);
        if (folder.isEmpty() || !info.isDir())
            return Error{text("not_found"), text("%1 is not a directory.").arg(folder), {}, {}};
        const auto end = doc::behindLinks(folder);
        if (!end)
            return Error{text("invalid_path"),
                         text("%1 leads to a directory whose name is not UTF-8.").arg(folder),
                         {},
                         {}};
        real << *end;
    }
    return Roots(real);
}

Result<QString> Roots::inside(const QString& path) const {
    if (path.isEmpty() || path.contains(QChar(u'\0')))
        return Error{text("invalid_path"), text("This is not the path of a file."), {}, {}};
    const QString real = resolved(QDir(m_folders.first()).absoluteFilePath(path));
    const bool isInside = !real.isEmpty() && std::ranges::any_of(m_folders, [&](const auto& root) {
        return isWithin(real, root);
    });
    if (isInside)
        return real;
    return Error{text("outside_roots"),
                 text("%1 is outside the directories this server may use.").arg(path),
                 text("Use a path in %1. The person who set up the server chooses them.")
                     .arg(m_folders.join(text(" or "))),
                 {}};
}

Result<QJsonObject> Roots::inside(const doc::Registry& commands, const doc::Command& command,
                                  QJsonObject args) const {
    std::optional<Error> error;
    const auto file = [&](const QJsonValue& value, const QString& argument) -> QJsonValue {
        // An empty one is refused by the check of the arguments.
        if (error || value.toString().isEmpty())
            return value;
        const auto real = inside(value.toString());
        if (real)
            return real.value();
        error = real.error();
        error->argument = argument;
        return value;
    };
    const auto call = [&](const QJsonValue& value, int step) -> QJsonValue {
        QJsonObject whole = value.toObject();
        const doc::Command* inner = commands.find(whole.value(u"name").toString());
        if (error || !inner || !whole.value(u"args").isObject())
            return value;
        const auto real = inside(commands, *inner, whole.value(u"args").toObject());
        if (!real) {
            error = real.error();
            error->step = step;
            return value;
        }
        whole.insert(text("args"), real.value());
        return whole;
    };
    for (const Field& field : command.arguments) {
        const bool isFile =
            field.type == ValueType::InputFile || field.type == ValueType::OutputFile;
        if ((!isFile && field.type != ValueType::Call) || !args.contains(field.name))
            continue;
        const auto one = [&](const QJsonValue& value, int step) {
            return isFile ? file(value, field.name) : call(value, step);
        };
        const QJsonValue given = args.value(field.name);
        if (given.isArray()) {
            QJsonArray items;
            for (const QJsonValue& item : given.toArray())
                items.append(one(item, int(items.size())));
            args.insert(field.name, items);
        } else {
            args.insert(field.name, one(given, 0));
        }
        if (error)
            return *error;
    }
    return args;
}

} // namespace hobel::mcp
