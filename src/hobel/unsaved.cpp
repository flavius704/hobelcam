// SPDX-License-Identifier: EUPL-1.2
#include "hobel/unsaved.h"

#include "hobel/run_host.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <optional>

namespace hobel::host {
namespace {

using namespace Qt::StringLiterals;

QString nameOf(Journal::Glance::State state) {
    switch (state) {
    case Journal::Glance::State::Unsaved:
        return u"unsaved"_s;
    case Journal::Glance::State::NothingUnsaved:
        return u"nothing_unsaved"_s;
    case Journal::Glance::State::Damaged:
        return u"damaged"_s;
    case Journal::Glance::State::OtherVersion:
        return u"other_version"_s;
    }
    return {};
}

cli::Answer failed(cli::Exit exit, const doc::Error& error, bool asJson) {
    if (!asJson)
        return {
            exit, {}, u"Error: %1\n%2"_s.arg(error.message, error.hint).trimmed().toUtf8() + '\n'};
    const QJsonObject about{
        {u"code"_s, error.code}, {u"message"_s, error.message}, {u"hint"_s, error.hint}};
    const QJsonObject all{{u"error"_s, about}};
    return {exit, {}, QJsonDocument(all).toJson(QJsonDocument::Compact) + '\n'};
}

} // namespace

std::vector<UnsavedProject> unsavedProjects(const JournalFolder& folder,
                                            const proto::Registry& registry) {
    std::vector<UnsavedProject> all;
    for (const QString& file : folder.files()) {
        std::optional<Journal::Glance> glance = Journal::glance(file);
        if (!glance || glance->state == Journal::Glance::State::NothingUnsaved)
            continue;
        const auto path = pathOf(glance->project, proto::Mode::Recover);
        // Otherwise recovering would look for it under another name.
        if (!path || folder.file(path.value().key()) != file)
            continue;
        // No host has it as long as this is held. One that is about to start tries again.
        const auto lock = proto::PathLock::take(registry, path.value());
        if (!lock)
            continue;
        // One could just have ended.
        const QFileInfo now(file);
        if (now.exists() && now.size() != glance->size)
            glance = Journal::glance(file);
        if (!now.exists() || !glance || glance->state == Journal::Glance::State::NothingUnsaved)
            continue;
        all.push_back(
            {path.value().toPass(), path.value().isUntitled(), now.lastModified(), glance->state});
    }
    std::ranges::stable_sort(all, [](const UnsavedProject& a, const UnsavedProject& b) {
        return a.changed > b.changed;
    });
    return all;
}

cli::Answer listUnsaved(const QStringList& words) {
    const bool asJson = words.contains(u"--json");
    if (words.size() > (asJson ? 1 : 0))
        return failed(cli::Exit::BadArguments,
                      {u"unexpected_argument"_s,
                       u"Only --json can follow \"unsaved\"."_s,
                       u"See hobel --help."_s,
                       {}},
                      asJson);
    const auto registry = proto::Registry::open();
    if (!registry)
        return failed(cli::Exit::Refused, registry.error(), asJson);
    QJsonArray projects;
    for (const UnsavedProject& each : unsavedProjects(JournalFolder::ofUser(), registry.value()))
        projects << QJsonObject{{u"path"_s, each.path},
                                {u"untitled"_s, each.isUntitled},
                                {u"changed"_s, each.changed.toUTC().toString(Qt::ISODate)},
                                {u"state"_s, nameOf(each.state)}};
    const QJsonObject result{{u"projects"_s, projects}};
    return {cli::Exit::Done,
            asJson ? QJsonDocument(result).toJson(QJsonDocument::Compact) + '\n'
                   : cli::readable({doc::Field::text("projects", "").many()}, result).toUtf8(),
            {}};
}

} // namespace hobel::host
