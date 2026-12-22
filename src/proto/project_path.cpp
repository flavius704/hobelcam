// SPDX-License-Identifier: EUPL-1.2
#include "proto/project_path.h"

#include "proto/private_dir.h"
#include "proto/system_path.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>

#include <algorithm>
#include <array>

namespace hobel::proto {
namespace {

QString translated(const char* text) {
    return QCoreApplication::translate("Protocol", text);
}

const QLatin1StringView kUntitled("untitled:");

doc::Error refusal(const char* code, const QString& message) {
    return {QString::fromLatin1(code), message, {}, QStringLiteral("path")};
}

doc::Error aliases(const QString& path) {
    return refusal("several_names",
                   translated("\"%1\" can be reached by several names, so two windows could "
                              "change it at once.")
                       .arg(path));
}

// How names that a disk may take for the same are compared.
QString folded(const QString& name) {
    return name.normalized(QString::NormalizationForm_C)
        .toCaseFolded()
        .normalized(QString::NormalizationForm_C);
}

// Spelled in another way that only a disk ignoring case takes for the same. Empty if the name
// has no such spelling.
QString respelled(const QString& name) {
    for (const QString& other :
         {name.toUpper(), name.toLower(), name.normalized(QString::NormalizationForm_D),
          name.normalized(QString::NormalizationForm_C)})
        if (other != name && folded(other) == folded(name))
            return other;
    return {};
}

// Whether the folder takes the entry's name in another spelling for the same. Nothing if the
// name cannot tell.
std::optional<bool> ignoresCase(const QString& folder, const QString& name) {
    const QString other = respelled(name);
    if (other.isEmpty())
        return std::nullopt;
    const auto facts = fileFacts(systemPath(folder + name));
    const auto same = fileFacts(systemPath(folder + other));
    return facts && same && facts->isSame(*same);
}

std::optional<bool> ignoresCase(const QString& folder) {
    QDirIterator entries(folder,
                         QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    // Among so many some name has letters. A folder is not read for longer than that.
    for (int i = 0; i < 100 && entries.hasNext(); ++i) {
        entries.next();
        if (const auto known = ignoresCase(folder, entries.fileName()))
            return known;
    }
    const std::string probe = "hobelcam-" + randomId().toStdString();
    std::string upper = probe;
    std::ranges::transform(upper, upper.begin(),
                           [](char c) { return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c; });
    return isAlsoFoundAs(systemPath(folder), probe, upper);
}

struct Spelling {
    QString onDisk;
    bool isUnique = true;
};

// The entry that a name in another spelling stands for, or the name itself if there is none.
Spelling spelledOnDisk(const QString& folder, const QString& name) {
    Spelling result{name};
    int count = 0;
    QDirIterator entries(folder,
                         QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    while (entries.hasNext()) {
        entries.next();
        if (folded(entries.fileName()) == folded(name)) {
            result.onDisk = entries.fileName();
            ++count;
        }
    }
    result.isUnique = count <= 1;
    return result;
}

} // namespace

QString randomId() {
    std::array<quint32, 4> bytes;
    QRandomGenerator::system()->fillRange(bytes.data(), qsizetype(bytes.size()));
    return QString::fromLatin1(
        QByteArray(static_cast<const char*>(static_cast<const void*>(bytes.data())),
                   qsizetype(sizeof bytes))
            .toHex());
}

bool isRandomId(QStringView text) {
    return text.size() == 32 && std::ranges::all_of(text, [](QChar c) {
               return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f');
           });
}

ProjectPath ProjectPath::untitled() {
    return {kUntitled + randomId(), {}};
}

std::optional<ProjectPath> ProjectPath::readUntitled(const QString& text) {
    if (!text.startsWith(kUntitled) || !isRandomId(QStringView(text).sliced(kUntitled.size())))
        return std::nullopt;
    return ProjectPath(text, {});
}

QString ProjectPath::key() const {
    return QString::fromLatin1(
        QCryptographicHash::hash(m_shared.toUtf8(), QCryptographicHash::Sha256).toHex());
}

doc::Result<ProjectPath> ProjectPath::of(const QString& path, For use) {
    // A half surrogate pair would become a replacement character on the way to another
    // process, and so another path.
    if (path.isEmpty() || path.contains(QChar(0)) || !path.isValidUtf16())
        return refusal("invalid_path", translated("This is not the path of a file."));
    const QFileInfo given(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
    if (given.fileName().isEmpty())
        return refusal("not_a_file", translated("\"%1\" is a folder.").arg(path));

    QString canonical;
    const auto itself = fileFacts(systemPath(given.filePath()));
    if (use == For::New) {
        // Also for a link that leads nowhere: writing would go to its target.
        if (itself)
            return refusal("already_exists", translated("\"%1\" already exists.").arg(path));
        const QString folder = QFileInfo(given.path()).canonicalFilePath();
        if (folder.isEmpty() || !QFileInfo(folder).isDir())
            return refusal("not_found",
                           translated("The folder \"%1\" does not exist.").arg(given.path()));
        canonical = (folder.endsWith(u'/') ? folder : folder + u'/') + given.fileName();
    } else {
        canonical = given.canonicalFilePath();
        const auto target = canonical.isEmpty() ? std::nullopt : fileFacts(systemPath(canonical));
        if (!target)
            return refusal("not_found", translated("\"%1\" does not exist.").arg(path));
        if (target->kind != FileFacts::Kind::File)
            return refusal("not_a_file", translated("\"%1\" is not a file.").arg(path));
        if (target->names != 1)
            return aliases(path);
    }

    // The root is "/", or "C:/", or "//server/share/" on Windows.
    qsizetype root = canonical.indexOf(u'/') + 1;
    if (canonical.startsWith(u"//"))
        root = canonical.indexOf(u'/', canonical.indexOf(u'/', 2) + 1) + 1;
    if (root <= 0)
        return refusal("invalid_path", translated("\"%1\" is not on a disk.").arg(path));
    QString file = canonical.first(root);
    QString shared = file.toCaseFolded();
    const QStringList names = canonical.sliced(root).split(u'/');
    for (qsizetype i = 0; i < names.size(); ++i) {
        const bool isNew = use == For::New && i + 1 == names.size();
        const auto ignores = isNew ? ignoresCase(file) : ignoresCase(file, names[i]);
        if (isNew && !ignores)
            return refusal("cannot_write",
                           translated("Files cannot be created in \"%1\".").arg(given.path()));
        QString name = names[i];
        if (ignores.value_or(false)) {
            const Spelling spelling = spelledOnDisk(file, name);
            if (!spelling.isUnique)
                return aliases(path);
            name = spelling.onDisk;
        }
        file += name;
        shared += ignores.value_or(false) ? folded(name) : name;
        if (i + 1 < names.size()) {
            file += u'/';
            shared += u'/';
        }
    }
    return ProjectPath(shared, file);
}

} // namespace hobel::proto
