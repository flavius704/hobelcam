// SPDX-License-Identifier: EUPL-1.2
#include "hobel/unsaved.h"

#include "hobel/run_host.h"
#include "io/record_file.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <optional>
#include <utility>

namespace hobel::host {
namespace {

using namespace Qt::StringLiterals;

using State = UnsavedProject::State;

QString nameOf(State state) {
    switch (state) {
    case State::Unsaved:
        return u"unsaved"_s;
    case State::Damaged:
        return u"damaged"_s;
    case State::OtherVersion:
        return u"other_version"_s;
    case State::NoFolder:
        return u"no_folder"_s;
    case State::OtherFile:
        return u"other_file"_s;
    case State::Unreadable:
        return u"unreadable"_s;
    }
    return {};
}

constexpr QStringView kHelp =
    u"Usage: hobel unsaved [--json]\n"
    "\n"
    "Lists the projects with changes that were not saved because the computer or a part of the\n"
    "program stopped, the latest first. The states:\n"
    "\n"
    "  unsaved        hobel project recover brings the changes back and saves them.\n"
    "  damaged        The same command puts the changes aside and says why.\n"
    "  other_version  Only the version of the program that wrote them can recover them.\n"
    "  no_folder      The folder of the project is not there, such as that of a disk that is not\n"
    "                 in. They can be recovered when it is back.\n"
    "  other_file     The project's file cannot be used as it is: a link or something else is in\n"
    "                 its place, it has a second name, or its folder cannot be entered. They can\n"
    "                 be recovered when that is put right.\n"
    "  unreadable     What was written down cannot be read, not even for which project it was.\n"
    "\n"
    "record is the file with the changes, for those that cannot be recovered. Nothing removes "
    "it.\n";

State stateOf(Journal::Glance::State state) {
    return state == Journal::Glance::State::Unsaved        ? State::Unsaved
           : state == Journal::Glance::State::OtherVersion ? State::OtherVersion
                                                           : State::Damaged;
}

bool hasNothing(const std::optional<Journal::Glance>& glance) {
    return glance && glance->state == Journal::Glance::State::NothingUnsaved;
}

// What one journal is about, unless a host has it or there is nothing in it.
std::optional<UnsavedProject> projectOf(const QString& file, const JournalFolder& folder,
                                        const proto::Registry& registry) {
    std::optional<Journal::Glance> glance = Journal::glance(file);
    if (hasNothing(glance))
        return std::nullopt;
    const auto path = glance ? pathOf(glance->project, proto::Mode::Recover)
                             : doc::Result<proto::ProjectPath>(doc::Error{});
    // Otherwise recovering would look for it under another name.
    const bool isOffered = path && folder.file(path.value().key()) == file;
    std::optional<proto::PathLock> lock;
    if (isOffered) {
        // No host has it as long as this is held. One that is about to start tries again.
        auto taken = proto::PathLock::take(registry, path.value());
        if (!taken)
            return std::nullopt;
        lock.emplace(std::move(taken).value());
    } else if (io::RecordFile::isInUse(glance ? glance->file : file)) {
        return std::nullopt;
    }
    // A host could just have ended.
    const QFileInfo now(glance ? glance->file : file);
    if (!now.exists())
        return std::nullopt;
    if (!glance || now.size() != glance->size) {
        const QString before = glance ? glance->project : QString();
        glance = Journal::glance(file);
        // Or one could just have begun it, and is at work.
        if (hasNothing(glance) || (glance && before.isEmpty()))
            return std::nullopt;
    }
    UnsavedProject found{{}, false, now.lastModified(), State::Unreadable, now.filePath()};
    if (!glance)
        return found;
    if (isOffered) {
        found.path = path.value().toPass();
        found.isUntitled = path.value().isUntitled();
        found.state = stateOf(glance->state);
    } else if (glance->isItsOwn || glance->state != Journal::Glance::State::Damaged) {
        found.path = glance->project;
        found.state =
            !path && path.error().code == u"not_found" ? State::NoFolder : State::OtherFile;
    }
    return found;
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
    for (const QString& file : folder.files())
        if (auto found = projectOf(file, folder, registry))
            all.push_back(*std::move(found));
    std::ranges::stable_sort(all, [](const UnsavedProject& a, const UnsavedProject& b) {
        return a.changed > b.changed;
    });
    return all;
}

cli::Answer listUnsaved(const QStringList& words) {
    if (words == QStringList(u"--help"_s))
        return {cli::Exit::Done, kHelp.toString().toUtf8(), {}};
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
    for (const UnsavedProject& each : unsavedProjects(JournalFolder::ofUser(), registry.value())) {
        QJsonObject about{{u"path"_s, each.path},
                          {u"untitled"_s, each.isUntitled},
                          {u"changed"_s, each.changed.toUTC().toString(Qt::ISODate)},
                          {u"state"_s, nameOf(each.state)}};
        // All the user can do about the others is to look after this file.
        if (each.state != State::Unsaved && each.state != State::Damaged)
            about.insert(u"record"_s, each.record);
        projects << about;
    }
    const QJsonObject result{{u"projects"_s, projects}};
    return {cli::Exit::Done,
            asJson ? QJsonDocument(result).toJson(QJsonDocument::Compact) + '\n'
                   : cli::readable({doc::Field::text("projects", "").many()}, result).toUtf8(),
            {}};
}

} // namespace hobel::host
