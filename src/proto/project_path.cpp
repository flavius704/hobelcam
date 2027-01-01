// SPDX-License-Identifier: EUPL-1.2
#include "proto/project_path.h"

#include "doc/system_path.h"
#include "proto/private_dir.h"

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

doc::Error refusal(const char* code, const QString& message, const QString& hint = {}) {
    return {QString::fromLatin1(code), message, hint, QStringLiteral("path")};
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

// With the other case of A to Z alone.
QString swappedAscii(QString name) {
    for (QChar& c : name)
        if ((c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z'))
            c = QChar(ushort(c.unicode() ^ 0x20));
    return name;
}

// Whether the folder takes the entry's name in another spelling for the same. Nothing if the
// name cannot tell.
std::optional<bool> ignoresCase(const QString& folder, const QString& name) {
    const QString ascii = swappedAscii(name);
    // Which other letters have two cases differs from disk to disk. FAT under Linux knows none.
    // So a spelling that is found proves something, and one that is not proves nothing.
    QStringList spellings{ascii};
    for (const QString& other :
         {name.toUpper(), name.toLower(), name.normalized(QString::NormalizationForm_D),
          name.normalized(QString::NormalizationForm_C)})
        if (folded(other) == folded(name))
            spellings << other;
    spellings.removeAll(name);

    // Somebody who saves puts another file in its place. Asked for before and after that, one
    // name looks like two files. It would have to happen each time to leave this unanswered.
    for (int attempt = 0; attempt < 20; ++attempt) {
        const auto facts = fileFacts(doc::systemPath(folder + name));
        // Two names for one file are found as each other on any disk.
        if (!facts || (facts->kind == FileFacts::Kind::File && facts->names != 1))
            return std::nullopt;
        const auto isFoundAs = [&](const QString& other) {
            const auto same = fileFacts(doc::systemPath(folder + other));
            return same && facts->isSame(*same);
        };
        if (std::ranges::any_of(spellings, isFoundAs))
            return true;
        if (ascii == name)
            return std::nullopt;
        if (isFoundAs(name))
            return false;
    }
    return std::nullopt;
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
    return isAlsoFoundAs(doc::systemPath(folder), probe, upper);
}

// The entries that differ from the name in case only.
QStringList spelledOnDisk(const QString& folder, const QString& name) {
    QStringList result;
    QDirIterator entries(folder,
                         QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    while (entries.hasNext()) {
        entries.next();
        if (folded(entries.fileName()) == folded(name))
            result << entries.fileName();
    }
    return result;
}

// Absolute, and without separators at the end. Links and ".." are left to the system: after a
// link ".." is the folder above its target.
// Nothing if it goes on from a folder whose name cannot be told.
std::optional<QString> absolute(const QString& path) {
#ifdef Q_OS_WIN
    // There the system itself takes ".." off first.
    const auto whole = completePath(QDir::toNativeSeparators(path).toStdWString());
    QString result = whole ? QDir::fromNativeSeparators(QString::fromStdWString(*whole)) : path;
    constexpr qsizetype kRoot = 3; // "C:/"
#else
    QString result = path;
    if (!path.startsWith(u'/')) {
        const auto folder = doc::currentFolder();
        if (!folder)
            return std::nullopt;
        result = *folder + u'/' + path;
    }
    constexpr qsizetype kRoot = 1;
#endif
    while (result.size() > kRoot && result.endsWith(u'/'))
        result.chop(1);
    return result;
}

// Whether programs on Windows, and Qt in this one, reach another file under this path: they take a
// dot off the end of a folder's name. The lock would be for one file and the writing to the other.
bool isTakenForAnother([[maybe_unused]] const QString& canonical) {
#ifdef Q_OS_WIN
    const std::wstring whole = QDir::toNativeSeparators(canonical).toStdWString();
    return !whole.empty() && completePath(whole) != whole;
#else
    return false;
#endif
}

doc::Error anotherFile(const QString& path) {
    return refusal("invalid_path", translated("Windows takes \"%1\" for another file.").arg(path),
                   translated("A folder or file on this path has a name that ends with a dot or "
                              "blank. Give it another name first."));
}

// How much of it is "/", or "C:/", or "//server/share/" on Windows.
qsizetype rootOf(const QString& path) {
    if (path.startsWith(u"//"))
        return path.indexOf(u'/', path.indexOf(u'/', 2) + 1) + 1;
    return path.indexOf(u'/') + 1;
}

// Whether a folder on the way may stand for another one. Then the same file has a second path, and
// nobody here can tell that it is the same.
bool leadsElsewhere([[maybe_unused]] const Place& place) {
#ifdef Q_OS_WIN
    if (place.isCertain)
        return false;
    // "out::$INDEX_ALLOCATION" is another name of the folder "out".
    if (place.path.lastIndexOf(u':') > 1)
        return true;
    // Not further up: "C:" is the current folder of that disk.
    const qsizetype found = rootOf(place.path);
    // "//server/share" can come without the separator, and there is nothing above it.
    const qsizetype root = found > 0 ? found : place.path.size();
    for (qsizetype end = place.path.size(); end >= root;
         end = place.path.lastIndexOf(u'/', end - 1))
        if (isJunction(doc::systemPath(place.path.first(end))))
            return true;
#endif
    return false;
}

doc::Error throughAJunction(const QString& path) {
    doc::Error error = aliases(path);
    error.hint = translated("A folder on this path stands for another one. Take the path of that "
                            "folder. If you do not know it, ask whoever looks after the server.");
    return error;
}

doc::Error noText(const QString& path) {
    return refusal(
        "invalid_path",
        translated("\"%1\" leads to a file or folder whose name is not UTF-8.").arg(path),
        translated("Give it another name first."));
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

std::optional<Place> placeBehind(const QString& path) {
    bool isCertain = true;
#ifdef Q_OS_WIN
    // Qt keeps the names there as they were typed, and Windows has a second, short one for many.
    // A server follows the junctions on its own disks itself, and the answer may still name them.
    // Somebody who saves puts another file in its place, and the one that was opened here has no
    // name then. The path as it was typed would be another name for the same project.
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (const auto found = finalPath(doc::systemPath(path)))
            return Place{QDir::fromNativeSeparators(QString::fromStdWString(*found)),
                         !found->starts_with(L"\\\\")};
        // It can be back a moment later, so only what nobody finds is taken for gone.
        if (!fileFacts(doc::systemPath(path)) && doc::behindLinks(path).value_or(path).isEmpty())
            return Place{QString(), false};
    }
    isCertain = false;
#endif
    auto found = doc::behindLinks(path);
#ifdef Q_OS_WIN
    if (found && !found->isEmpty())
        found =
            QDir::fromNativeSeparators(QString::fromStdWString(longPath(doc::systemPath(*found))));
#endif
    return found ? std::optional(Place{*found, isCertain}) : std::nullopt;
}

std::optional<QString> withoutLinks(const QString& path) {
    const auto place = placeBehind(path);
    return place ? std::optional(place->path) : std::nullopt;
}

ProjectPath ProjectPath::untitled() {
    return {kUntitled + randomId(), {}};
}

ProjectPath ProjectPath::ofTheWindow() {
    return {QStringLiteral("window:"), {}};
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
    const auto whole = absolute(path);
    if (!whole)
        return refusal("invalid_path",
                       translated("The current folder is gone, or its name is not UTF-8."),
                       translated("Give the whole path, or the folder another name."));
    const QString& typed = *whole;
    const qsizetype slash = typed.lastIndexOf(u'/');
    const QString name = typed.sliced(slash + 1);
    const QString parent = typed.first(slash + 1);
    if (name.isEmpty())
        return refusal("not_a_file", translated("\"%1\" is a folder.").arg(path));
#ifdef Q_OS_WIN
    // As it was given: on the way to `typed` the system may have changed it.
    QString given = QDir::fromNativeSeparators(path);
    given.remove(0, given.lastIndexOf(u'/') + 1);
    // "C:job.hbl" is job.hbl in the current folder of that disk.
    if (path.size() >= 2 && path.at(1) == u':' && path.at(0).isLetter() && given == path)
        given.remove(0, 2);
    if (!doc::isPlainName(name) || !doc::isPlainName(given))
        return refusal(
            "invalid_path",
            translated("Windows does not store a file under the name \"%1\".").arg(name));
#endif

    QString canonical;
    const auto itself = fileFacts(doc::systemPath(typed));
    const auto alreadyExists = [&] {
        return refusal("already_exists", translated("\"%1\" already exists.").arg(path));
    };
    if (use == For::New) {
        // Also for a link that leads nowhere: writing would go to its target.
        if (itself)
            return alreadyExists();
        if (name == u"." || name == u"..")
            return refusal("not_a_file", translated("\"%1\" is a folder.").arg(path));
        const auto above = placeBehind(parent);
        if (!above)
            return noText(path);
        const QString& folder = above->path;
        canonical = (folder.endsWith(u'/') ? folder : folder + u'/') + name;
        if (!folder.isEmpty() && isTakenForAnother(canonical))
            return anotherFile(path);
        if (folder.isEmpty() || !QFileInfo(folder).isDir())
            return refusal("not_found",
                           translated("The folder \"%1\" does not exist.").arg(parent));
        if (leadsElsewhere(*above))
            return throughAJunction(path);
    } else {
        const auto end = placeBehind(typed);
        if (!end)
            return noText(path);
        canonical = end->path;
        if (isTakenForAnother(canonical))
            return anotherFile(path);
        const auto target =
            canonical.isEmpty() ? std::nullopt : fileFacts(doc::systemPath(canonical));
        if (!target)
            return refusal("not_found", translated("\"%1\" does not exist.").arg(path));
        if (target->kind != FileFacts::Kind::File)
            return refusal("not_a_file", translated("\"%1\" is not a file.").arg(path));
        if (target->names != 1)
            return aliases(path);
        if (leadsElsewhere(*end))
            return throughAJunction(path);
    }

    const qsizetype root = rootOf(canonical);
    if (root <= 0)
        return refusal("invalid_path", translated("\"%1\" is not on a disk.").arg(path));
    QString file = canonical.first(root);
    QString shared = file.toCaseFolded();
    const QStringList names = canonical.sliced(root).split(u'/');
    for (qsizetype i = 0; i < names.size(); ++i) {
        const bool isNew = use == For::New && i + 1 == names.size();
        auto ignores = isNew ? std::nullopt : ignoresCase(file, names[i]);
        // When the file was new only the folder could answer, and the path has to stay the same.
        if (!ignores && (isNew || folded(names[i]) != names[i]))
            ignores = ignoresCase(file);
        if (isNew && !ignores)
            return refusal("cannot_write",
                           translated("Files cannot be created in \"%1\".").arg(parent));
        QString entry = names[i];
        if (ignores.value_or(false)) {
            // The disk may tell names apart that are folded to one here.
            const QStringList spellings = spelledOnDisk(file, entry);
            // Somebody else can have made the file since it was looked for above.
            if (isNew && !spellings.isEmpty() && fileFacts(doc::systemPath(typed)))
                return alreadyExists();
            if (spellings.size() > (isNew ? 0 : 1))
                return aliases(path);
            if (!spellings.isEmpty())
                entry = spellings.front();
        }
        file += entry;
        shared += ignores.value_or(false) ? folded(entry) : entry;
        if (i + 1 < names.size()) {
            file += u'/';
            shared += u'/';
        }
    }
    return ProjectPath(shared, file);
}

} // namespace hobel::proto
