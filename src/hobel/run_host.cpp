// SPDX-License-Identifier: EUPL-1.2
#include "hobel/run_host.h"

#include <QCoreApplication>

#include <cstdio>
#include <map>

namespace hobel::host {
namespace {

constexpr int kFailed = 1;
constexpr int kBusy = 2;

int fail(const QString& why, int code = kFailed) {
    std::fprintf(stderr, "%s\n", why.toUtf8().constData());
    return code;
}

std::optional<proto::Mode> readMode(const QString& text) {
    for (const proto::Mode mode : {proto::Mode::Open, proto::Mode::New, proto::Mode::Recover})
        if (text == proto::modeName(mode))
            return mode;
    return std::nullopt;
}

doc::Result<proto::ProjectPath> pathOf(const QString& text, proto::Mode mode) {
    if (const auto untitled = proto::ProjectPath::readUntitled(text))
        return *untitled;
    using For = proto::ProjectPath::For;
    auto path = proto::ProjectPath::of(text, mode == proto::Mode::New ? For::New : For::Existing);
    // What was never saved can be recovered, and what somebody deleted since.
    if (!path && path.error().code == u"not_found" && mode == proto::Mode::Recover)
        path = proto::ProjectPath::of(text, For::New);
    return path;
}

} // namespace

int runHost(const QStringList& arguments, const doc::Registry& commands, Loader load,
            const HostTimes& times) {
    std::map<QString, QString> given;
    for (qsizetype i = 0; i + 1 < arguments.size(); i += 2)
        given[arguments[i]] = arguments[i + 1];
    const std::optional<proto::Mode> mode = readMode(given[QStringLiteral("--mode")]);
    const QString starter = given[QStringLiteral("--starter")];
    const QString text = given[QStringLiteral("--path")];
    if (arguments.size() != 6 || given.size() != 3 || !mode || !proto::isRandomId(starter))
        return fail(QStringLiteral("Hosts are started by the other parts of this program."));

    const auto registry = proto::Registry::open();
    if (!registry)
        return fail(registry.error().message);
    const auto path = pathOf(text, *mode);
    if (!path)
        return fail(path.error().message);
    auto lock = proto::PathLock::take(registry.value(), path.value());
    if (!lock)
        return fail(lock.error().message, lock.error().code == u"busy" ? kBusy : kFailed);
    // Before it was locked, the file could have been moved, or made by someone faster.
    const auto again = pathOf(text, *mode);
    if (!again)
        return fail(again.error().message);
    if (!(again.value() == path.value()))
        return fail(QStringLiteral("The project was moved while it was being opened."));

    Host host(proto::Registration(std::move(lock).value()), commands,
              {*mode, starter, std::move(load), JournalFolder::ofUser(), times});
    QObject::connect(&host, &Host::ended, QCoreApplication::instance(), &QCoreApplication::exit,
                     Qt::QueuedConnection);
    if (const auto error = host.open())
        return fail(error->message);
    return QCoreApplication::exec();
}

} // namespace hobel::host
