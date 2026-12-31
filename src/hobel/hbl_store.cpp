// SPDX-License-Identifier: EUPL-1.2
#include "hobel/hbl_store.h"

#include "doc/commands.h"
#include "hobel/file_error.h"
#include "io/hbl_format.h"
#include "io/hbl_read.h"
#include "io/staged_file.h"
#include "io/zip.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>

#include <algorithm>
#include <utility>

namespace hobel::host {
namespace {

using doc::Error;
using doc::Result;
using io::FileError;

constexpr qint64 kBlock = qint64(4) << 20;
constexpr std::size_t kNamedObjects = 100; // of a note, which may be about all of them

QString text(const char* ascii) {
    return QString::fromLatin1(ascii);
}

Error cannotRead(const QString& why) {
    return {text("cannot_read"), text("The file cannot be read: %1").arg(why), {}, {}};
}

Result<QByteArray> readFile(const QString& path, doc::RunWatch& watch) {
    // Opening a pipe waits until somebody writes into it.
    if (const QFileInfo there(path); there.exists() && !there.isFile())
        return cannotRead(text("it is not a file."));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return cannotRead(file.errorString());
    const qint64 allowed = io::hblLimits().archive;
    if (const qint64 size = file.size(); size > allowed)
        return Error{text("limit"),
                     text("The file is too large."),
                     {},
                     {},
                     std::nullopt,
                     {{text("measured"), size}, {text("allowed"), allowed}}};
    QByteArray bytes;
    bytes.reserve(file.size());
    while (!file.atEnd()) {
        if (watch.isCancelled())
            return doc::CommandContext::cancelled();
        bytes += file.read(kBlock);
        if (file.error() != QFileDevice::NoError)
            return cannotRead(file.errorString());
        // It may still be growing.
        if (bytes.size() > allowed)
            return cannotRead(text("another program is writing to it."));
    }
    return bytes;
}

QJsonObject noteJson(const io::HblNote& note) {
    QJsonArray first;
    for (std::size_t i = 0; i < std::min(note.objects.size(), kNamedObjects); ++i)
        first.append(note.objects[i]);
    return {{text("code"), note.code},
            {text("message"), note.message},
            {text("entry"), note.entry},
            {text("objects"), first},
            {text("total"), qint64(note.objects.size())},
            {text("repair"), note.repair}};
}

// What saving needs to know about the project's file. Lives as long as the project.
class Store {
public:
    Store(io::WriterInfo writer, PreviewMaker previewOf)
        : m_writer(std::move(writer)), m_previewOf(std::move(previewOf)) {}

    Result<Loaded> open(const doc::Registry& commands, const QString& path, doc::RunWatch& watch);
    std::optional<Error> check(const doc::Project& project);
    std::optional<Error> save(const SaveTo& to, const doc::Project& project, doc::RunWatch& watch,
                              const CommitSave& commit);
    // The project comes from the journal, this from its file if that is still the same.
    void recover(const Source& source, doc::RunWatch& watch);

private:
    std::optional<Error> checkDestination(const SaveTo& to) const;

    io::WriterInfo m_writer;
    PreviewMaker m_previewOf;
    io::HblSizes m_sizes;
    std::optional<QByteArray> m_hash; // of the file last opened or saved
    std::optional<Error> m_readOnly;
};

Result<Loaded> Store::open(const doc::Registry& commands, const QString& path,
                           doc::RunWatch& watch) {
    watch.progress(std::nullopt, text("Reading the file"));
    const auto bytes = readFile(path, watch);
    if (!bytes)
        return bytes.error();
    m_hash = io::contentHash(bytes.value());
    io::Unzipped unzipped = io::readZip(bytes.value(), io::hblLimits());
    if (unzipped.error) {
        Error error = asError(*unzipped.error);
        // To the person it is a project or not. An archive that only lost its end was one.
        if (error.code == QLatin1String("not_zip")) {
            const bool isCut = bytes.value().startsWith("PK\x03\x04");
            error.code = text(isCut ? "damaged" : "not_hbl");
            error.message = text(isCut ? "The file is damaged: its end is missing."
                                       : "This is not a HobelCAM project.");
        }
        return error;
    }
    if (watch.isCancelled())
        return doc::CommandContext::cancelled();
    watch.progress(std::nullopt, text("Reading the project"));
    io::HblRead read = io::readHbl(std::move(unzipped.entries), m_writer);
    if (read.error) {
        Error error = asError(*read.error);
        if (read.newer) {
            error.hint = text("Open it with a newer version of this program.");
            error.data.insert(text("major"), read.newer->major);
            error.data.insert(text("writer"), read.newer->writer);
            error.data.insert(text("version"), read.newer->version);
        }
        return error;
    }
    m_sizes = std::move(read.sizes);

    Loaded loaded;
    QJsonArray notes;
    for (const io::HblNote& note : read.notes)
        notes.append(noteJson(note));
    loaded.value.insert(text("notes"), notes);
    if (read.readOnly) {
        m_readOnly = asError(*read.readOnly);
        m_readOnly->message = text("This project can only be read: %1").arg(read.readOnly->message);
        loaded.value.insert(text("read_only"), read.readOnly->message);
    }
    loaded.session = std::make_unique<doc::Session>(commands, std::move(read.project));
    loaded.savedRevision = loaded.session->revision();
    loaded.hash = m_hash;
    return loaded;
}

void Store::recover(const Source& source, doc::RunWatch& watch) {
    m_hash = source.hash;
    if (!m_hash)
        return;
    // Entries that have not changed are saved with the bytes that are there, so that nothing is
    // lost that another program wrote in its own way.
    const auto bytes = readFile(source.path.file(), watch);
    if (!bytes || io::contentHash(bytes.value()) != *m_hash)
        return;
    io::Unzipped unzipped = io::readZip(bytes.value(), io::hblLimits());
    if (unzipped.error)
        return;
    io::HblRead read = io::readHbl(std::move(unzipped.entries), m_writer);
    if (!read.error)
        m_sizes = std::move(read.sizes);
}

std::optional<Error> Store::check(const doc::Project& project) {
    if (m_readOnly)
        return m_readOnly;
    const auto error = m_sizes.check(project, m_writer);
    return error ? std::optional(asError(*error)) : std::nullopt;
}

// Whether the file there may be replaced (docs/protocol.md, "Saving").
std::optional<Error> Store::checkDestination(const SaveTo& to) const {
    if (to.mayOverwrite)
        return std::nullopt;
    const QFileInfo there(to.file);
    if (to.isOther || !m_hash) {
        if (there.exists() || there.isSymLink())
            return Error{text("already_exists"),
                         text("\"%1\" already exists.").arg(to.file),
                         text("Choose another name, or pass overwrite if it may be replaced."),
                         {}};
        return std::nullopt;
    }
    const auto refuse = [](const char* reason, const char* message) {
        return Error{text("file_changed"),
                     text(message),
                     text("Save under another name, or pass overwrite if the person wants to "
                          "replace that file."),
                     {},
                     std::nullopt,
                     {{text("reason"), text(reason)}}};
    };
    if (!there.exists() && !there.isSymLink())
        return refuse("missing", "Another program has moved or deleted the file.");
    // A link to the same bytes, too: writing would go to a file that nobody opened here.
    if (there.isSymLink())
        return refuse("changed", "Another program has replaced the file by a link.");
    const auto hash = io::fileHash(to.file);
    if (!hash)
        return refuse("unreadable", "The file cannot be read, so it may have been changed.");
    if (*hash != *m_hash)
        return refuse("changed", "Another program has changed the file.");
    return std::nullopt;
}

std::optional<Error> Store::save(const SaveTo& to, const doc::Project& project,
                                 doc::RunWatch& watch, const CommitSave& commit) {
    if (m_readOnly)
        return m_readOnly;
    // QSaveFile would write to the target of a link, which no lock of ours protects.
    if (to.mayOverwrite && QFileInfo(to.file).isSymLink())
        return Error{text("not_a_file"),
                     text("\"%1\" is now a link to another file.").arg(to.file),
                     text("Remove the link, or save under another name."),
                     {}};
    watch.progress(std::nullopt, text("Writing the project"));
    const QByteArray preview =
        m_previewOf ? m_previewOf(project, [&] { return !watch.isCancelled(); }) : QByteArray();
    if (watch.isCancelled())
        return doc::CommandContext::cancelled();
    io::HblEntries made = io::hblEntries(project, m_writer, preview, m_sizes);
    if (made.error)
        return asError(*made.error);
    if (watch.isCancelled())
        return doc::CommandContext::cancelled();
    watch.progress(std::nullopt, text("Writing the file"));
    // Made now, since nothing may fail any more once the file is replaced.
    const auto written =
        std::make_shared<const io::HblFile>(io::HblFile{project, std::move(made.entries)});
    io::StagedFile staged(to.file);
    if (const auto error = staged.write(written->entries, [&] { return watch.isCancelled(); })) {
        // What was done to the file explains more than that it cannot be written.
        if (!watch.isCancelled() && QFileInfo::exists(to.file))
            if (auto changed = checkDestination(to))
                return changed;
        return watch.isCancelled() ? doc::CommandContext::cancelled() : asError(*error);
    }
    if (auto error = checkDestination(to))
        return error;
    QJsonArray notes;
    if (!staged.areRightsKept())
        notes.append(
            QJsonObject{{text("code"), text("rights_not_kept")},
                        {text("message"),
                         text("The file has been saved, but the system did not let it keep all "
                              "the access rights it had. Check who may open it.")}});
    if (auto error = commit(staged.hash(), notes))
        return error;
    std::optional<Error> changed;
    if (const auto error = staged.replace([&] {
            changed = checkDestination(to);
            return !changed;
        }))
        return changed ? changed : asError(*error);
    m_hash = staged.hash();
    m_sizes.setFile(written);
    return std::nullopt;
}

} // namespace

Loader hblLoader(const doc::Registry& commands, io::WriterInfo writer, PreviewMaker previewOf) {
    return [&commands, writer = std::move(writer),
            previewOf = std::move(previewOf)](const Source& source, const doc::Arguments& arguments,
                                              doc::RunWatch& watch) -> Result<Loaded> {
        const auto store = std::make_shared<Store>(writer, previewOf);
        Loaded loaded;
        if (source.mode == proto::Mode::Open) {
            auto opened = store->open(commands, source.path.file(), watch);
            if (!opened)
                return opened;
            loaded = std::move(opened).value();
        } else if (source.mode == proto::Mode::New) {
            QString name = QFileInfo(source.path.file()).completeBaseName();
            if (name.isEmpty())
                name = text("Untitled");
            loaded.session = std::make_unique<doc::Session>(
                commands, doc::newProject(std::move(name), doc::newProjectSize(arguments)));
        } else {
            store->recover(source, watch);
        }
        loaded.check = [store](const doc::Project& project) { return store->check(project); };
        loaded.save = [store](const SaveTo& to, const doc::Project& project, doc::RunWatch& saving,
                              const CommitSave& commit) {
            return store->save(to, project, saving, commit);
        };
        return loaded;
    };
}

} // namespace hobel::host
