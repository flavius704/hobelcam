// SPDX-License-Identifier: EUPL-1.2
#include "hobel/command_line.h"

#include "geom/compare.h"
#include "geom/number.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace hobel::cli {
namespace {

using doc::Command;
using doc::Field;
using proto::RpcError;
using Outcome = HostCall::Outcome;

constexpr std::array kChangeLists{"created", "changed", "deleted"};
constexpr int kPage = 1024;

QString text(const char* ascii) {
    return QString::fromLatin1(ascii);
}

// ---- Text for people

bool isControl(QChar c) {
    // The last two and those between them turn the direction of the text around them.
    return c.category() == QChar::Other_Control || c == QChar(0x2028) || c == QChar(0x2029) ||
           (c >= QChar(0x202A) && c <= QChar(0x202E)) || (c >= QChar(0x2066) && c <= QChar(0x2069));
}

// Names in a file can be anything, also orders to the terminal.
QString harmless(const QString& given) {
    QString safe;
    for (const QChar c : given)
        safe +=
            isControl(c) ? text("\\u%1").arg(uint(c.unicode()), 4, 16, QChar(u'0')) : QString(c);
    return safe;
}

QString quoted(const QString& given) {
    const bool isPlain = !given.isEmpty() && std::ranges::none_of(given, [](QChar c) {
        return c.isSpace() || isControl(c) || c == u'"' || c == u'\\' || c == u'=' || c == u',';
    });
    if (isPlain)
        return given;
    QString inside = given;
    inside.replace(u'\\', text("\\\\")).replace(u'"', text("\\\""));
    return u'"' + harmless(inside) + u'"';
}

QString shown(const QJsonValue& value) {
    switch (value.type()) {
    case QJsonValue::Bool:
        return value.toBool() ? text("true") : text("false");
    case QJsonValue::Double: {
        // A count is easier to read as 800000 than as 8e+05, which is shorter.
        constexpr double kReadable = 1e15;
        const double number = value.toDouble();
        if (std::abs(number) < kReadable && geom::isExactly(number, std::trunc(number)))
            return QString::number(qint64(number));
        return QString::fromStdString(geom::formatNumber(number));
    }
    case QJsonValue::String:
        return quoted(value.toString());
    case QJsonValue::Array: {
        QStringList parts;
        const QJsonArray items = value.toArray();
        const bool isFlat = std::ranges::none_of(
            items, [](const QJsonValue& item) { return item.isObject() || item.isArray(); });
        for (const QJsonValue& item : items)
            parts << shown(item);
        const QString all = parts.join(u',');
        return isFlat && !items.isEmpty() ? all : u'[' + all + u']';
    }
    case QJsonValue::Object: {
        QStringList parts;
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it)
            parts << quoted(it.key()) + u'=' + shown(it.value());
        return u'{' + parts.join(u' ') + u'}';
    }
    default:
        return text("none");
    }
}

QString itemLine(const QJsonValue& item) {
    if (!item.isObject())
        return shown(item);
    const QJsonObject object = item.toObject();
    QStringList parts;
    // What it is comes first, the rest in the order of the alphabet.
    for (const char* name : {"id", "name"})
        if (object.contains(QLatin1String(name)))
            parts << text(name) + u'=' + shown(object.value(QLatin1String(name)));
    for (auto it = object.begin(); it != object.end(); ++it)
        if (it.key() != u"id" && it.key() != u"name")
            parts << quoted(it.key()) + u'=' + shown(it.value());
    return parts.join(u' ');
}

bool isChangeList(const QString& name) {
    return std::ranges::any_of(kChangeLists,
                               [&](const char* list) { return name == QLatin1String(list); });
}

// ---- What a run gives

QByteArray jsonLine(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

Exit exitFor(const QString& code) {
    if (code == u"missing_converter")
        return Exit::MissingConverter;
    for (const char* internal : {"internal_error", "host_failed", "host_silent", "host_lost",
                                 "parse_error", "invalid_request", "method_not_found"})
        if (code == QLatin1String(internal))
            return Exit::Internal;
    return Exit::Refused;
}

class Teller {
public:
    explicit Teller(bool asJson) : m_asJson(asJson) {}

    Answer done(const TypedCall& call, const QJsonObject& result) {
        const bool modifies = call.command->effect == Command::Effect::Modifies;
        m_answer.output =
            m_asJson
                ? jsonLine(result)
                : readable(modifies ? call.command->allResults() : call.command->results, result)
                      .toUtf8();
        return std::move(m_answer);
    }

    Answer failed(Exit exit, const RpcError& error, std::optional<int> line = std::nullopt) {
        m_answer.exit = exit;
        if (m_asJson) {
            QJsonObject about = error.data;
            about.insert(text("message"), error.message);
            if (line)
                about.insert(text("line"), *line);
            m_answer.messages += jsonLine({{text("error"), about}});
            return std::move(m_answer);
        }
        QString where;
        if (line)
            where = text("Line %1: ").arg(*line);
        else if (const QJsonValue step = error.data.value(u"step"); step.isDouble())
            where = text("Step %1, counted from 0: ").arg(step.toInteger());
        // In a step it is a member of the JSON, and in the protocol it can be a path.
        const QString field = error.data.value(u"field").toString();
        if (!field.isEmpty())
            where +=
                (where.isEmpty() && !field.contains(u'.') ? optionFor(field) : field) + text(": ");
        say(text("Error: ") + where + error.message);
        if (!error.hint().isEmpty())
            say(error.hint());
        return std::move(m_answer);
    }

    Answer failed(const RpcError& error, const TypedCall& call) {
        std::optional<int> line;
        const qint64 step = error.data.value(u"step").toInteger(-1);
        if (step >= 0 && std::size_t(step) < call.lines.size())
            line = call.lines[std::size_t(step)];
        return failed(exitFor(error.code()), error, line);
    }

    void note(const QString& code, const QString& message, QJsonObject all = {}) {
        if (!m_asJson)
            return say(text("Note: ") + message);
        all.insert(text("code"), code);
        all.insert(text("message"), message);
        m_answer.messages += jsonLine({{text("note"), all}});
    }

private:
    void say(const QString& message) {
        for (const QString& line : message.split(u'\n'))
            m_answer.messages += harmless(line).toUtf8() + '\n';
    }

    bool m_asJson;
    Answer m_answer;
};

// ---- Running

proto::Mode modeFor(const Command& command) {
    if (command.name == u"project.new")
        return proto::Mode::New;
    return command.name == u"project.recover" ? proto::Mode::Recover : proto::Mode::Open;
}

// Whether the command says by itself what becomes of the changes that a crash has left unsaved. Any
// other one leaves them alone and is refused.
bool settlesUnsaved(const TypedCall& call) {
    const QString& name = call.command->name;
    return name == u"project.save" || name == u"project.save-as" ||
           (name == u"project.close" && call.args.value(u"discard").toBool() &&
            !call.args.value(u"save").toBool());
}

bool savesByPath(const TypedCall& call) {
    return call.command->name == u"project.save" ||
           (call.command->name == u"project.close" && call.args.value(u"save").toBool());
}

// The registry's result of a reply: the command's own fields, and those that all changes share.
// Must follow the command at once, since the next one makes the host forget its ids.
Outcome wholeResult(HostCall& host, const Command& command, std::int64_t request,
                    const QJsonObject& reply) {
    QJsonObject result = reply.value(u"value").toObject();
    if (command.effect != Command::Effect::Modifies)
        return result;
    result.insert(text("revision"), reply.value(u"revision"));
    const QJsonObject counts = reply.value(u"counts").toObject();
    for (const char* name : kChangeLists) {
        QJsonArray ids = reply.value(QLatin1String(name)).toArray();
        const qint64 total = counts.value(QLatin1String(name)).toInteger(ids.size());
        while (ids.size() < total) {
            const Outcome page = host.ask(text("result.ids"), {{text("request"), qint64(request)},
                                                               {text("list"), text(name)},
                                                               {text("offset"), ids.size()},
                                                               {text("limit"), kPage}});
            if (std::holds_alternative<RpcError>(page))
                return page;
            const QJsonArray more = std::get<QJsonObject>(page).value(u"ids").toArray();
            if (more.isEmpty())
                return proto::rpcError(text("internal_error"),
                                       text("The project's process left out some ids."));
            for (const QJsonValue& id : more)
                ids.append(id);
        }
        result.insert(text(name), ids);
    }
    return result;
}

bool changedAnything(const QJsonObject& result) {
    return std::ranges::any_of(kChangeLists, [&](const char* list) {
        return !result.value(QLatin1String(list)).toArray().isEmpty();
    });
}

class Run {
public:
    Run(const TypedCall& call, HostCall& host, const proto::ProjectPath& path, proto::Mode mode,
        Teller& teller)
        : m_call(call), m_host(host), m_path(path), m_isRecovery(mode == proto::Mode::Recover),
          m_teller(teller) {}

    // The result of the command, after everything it needs was done.
    Outcome attached() {
        if (m_call.command->scope == Command::Scope::Program)
            return proto::rpcError(text("already_open"),
                                   text("Another program has the project open."));
        Outcome outcome = command();
        const auto* result = std::get_if<QJsonObject>(&outcome);
        if (result && m_call.command->effect == Command::Effect::Modifies && !isPreview() &&
            changedAnything(*result))
            m_teller.note(text("not_saved"),
                          text("Another program has the project open. It was changed there and "
                               "is not saved yet."));
        return outcome;
    }

    Outcome alone() {
        Outcome outcome = loadedAlone();
        // Recovered changes are the user's work. Without a word about them the host keeps their
        // record when this program leaves.
        if (m_isRecovery && m_isLoaded && !m_isSettled && std::holds_alternative<RpcError>(outcome))
            m_teller.note(
                text("still_unsaved"),
                text("The changes to \"%1\" that a crash left unsaved are still there. \"hobel "
                     "project save\" with --overwrite writes them over the file, \"hobel "
                     "project save-as\" writes them to another one, and \"hobel project "
                     "close\" with --discard gives them up.")
                    .arg(m_shown));
        return outcome;
    }

    // Whether the project was there, whatever became of the command.
    bool isLoaded() const { return m_isLoaded; }

private:
    Outcome loadedAlone() {
        const bool isLoader = m_call.command->scope == Command::Scope::Program;
        if (!isLoader) {
            const Outcome opened =
                m_host.command(text(m_isRecovery ? "project.recover" : "project.open"), {});
            if (std::holds_alternative<RpcError>(opened))
                return opened;
            m_isLoaded = true;
            const QJsonObject reply = std::get<QJsonObject>(opened);
            m_loaded = reply.value(u"revision").toInteger();
            tellNotes(reply.value(u"value").toObject());
            if (const auto lost = lookWhereItIs(m_loaded))
                return *lost;
        }
        Outcome outcome = command();
        if (std::holds_alternative<RpcError>(outcome))
            // Without a project the host has left already.
            return m_isRecovery || isLoader ? outcome : ending(std::move(outcome), true);
        m_isLoaded = true;
        if (isLoader)
            if (const auto lost = lookWhereItIs(m_revision))
                return *lost;
        const bool isOpened = m_call.command->name == u"project.open";
        if (isLoader ? !isOpened && !m_isSettled : m_revision != m_loaded) {
            Outcome saved = m_host.command(text("project.save"), {{text("path"), m_file}});
            if (std::holds_alternative<RpcError>(saved)) {
                // They are part of a result that nobody gets now, and are not told again.
                if (isLoader)
                    tellNotes(std::get<QJsonObject>(outcome));
                return m_isRecovery ? saved : ending(std::move(saved), true);
            }
            tellNotes(std::get<QJsonObject>(saved).value(u"value").toObject());
        }
        if (m_isRecovery && !isLoader && !m_isSettled)
            tellRecovered();
        m_isSettled = true;
        return ending(std::move(outcome), false);
    }

    // A recovery can find that the project was saved under another name just before the crash. It
    // is there then, and perhaps nothing is unsaved.
    std::optional<Outcome> lookWhereItIs(std::int64_t revision) {
        if (!m_isRecovery)
            return std::nullopt;
        const Outcome told = m_host.file();
        if (std::holds_alternative<RpcError>(told))
            return told;
        const QJsonObject& file = std::get<QJsonObject>(told);
        const QString path = file.value(u"path").toString();
        if (path.isEmpty() || path == m_file)
            return std::nullopt;
        m_file = path;
        m_isElsewhere = true;
        m_isSettled = file.value(u"saved_revision").toInteger(-1) >= revision;
        m_shown = file.value(u"shown").toString();
        m_teller.note(text("saved_elsewhere"),
                      m_isSettled
                          ? text("The project was saved as \"%1\" just before the crash, with all "
                                 "its changes.")
                                .arg(m_shown)
                          : text("The project was saved as \"%1\" before the crash. The changes "
                                 "since then belong to that file.")
                                .arg(m_shown),
                      {{text("path"), m_shown}});
        return std::nullopt;
    }

    void tellRecovered() {
        if (m_call.command->name == u"project.close")
            m_teller.note(text("given_up"),
                          text("The changes that a crash left unsaved were given up."));
        else
            m_teller.note(text("recovered"),
                          text("The changes that a crash left unsaved are saved with it."));
    }

    bool isPreview() const { return m_call.controls.value(u"dry_run").toBool(); }

    Outcome command() {
        QJsonObject args = m_call.args;
        // Both words were meant for the file that was named, not for the one the project turned
        // out to be in.
        if (m_isElsewhere && !m_isSettled && args.value(u"discard").toBool())
            return proto::rpcError(
                text("saved_elsewhere"),
                text("The unsaved changes belong to \"%1\", not to the file that was named. They "
                     "are kept.")
                    .arg(m_shown));
        if (m_isElsewhere && !args.contains(u"path"))
            args.remove(text("overwrite"));
        // The host makes sure that this is still where the project is.
        if (savesByPath(m_call) && !args.contains(u"path"))
            args.insert(text("path"), m_file);
        const std::int64_t request = m_host.nextRequest();
        const Outcome outcome = m_host.command(m_call.command->name, args, m_call.controls);
        if (std::holds_alternative<RpcError>(outcome))
            return outcome;
        const QJsonObject& reply = std::get<QJsonObject>(outcome);
        m_revision = reply.value(u"revision").toInteger();
        return wholeResult(m_host, *m_call.command, request, reply);
    }

    // Closes the project. Whatever is unsaved then belongs to an edit that has failed.
    Outcome ending(Outcome outcome, bool discards) {
        if (m_call.command->name == u"project.close" &&
            std::holds_alternative<QJsonObject>(outcome))
            return outcome;
        Outcome closed = m_host.command(
            text("project.close"), discards ? QJsonObject{{text("discard"), true}} : QJsonObject());
        if (std::holds_alternative<RpcError>(closed) &&
            std::holds_alternative<QJsonObject>(outcome))
            return closed;
        return outcome;
    }

    void tellNotes(const QJsonObject& opened) {
        for (const QJsonValue& value : opened.value(u"notes").toArray()) {
            const QJsonObject note = value.toObject();
            m_teller.note(note.value(u"code").toString(), note.value(u"message").toString(), note);
        }
        if (const QString why = opened.value(u"read_only").toString(); !why.isEmpty())
            m_teller.note(text("read_only"), why);
    }

    const TypedCall& m_call;
    HostCall& m_host;
    const proto::ProjectPath& m_path;
    QString m_file = m_path.shared(); // where it is now
    QString m_shown = m_path.toPass();
    bool m_isElsewhere = false; // than the file that was named
    bool m_isRecovery;
    Teller& m_teller;
    bool m_isLoaded = false;
    bool m_isSettled = false; // nothing that was recovered is unsaved any more
    std::int64_t m_loaded = 0;
    std::int64_t m_revision = 0;
};

Answer carryOut(const TypedCall& call, const Setup& setup, Teller teller) {
    const auto refused = [&](const doc::Error& error) {
        return teller.failed(proto::rpcError(error), call);
    };
    using proto::Mode;
    using proto::ProjectPath;
    Mode mode = modeFor(*call.command);
    auto path = ProjectPath::of(call.project, mode == Mode::New ? ProjectPath::For::New
                                                                : ProjectPath::For::Existing);
    // The changes to a file that is gone can be there still.
    std::optional<doc::Error> isGone;
    if (!path && path.error().code == u"not_found" &&
        (mode == Mode::Recover || settlesUnsaved(call))) {
        isGone = path.error();
        path = ProjectPath::of(call.project, ProjectPath::For::New);
        if (!path)
            return refused(*isGone);
        mode = Mode::Recover;
    }
    if (!path)
        return refused(path.error());
    const auto registry = proto::Registry::open();
    if (!registry)
        return refused(registry.error());
    bool isLoaded = false;
    const auto attempt = [&]() -> Outcome {
        auto connected =
            HostCall::connect(registry.value(), path.value(), mode, setup.program, setup.times);
        if (!connected)
            return proto::rpcError(connected.error());
        const std::unique_ptr<HostCall> host = std::move(connected).value();
        const bool isShared = host->hello().isReady;
        Run run(call, *host, path.value(), mode, teller);
        Outcome outcome = isShared ? run.attached() : run.alone();
        isLoaded = isShared || run.isLoaded();
        if (const QByteArray wrote = host->leave(); !wrote.isEmpty())
            teller.note(text("host_wrote"), QString::fromUtf8(wrote).trimmed());
        return outcome;
    };
    const auto isRefusal = [&](const Outcome& outcome, const char* code) {
        const auto* error = std::get_if<RpcError>(&outcome);
        return error && !isLoaded && error->code() == QLatin1String(code);
    };
    Outcome outcome = attempt();
    // A host that has started to open a project cannot recover it.
    if (mode == Mode::Open && settlesUnsaved(call) && isRefusal(outcome, "recovery_required")) {
        mode = Mode::Recover;
        outcome = attempt();
    }
    if (isGone && isRefusal(outcome, "not_found"))
        return refused(*isGone);
    if (const auto* error = std::get_if<RpcError>(&outcome))
        return teller.failed(*error, call);
    return teller.done(call, std::get<QJsonObject>(outcome));
}

} // namespace

QString readable(const std::vector<Field>& fields, const QJsonObject& result) {
    QString lines;
    for (const Field& field : fields) {
        const QJsonValue value = result.value(field.name);
        if (value.isUndefined())
            continue;
        const QJsonArray items = value.toArray();
        if (value.isArray() && items.isEmpty()) {
            if (!isChangeList(field.name))
                lines += text("%1: none\n").arg(field.name);
        } else if (value.isArray() && items.first().isObject()) {
            lines += field.name + text(":\n");
            for (const QJsonValue& item : items)
                lines += text("  ") + itemLine(item) + u'\n';
        } else if (field.list) {
            QStringList parts;
            for (const QJsonValue& item : items)
                parts << shown(item);
            lines += field.name + text(": ") + parts.join(u' ') + u'\n';
            // Whether it is declared or not: a part must not look like all of it.
            const QString total = doc::totalOf(field.name);
            if (result.contains(total) &&
                std::ranges::find(fields, total, &Field::name) == fields.end())
                lines += total + text(": ") + shown(result.value(total)) + u'\n';
        } else {
            // Alone on its line a text needs no quotes.
            lines += field.name + text(": ") +
                     (value.isString()   ? harmless(value.toString())
                      : value.isObject() ? itemLine(value)
                                         : shown(value)) +
                     u'\n';
        }
    }
    return lines;
}

Answer runCommandLine(const doc::Registry& commands, const QStringList& words, const Setup& setup) {
    Teller teller(asksForJson(words));
    const auto typed = readTyped(commands, words, setup.input);
    if (const auto* information = std::get_if<Information>(&typed))
        return {Exit::Done, information->text.toUtf8(), {}};
    if (const auto* error = std::get_if<TypedError>(&typed))
        return teller.failed(Exit::BadArguments, proto::rpcError(error->error), error->line);
    return carryOut(std::get<TypedCall>(typed), setup, std::move(teller));
}

Answer failure(const QStringList& words, Exit exit, const RpcError& error) {
    return Teller(asksForJson(words)).failed(exit, error);
}

} // namespace hobel::cli
