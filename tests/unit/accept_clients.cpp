// SPDX-License-Identifier: EUPL-1.2

// The acceptance tests 1 to 4 and 10 of docs/protocol.md, and what else it promises to several
// clients at once. Written from the document alone, by somebody who has not read the host. So this
// file speaks the protocol by itself and uses nothing of hobel_proto.
#include "support/test_parts.h"
#include "support/work_timer.h"

#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMap>
#include <QProcess>
#include <QRandomGenerator>
#include <QSet>
#include <QTest>
#include <QTimer>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <unistd.h>
#ifdef Q_OS_LINUX
#include <csignal>
#include <sys/prctl.h>
#endif

using namespace Qt::StringLiterals;

namespace {

constexpr int kPatience =
    hobel::test::kIsSanitized ? 300'000 : 60'000; // only there to end a test that hangs
constexpr int kSlowImport = 150'000;

// Ends a test from any depth, so that every host is stopped on the way out.
struct Broken {
    QString text;
};

[[noreturn]] void broken(const QString& text) {
    throw Broken{text};
}

QString text(const QJsonValue& value) {
    if (value.isObject())
        return QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    return QString::fromUtf8(QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact));
}

void need(bool holds, const QString& what) {
    if (!holds)
        broken(what);
}

QStringList strings(const QJsonValue& list) {
    QStringList all;
    for (const QJsonValue& item : list.toArray())
        all.append(item.toString());
    return all;
}

QString randomId() {
    QByteArray bytes(16, '\0');
    for (char& byte : bytes)
        byte = static_cast<char>(QRandomGenerator::system()->bounded(256));
    return QString::fromLatin1(bytes.toHex());
}

void waitUntil(const std::function<bool()>& holds, const QString& what, int ms = kPatience) {
    QTimer tick;
    tick.start(10);
    const QDeadlineTimer deadline(ms);
    while (!holds()) {
        if (deadline.hasExpired())
            broken(u"Waited in vain for "_s + what);
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents);
    }
}

void idle(int ms) {
    const QDeadlineTimer deadline(ms);
    waitUntil([&] { return deadline.hasExpired(); }, u"some time to pass"_s, ms + kPatience);
}

struct Box {
    double left = 0;
    double bottom = 0;
    double right = 0;
    double top = 0;

    void add(double x, double y) {
        left = std::min(left, x);
        bottom = std::min(bottom, y);
        right = std::max(right, x);
        top = std::max(top, y);
    }
    bool operator==(const Box&) const = default;
};

Box moved(const Box& box, double x, double y) {
    return {box.left + x, box.bottom + y, box.right + x, box.top + y};
}

QString text(const Box& box) {
    return u"%1,%2 to %3,%4"_s.arg(box.left).arg(box.bottom).arg(box.right).arg(box.top);
}

struct Shown {
    QString layer;
    quint32 order = 0;
    Box box; // of the nodes, which for a rectangle is all of it
};

struct Transfer {
    QJsonObject begin;
    std::vector<QByteArray> chunks;
};

class Bytes {
public:
    explicit Bytes(const QByteArray& data) : m_data(data) {}

    bool atEnd() const { return m_at == m_data.size(); }

    template <typename T> T number() {
        need(m_data.size() - m_at >= qsizetype(sizeof(T)), u"a view record is cut short"_s);
        const T value = qFromLittleEndian<T>(m_data.constData() + m_at);
        m_at += qsizetype(sizeof(T));
        return value;
    }

    QString id() {
        const auto length = qsizetype(number<quint8>());
        need(length >= 1 && length <= 64 && m_data.size() - m_at >= length,
             u"a view record has no proper id"_s);
        const QString value = QString::fromLatin1(m_data.constData() + m_at, length);
        m_at += length;
        return value;
    }

private:
    const QByteArray& m_data;
    qsizetype m_at = 0;
};

// One connection. It checks everything that the host sends for the rules of the document, and
// keeps what the view stream shows.
class Client {
public:
    using Done = std::function<void(const QJsonObject&)>;

    Client(const QString& socket, QString role) : m_role(std::move(role)) {
        QObject::connect(&m_socket, &QLocalSocket::readyRead, &m_socket, [this] { read(); });
        QObject::connect(&m_socket, &QLocalSocket::disconnected, &m_socket, [this] {
            if (!closed)
                read();
            closed = true;
        });
        m_socket.connectToServer(socket);
        if (!m_socket.waitForConnected(5000))
            broken(u"Cannot connect: "_s + m_socket.errorString());
    }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    ~Client() { m_socket.disconnect(); }

    qint64 send(QLatin1StringView method, const QJsonObject& params, Done done = {}) {
        const qint64 id = ++m_last;
        const QByteArray body = QJsonDocument(QJsonObject{{"jsonrpc"_L1, "2.0"_L1},
                                                          {"id"_L1, id},
                                                          {"method"_L1, method},
                                                          {"params"_L1, params}})
                                    .toJson(QJsonDocument::Compact);
        m_waiting.insert(id, std::move(done));
        sendRaw(1, body);
        return id;
    }

    void sendRaw(quint8 kind, const QByteArray& body) {
        QByteArray head(5, '\0');
        qToLittleEndian(quint32(body.size()), head.data());
        head[4] = static_cast<char>(kind);
        m_socket.write(head + body);
        m_socket.flush();
    }

    qint64 command(QLatin1StringView name, const QJsonObject& args = {},
                   const QJsonObject& controls = {}, Done done = {}) {
        QJsonObject params = controls;
        params.insert("name"_L1, name);
        params.insert("args"_L1, args);
        const qint64 id = send("command"_L1, params, std::move(done));
        if (!controls.value("dry_run"_L1).toBool())
            m_edits.insert(id);
        return id;
    }

    bool answered(qint64 id) const { return m_replies.contains(id); }

    // The whole reply, with its result or its error.
    QJsonObject reply(qint64 id) {
        waitUntil(
            [&] {
                check();
                return answered(id) || closed;
            },
            u"a reply to %1 for the %2"_s.arg(id).arg(m_role));
        need(answered(id), u"The connection of the %1 ended without a reply"_s.arg(m_role));
        return m_replies.value(id);
    }

    QJsonObject result(qint64 id) {
        const QJsonObject whole = reply(id);
        need(whole.contains("result"_L1), u"Refused to the %1: %2"_s.arg(m_role, text(whole)));
        return whole.value("result"_L1).toObject();
    }

    QJsonObject error(qint64 id) {
        const QJsonObject whole = reply(id);
        need(whole.contains("error"_L1), u"Not refused to the %1: %2"_s.arg(m_role, text(whole)));
        return whole.value("error"_L1).toObject();
    }

    QJsonObject call(QLatin1StringView method, const QJsonObject& params = {}) {
        return result(send(method, params));
    }

    QJsonObject run(QLatin1StringView name, const QJsonObject& args = {},
                    const QJsonObject& controls = {}) {
        return result(command(name, args, controls));
    }

    QJsonObject refused(QLatin1StringView name, const QJsonObject& args = {},
                        const QJsonObject& controls = {}) {
        return error(command(name, args, controls));
    }

    qint64 revision() { return call("ping"_L1).value("revision"_L1).toInteger(); }

    QList<QJsonObject> notified(QLatin1StringView method) const {
        QList<QJsonObject> all;
        for (const QJsonObject& message : log)
            if (message.value("method"_L1) == method)
                all.append(message.value("params"_L1).toObject());
        return all;
    }

    // The first notification from place `from` of the log on that fits.
    QJsonObject notification(QLatin1StringView method, qsizetype from = 0,
                             const std::function<bool(const QJsonObject&)>& fits = {}) {
        QJsonObject found;
        waitUntil(
            [&] {
                check();
                for (; from < log.size(); ++from) {
                    const QJsonObject params = log.at(from).value("params"_L1).toObject();
                    if (log.at(from).value("method"_L1) == method && (!fits || fits(params))) {
                        found = params;
                        return true;
                    }
                }
                need(!closed, u"The connection ended before "_s + method);
                return false;
            },
            method + u" for the "_s + m_role);
        return found;
    }

    // The revision a window counts as seen: the one it shows, or the next one if its own command
    // made that.
    qint64 seen() const { return m_seen; }

    void waitForView(qint64 revision) {
        waitUntil(
            [&] {
                check();
                need(!closed, u"The connection ended before the view"_s);
                return shownRevision >= revision;
            },
            u"the view of revision %1"_s.arg(revision));
    }

    void holdView(bool hold) {
        m_hold = hold;
        if (!hold)
            applyTransfers();
    }

    // Stops reading, as a client that hangs does.
    void stall() {
        m_socket.setReadBufferSize(1);
        m_stalled = true;
    }
    void resume() {
        m_stalled = false;
        m_socket.setReadBufferSize(0);
        read();
    }

    void leave() {
        closed = true;
        m_socket.abort();
    }

    void waitForEnd() {
        waitUntil(
            [&] {
                check();
                return closed;
            },
            u"the end of the connection of the "_s + m_role);
    }

    // Throws what went wrong while reading, which happens where nothing may be thrown.
    void check() const {
        if (!m_problem.isEmpty())
            broken(u"The host broke a rule towards the %1: %2"_s.arg(m_role, m_problem));
    }

    qsizetype unanswered() const { return m_waiting.size(); }

    QJsonObject hello;
    QList<QJsonObject> log; // everything received, in order, without the view chunks
    QMap<QString, Shown> shown;
    QJsonArray shownSheets;
    qint64 shownRevision = -1;
    qsizetype snapshots = 0;
    bool closed = false;

private:
    void read() {
        if (m_stalled || !m_problem.isEmpty())
            return;
        m_buffer += m_socket.readAll();
        try {
            qsizetype at = 0;
            while (m_buffer.size() - at >= 5) {
                const auto length = qsizetype(qFromLittleEndian<quint32>(m_buffer.data() + at));
                const auto kind = static_cast<quint8>(m_buffer.at(at + 4));
                need(kind == 1 || kind == 2, u"a frame of kind %1"_s.arg(kind));
                need(length >= 1 && length <= (kind == 1 ? 8'388'608 : 1'048'576),
                     u"a frame of %1 bytes"_s.arg(length));
                if (m_buffer.size() - at - 5 < length)
                    break;
                const QByteArray body = m_buffer.mid(at + 5, length);
                at += 5 + length;
                if (kind == 1)
                    message(body);
                else
                    chunk(body);
            }
            m_buffer.remove(0, at);
        } catch (const Broken& problem) {
            m_problem = problem.text;
        }
    }

    void message(const QByteArray& body) {
        QJsonParseError parsed;
        const QJsonObject whole = QJsonDocument::fromJson(body, &parsed).object();
        need(parsed.error == QJsonParseError::NoError, u"unreadable JSON"_s);
        need(whole.value("jsonrpc"_L1) == "2.0"_L1, u"no JSON-RPC 2.0: "_s + text(whole));
        log.append(whole);
        if (whole.contains("method"_L1)) {
            need(!whole.contains("id"_L1), u"a notification with an id: "_s + text(whole));
            notice(whole.value("method"_L1).toString(), whole.value("params"_L1).toObject());
            return;
        }
        need(whole.contains("result"_L1) != whole.contains("error"_L1),
             u"neither or both of result and error: "_s + text(whole));
        if (whole.value("id"_L1).isNull())
            return;
        const qint64 id = whole.value("id"_L1).toInteger(-1);
        need(m_waiting.contains(id), u"a reply to nothing, or a second one: "_s + text(whole));
        const Done done = m_waiting.take(id);
        m_replies.insert(id, whole);
        const QJsonObject result = whole.value("result"_L1).toObject();
        if (m_edits.contains(id) && result.value("revision"_L1).toInteger() == m_seen + 1 &&
            (!result.value("created"_L1).toArray().isEmpty() ||
             !result.value("changed"_L1).toArray().isEmpty() ||
             !result.value("deleted"_L1).toArray().isEmpty()))
            ++m_seen;
        if (done)
            done(whole);
    }

    void notice(const QString& method, const QJsonObject& params) {
        if (method == "view.begin"_L1) {
            need(!m_open, u"a view transfer inside another"_s);
            m_open = Transfer{params, {}};
        } else if (method == "view.end"_L1) {
            need(m_open.has_value(), u"view.end without view.begin"_s);
            need(m_open->begin.value("revision"_L1) == params.value("revision"_L1),
                 u"view.end for another revision"_s);
            need(qint64(m_open->chunks.size()) == m_open->begin.value("chunks"_L1).toInteger(),
                 u"not as many chunks as announced"_s);
            m_transfers.push_back(std::move(*m_open));
            m_open.reset();
            if (!m_hold)
                applyTransfers();
        } else if (method == "view.error"_L1) {
            need(false, text(params));
        }
    }

    void chunk(const QByteArray& body) {
        need(m_open.has_value(), u"a view chunk outside a transfer"_s);
        need(body.size() >= 12, u"a view chunk without its head"_s);
        need(qint64(qFromLittleEndian<quint64>(body.data())) ==
                 m_open->begin.value("revision"_L1).toInteger(),
             u"a view chunk of another revision"_s);
        need(size_t(qFromLittleEndian<quint32>(body.data() + 8)) == m_open->chunks.size(),
             u"view chunks out of order"_s);
        m_open->chunks.push_back(body.mid(12));
    }

    void applyTransfers() {
        for (const Transfer& transfer : std::exchange(m_transfers, {}))
            apply(transfer);
    }

    void apply(const Transfer& transfer) {
        const QJsonValue base = transfer.begin.value("base"_L1);
        const qint64 revision = transfer.begin.value("revision"_L1).toInteger();
        const QStringList removed = strings(transfer.begin.value("remove"_L1));
        if (base.isNull()) {
            need(removed.isEmpty(), u"a full view that removes objects"_s);
            shown.clear();
            ++snapshots;
        } else {
            need(base.toInteger() == shownRevision,
                 u"a gap in the view: %1 after %2"_s.arg(base.toInteger()).arg(shownRevision));
        }
        for (const QString& id : removed)
            shown.remove(id);
        shownSheets = transfer.begin.value("sheets"_L1).toArray();
        QSet<QString> layers;
        for (const QJsonValue& sheet : std::as_const(shownSheets))
            for (const QJsonValue& layer : sheet["layers"_L1].toArray())
                layers.insert(layer["id"_L1].toString());
        shown.removeIf([&](const auto& entry) { return !layers.contains(entry.value().layer); });

        QByteArray all;
        for (const QByteArray& part : transfer.chunks)
            all += part;
        Bytes bytes(all);
        QSet<QString> sent(removed.begin(), removed.end());
        while (!bytes.atEnd()) {
            const QString id = bytes.id();
            need(!sent.contains(id), id + u" twice in one view"_s);
            sent.insert(id);
            Shown object;
            object.layer = bytes.id();
            need(layers.contains(object.layer), id + u" is on an unknown layer"_s);
            object.order = bytes.number<quint32>();
            object.box = outline(bytes);
            shown.insert(id, object);
        }
        QMap<QString, QSet<quint32>> orders;
        QMap<QString, quint32> highest;
        for (const Shown& object : std::as_const(shown)) {
            need(!orders[object.layer].contains(object.order), u"two objects at one place"_s);
            orders[object.layer].insert(object.order);
            highest[object.layer] = std::max(highest[object.layer], object.order);
        }
        for (auto layer = orders.cbegin(); layer != orders.cend(); ++layer)
            need(qsizetype(highest.value(layer.key())) + 1 == layer->size(),
                 u"a gap in the order of a layer"_s);
        shownRevision = revision;
        m_seen = std::max(m_seen, revision);
    }

    static Box outline(Bytes& bytes) {
        constexpr double kFar = 1e300;
        Box box{kFar, kFar, -kFar, -kFar};
        const auto node = [&] {
            const auto x = bytes.number<double>();
            const auto y = bytes.number<double>();
            need(std::isfinite(x) && std::isfinite(y), u"a point that is no point"_s);
            box.add(x, y);
        };
        const auto contours = bytes.number<quint32>();
        for (quint32 contour = 0; contour < contours; ++contour) {
            need(bytes.number<quint8>() <= 1, u"a contour neither open nor closed"_s);
            node();
            const auto segments = bytes.number<quint32>();
            for (quint32 segment = 0; segment < segments; ++segment) {
                const auto tag = bytes.number<quint8>();
                need(tag >= 1 && tag <= 3, u"a segment of kind %1"_s.arg(tag));
                const int skipped = tag == 1 ? 0 : tag == 2 ? 1 : 4;
                for (int i = 0; i < skipped; ++i)
                    bytes.number<double>();
                node();
            }
        }
        return box;
    }

    QString m_role;
    QLocalSocket m_socket;
    QByteArray m_buffer;
    QString m_problem;
    qint64 m_last = 0;
    qint64 m_seen = -1;
    QMap<qint64, Done> m_waiting;
    QMap<qint64, QJsonObject> m_replies;
    QSet<qint64> m_edits;
    std::optional<Transfer> m_open;
    std::vector<Transfer> m_transfers;
    bool m_hold = false;
    bool m_stalled = false;
};

using ClientPtr = std::unique_ptr<Client>;

// The folders of one test. Not below TMPDIR, whose length could make the socket's path too long.
class Folder {
public:
    // Small letters only: on a disk that ignores case the protocol folds the paths.
    Folder() : m_root(u"/tmp/hc-accept-"_s + randomId().first(12)) {
        need(QDir().mkdir(m_root, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner),
             u"There is no temporary folder"_s);
        for (const QString& name : {u"run"_s, u"state"_s, u"home"_s, u"work"_s})
            need(QDir().mkdir(path(name), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner),
                 u"Cannot make "_s + name);
    }

    ~Folder() { QDir(m_root).removeRecursively(); }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;

    QString path(const QString& name) const { return m_root + u'/' + name; }

    QString project(const QString& name = u"job.hbl"_s) const {
        return QFileInfo(path(u"work"_s)).canonicalFilePath() + u'/' + name;
    }

    // Lines of 5 mm, each an object of its own, enough of them to keep an import busy.
    QString drawing(int lines) const {
        const QString name = path(u"work/%1.svg"_s.arg(lines));
        if (QFile::exists(name))
            return name;
        QByteArray svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"1000mm\" "
                         "height=\"800mm\" viewBox=\"0 0 1000 800\">";
        for (int i = 0; i < lines; ++i)
            svg += "<path d=\"M" + QByteArray::number(i % 900) + ' ' + QByteArray::number(i / 900) +
                   "l5 0\" fill=\"none\" stroke=\"#f00\"/>";
        svg += "</svg>";
        QFile file(name);
        need(file.open(QFile::WriteOnly) && file.write(svg) == svg.size(),
             u"Cannot write the drawing"_s);
        return name;
    }

private:
    QString m_root;
};

class Host {
public:
    Host(const Folder& folder, QString path, const QString& mode)
        : m_folder(folder), m_path(std::move(path)), m_starter(randomId()) {
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(u"XDG_RUNTIME_DIR"_s, folder.path(u"run"_s));
        environment.insert(u"XDG_STATE_HOME"_s, folder.path(u"state"_s));
        environment.insert(u"HOME"_s, folder.path(u"home"_s));
        environment.insert(u"HOBEL_TEST_FOLDERS"_s, u"1"_s); // or macOS takes the user's own
        for (const QString& name : {u"XDG_CONFIG_HOME"_s, u"XDG_CACHE_HOME"_s, u"XDG_DATA_HOME"_s})
            environment.remove(name);
        m_process.setProcessEnvironment(environment);
        m_process.setProcessChannelMode(QProcess::ForwardedChannels);
        m_process.setStandardInputFile(QProcess::nullDevice());
#ifdef Q_OS_LINUX
        // Even if this test crashes, no host stays behind.
        m_process.setChildProcessModifier([] { ::prctl(PR_SET_PDEATHSIG, SIGKILL); });
#endif
        m_process.start(QStringLiteral(HOBEL_PROGRAM), {u"host"_s, u"--path"_s, m_path, u"--mode"_s,
                                                        mode, u"--starter"_s, m_starter});
        need(m_process.waitForStarted(), u"The program does not start"_s);
        waitUntil(
            [&] {
                need(m_process.state() == QProcess::Running, u"The host ended at once"_s);
                return readRecord();
            },
            u"the record of the host"_s);
    }
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;
    ~Host() {
        if (m_process.state() != QProcess::NotRunning) {
            m_process.kill();
            m_process.waitForFinished();
        }
    }

    QString recordFile() const {
        const QByteArray key =
            QCryptographicHash::hash(m_path.toUtf8(), QCryptographicHash::Sha256).toHex();
        return m_folder.path(u"run/hobelcam/"_s + QString::fromLatin1(key) + u".json"_s);
    }

    // Connects without a word.
    ClientPtr connect(const QString& role) const {
        return std::make_unique<Client>(
            m_folder.path(u"run/hobelcam/"_s + m_record.value("socket"_L1).toString()), role);
    }

    QJsonObject greeting(const QString& role) const {
        return {{"major"_L1, 1},
                {"minor"_L1, 0},
                {"role"_L1, role},
                {"instance"_L1, m_record.value("instance"_L1)},
                {"path"_L1, m_path}};
    }

    ClientPtr attach(const QString& role, bool starter = false) const {
        ClientPtr client = connect(role);
        QJsonObject params = greeting(role);
        if (starter)
            params.insert("starter"_L1, m_starter);
        client->hello = client->call("hello"_L1, params);
        need(client->hello.value("instance"_L1) == m_record.value("instance"_L1) &&
                 client->hello.value("major"_L1).toInteger() == 1 &&
                 client->hello.value("minor"_L1).toInteger(-1) == 0,
             u"An odd answer to hello: "_s + text(client->hello));
        return client;
    }

    // The first client, with a project of one empty layer l1 on the sheet s1.
    ClientPtr begin(const QString& role) const {
        ClientPtr client = attach(role, true);
        need(client->hello.value("state"_L1) == "empty"_L1 &&
                 client->hello.value("owner"_L1).toBool(),
             u"The starter is not the owner of something empty"_s);
        client->run("project.new"_L1, {{"size"_L1, QJsonArray{1000, 800}}});
        if (role == "gui"_L1) {
            client->call("view.subscribe"_L1);
            client->waitForView(0);
        }
        return client;
    }

    void waitForExit() {
        waitUntil([&] { return m_process.state() == QProcess::NotRunning; },
                  u"the end of the host"_s);
        need(m_process.exitStatus() == QProcess::NormalExit, u"The host crashed"_s);
        need(!QFile::exists(recordFile()), u"The host left its record behind"_s);
    }

    bool runs() const { return m_process.state() == QProcess::Running; }
    const QJsonObject& record() const { return m_record; }

private:
    bool readRecord() {
        QFile file(recordFile());
        if (!file.open(QFile::ReadOnly))
            return false;
        m_record = QJsonDocument::fromJson(file.readAll()).object();
        // A host that was killed leaves its record to the next one.
        if (m_record.value("pid"_L1).toInteger() != m_process.processId())
            return false;
        need(m_record.value("path"_L1) == m_path &&
                 m_record.value("socket"_L1).toString() ==
                     u"hc-"_s + m_record.value("instance"_L1).toString() &&
                 m_record.value("major"_L1).toInteger() == 1,
             u"An odd record: "_s + text(m_record));
        return true;
    }

    const Folder& m_folder;
    QString m_path;
    QString m_starter;
    QJsonObject m_record;
    QProcess m_process;
};

QString drawn(const QJsonObject& result) {
    const QString id = result.value("value"_L1)["id"_L1].toString();
    need(!id.isEmpty(), u"Nothing drawn: "_s + text(result));
    return id;
}

QJsonObject rectangle(const QString& on, double x, double y, double width = 40,
                      double height = 20) {
    return {{"on"_L1, on}, {"corner"_L1, QJsonArray{x, y}}, {"size"_L1, QJsonArray{width, height}}};
}

QJsonObject circle(const QString& on) {
    return {{"on"_L1, on}, {"centre"_L1, QJsonArray{50, 50}}, {"radius"_L1, 5}};
}

QJsonObject move(const QString& objects, double x, double y) {
    return {{"objects"_L1, objects}, {"by"_L1, QJsonArray{x, y}}};
}

QJsonObject importing(const QString& file) {
    return {{"sheet"_L1, "s1"_L1}, {"file"_L1, file}};
}

QJsonObject unchanged(qint64 since, const QStringList& ids) {
    return {{"unchanged_since"_L1, since}, {"unchanged_ids"_L1, QJsonArray::fromStringList(ids)}};
}

Box bounds(Client& client, const QString& objects) {
    const QJsonObject value =
        client.run("query.bounds"_L1, {{"objects"_L1, objects}}).value("value"_L1).toObject();
    const QJsonArray min = value.value("min"_L1).toArray();
    const QJsonArray max = value.value("max"_L1).toArray();
    need(min.size() == 2 && max.size() == 2, u"No bounds: "_s + text(value));
    return {min.at(0).toDouble(), min.at(1).toDouble(), max.at(0).toDouble(), max.at(1).toDouble()};
}

qint64 count(Client& client, const QString& objects) {
    return client.run("query.find"_L1, {{"objects"_L1, objects}, {"limit"_L1, 1}})
        .value("value"_L1)["total"_L1]
        .toInteger(-1);
}

// The project as far as reading commands tell, with its revision.
QString state(Client& client) {
    const QJsonObject info = client.run("project.info"_L1);
    const QJsonObject list = client.run("query.list"_L1, {{"objects"_L1, "all"_L1}});
    const QJsonObject history = client.run("project.history"_L1);
    return text(info) + text(list) + text(history);
}

// The activity of another client's command that began or waits, found by its name.
qint64 activity(Client& window, QLatin1StringView event, QLatin1StringView name,
                qsizetype from = 0) {
    const QJsonObject found = window.notification(
        event, from, [&](const QJsonObject& params) { return params.value("command"_L1) == name; });
    return found.value("activity"_L1).toInteger(-1);
}

QJsonObject ended(Client& window, qint64 activity) {
    return window.notification("activity.ended"_L1, 0, [&](const QJsonObject& params) {
        return params.value("activity"_L1).toInteger() == activity;
    });
}

// Every activity is told of in the right order and ends exactly once. All commands of the others
// must have ended.
void checkActivities(Client& window) {
    // The end of a command is told after its reply, so the last one may still be on its way.
    waitUntil(
        [&] {
            window.check();
            QSet<qint64> open;
            for (const QJsonObject& message : window.log) {
                const QString method = message.value("method"_L1).toString();
                const qint64 id = message.value("params"_L1)["activity"_L1].toInteger();
                if (method == "activity.ended"_L1)
                    open.remove(id);
                else if (method.startsWith("activity."_L1))
                    open.insert(id);
            }
            return open.isEmpty();
        },
        u"the end of every activity"_s);
    struct Told {
        QJsonObject head;
        int queued = 0;
        int started = 0;
        int ended = 0;
    };
    QMap<qint64, Told> all;
    for (const QJsonObject& message : window.log) {
        const QString method = message.value("method"_L1).toString();
        if (!method.startsWith("activity."_L1))
            continue;
        const QJsonObject params = message.value("params"_L1).toObject();
        const qint64 id = params.value("activity"_L1).toInteger();
        const QString what = text(message);
        need(id > 0, u"An activity without number: "_s + what);
        Told& told = all[id];
        need(told.ended == 0, u"Something after the end: "_s + what);
        if (method == "activity.queued"_L1) {
            need(told.started == 0 && ++told.queued == 1, u"Queued late or twice: "_s + what);
            told.head = params;
        } else if (method == "activity.started"_L1) {
            need(++told.started == 1, u"Started twice: "_s + what);
            need(told.queued == 0 || told.head == params, u"Started as another: "_s + what);
        } else if (method == "activity.progress"_L1) {
            need(told.started == 1, u"Progress before the start: "_s + what);
        } else if (method == "activity.ended"_L1) {
            need(told.queued + told.started > 0, u"Ended, but never told of: "_s + what);
            ++told.ended;
        }
    }
    for (auto told = all.cbegin(); told != all.cend(); ++told)
        need(told->ended == 1, u"Activity %1 never ended"_s.arg(told.key()));
}

// Edits without a pause: each reply sends the next command. Counts what happened, since nothing
// may be thrown from there.
class Busy {
public:
    using Next = std::function<std::pair<QLatin1StringView, QJsonObject>(qint64)>;

    Busy(Client& client, Next next) : m_client(client), m_next(std::move(next)) { send(); }

    void stop() {
        m_stop = true;
        waitUntil(
            [&] {
                m_client.check();
                return !m_running;
            },
            u"the busy client to stop"_s);
    }

    void waitForMore(qint64 more) {
        const qint64 wanted = done + more;
        waitUntil(
            [&] {
                m_client.check();
                need(refusals.isEmpty(), u"The busy client was refused: "_s + refusals.join(u' '));
                return done >= wanted;
            },
            u"more edits of the busy client"_s);
    }

    qint64 done = 0;
    qint64 lastRevision = 0;
    QStringList refusals;

private:
    void send() {
        m_running = true;
        const auto [name, args] = m_next(m_sent++);
        m_client.command(name, args, {}, [this](const QJsonObject& reply) {
            m_running = false;
            if (reply.contains("error"_L1)) {
                refusals.append(text(reply));
                return;
            }
            ++done;
            lastRevision = reply.value("result"_L1)["revision"_L1].toInteger();
            if (!m_stop)
                send();
        });
    }

    Client& m_client;
    Next m_next;
    qint64 m_sent = 0;
    bool m_running = false;
    bool m_stop = false;
};

QJsonObject data(const QJsonObject& error) {
    return error.value("data"_L1).toObject();
}

} // namespace

// QtTest calls the slots, and nothing may be thrown into it.
#define GUARDED(body)                                                                              \
    try {                                                                                          \
        body();                                                                                    \
    } catch (const Broken& problem) {                                                              \
        QFAIL(qPrintable(problem.text));                                                           \
    }

class AcceptClients : public QObject {
    Q_OBJECT

private slots:
    // Acceptance test 1
    void movesBesideABusyClient() { GUARDED(moves) }
    // Acceptance test 2
    void cancelARunningImport() { GUARDED(cancelRunning) }
    void cancelAWaitingCommand() { GUARDED(cancelWaiting) }
    void cancelAtAnyMoment() { GUARDED(cancelRace) }
    void whoMayCancel() { GUARDED(cancelRules) }
    // Acceptance test 3
    void editsOfWhatAnotherChanged() { GUARDED(changedItems) }
    void editsOfAChangedSelection() { GUARDED(changedSelection) }
    void dragRightAfterANudge() { GUARDED(drag) }
    // Acceptance test 4
    void layerAnotherDrawsOn() { GUARDED(layer) }
    // Acceptance test 10
    void closeBesideAnotherClient() { GUARDED(closeAttached) }
    void closeBesideTwoClients() { GUARDED(closeTwo) }
    void closeDuringTheOwnImport() { GUARDED(closeOwnImport) }
    void closeWithSaveBesideABusyClient() { GUARDED(closeSave) }
    void closeWithARefusedSave() { GUARDED(closeRefusedSave) }
    // Other promises to several clients
    void aClientLeavesDuringItsCommand() { GUARDED(lostClient) }
    void theOwnerLeaves() { GUARDED(lostOwner) }
    void sameRevisionTwice() { GUARDED(staleRevisions) }
    void commandsRunInTheirOrder() { GUARDED(order) }
    void aClientThatStopsReading() { GUARDED(stalledReplies) }
    void aViewerThatStopsReading() { GUARDED(stalledView) }
    void oneSelectionForAll() { GUARDED(selection) }
    void pagesBesideOtherEdits() { GUARDED(pages) }
    void aWindowTakesOver() { GUARDED(takeover) }
    void refusedConnections() { GUARDED(connections) }
    void savesAreToldToAll() { GUARDED(files) }
    void whatFollowsHello() { GUARDED(afterHello) }
    void theFileBeforeAndAfterLoading() { GUARDED(fileWhileLoading) }
    void onlyTheOwnerCloses() { GUARDED(closeByAnother) }

private:
    void moves();
    void cancelRunning();
    void cancelWaiting();
    void cancelRace();
    void cancelRules();
    void changedItems();
    void changedSelection();
    void drag();
    void layer();
    void closeAttached();
    void closeTwo();
    void closeOwnImport();
    void closeSave();
    void closeRefusedSave();
    void lostClient();
    void lostOwner();
    void staleRevisions();
    void order();
    void stalledReplies();
    void stalledView();
    void selection();
    void pages();
    void takeover();
    void connections();
    void files();
    void afterHello();
    void fileWhileLoading();
    void closeByAnother();
};

void AcceptClients::moves() {
    const Folder folder;
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    window->run("layer.add"_L1, {{"sheet"_L1, "s1"_L1}, {"name"_L1, "Agent"_L1}});

    constexpr int kEach = 10;
    QStringList mine;
    QStringList theirs;
    QMap<QString, Box> expected;
    for (int i = 0; i < kEach; ++i) {
        mine.append(drawn(window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 60 * i, 0))));
        expected.insert(mine.last(), {60.0 * i, 0, 60.0 * i + 40, 20});
        theirs.append(drawn(agent->run("draw.rectangle"_L1, rectangle(u"l2"_s, 60 * i, 100))));
        expected.insert(theirs.last(), {60.0 * i, 100, 60.0 * i + 40, 120});
    }
    const qint64 start = window->revision();
    window->waitForView(start);

    // Steps that binary numbers hold exactly, so that the sums can be compared exactly.
    Busy busy(*agent, [&](qint64 n) {
        return std::pair("transform.move"_L1, move(theirs.at(n % kEach), 0.5, 0.25));
    });
    qint64 own = 0;
    qint64 between = 0;
    qint64 last = start;
    const auto drop = [&](const QStringList& ids, double x, double y, qint64 since) {
        const QJsonObject result =
            window->run("transform.move"_L1, move(ids.join(u' '), x, y), unchanged(since, ids));
        for (const QString& id : ids)
            expected[id] = moved(expected.value(id), x, y);
        ++own;
        const qint64 revision = result.value("revision"_L1).toInteger();
        between += revision - last - 1;
        last = revision;
    };
    for (int round = 0; round < 100; ++round) {
        const QStringList ids{mine.at(round % kEach), mine.at((round + 3) % kEach)};
        const QJsonObject value =
            window->run("selection.set"_L1, {{"ids"_L1, QJsonArray::fromStringList(ids)}})
                .value("value"_L1)
                .toObject();
        QCOMPARE(value.value("total"_L1).toInteger(), 2);
        QCOMPARE(value.value("ignored"_L1)["total"_L1].toInteger(-1), 0);
        const qint64 since = window->seen();
        if (round % 2 == 0) {
            drop(ids, 0.5, 1, since);
        } else {
            // The second gesture begins before the view of the first arrives.
            window->holdView(true);
            drop(ids, 1, 0, since);
            drop(ids, -0.25, 0.5, since);
            window->holdView(false);
        }
    }
    busy.stop();
    QVERIFY2(busy.refusals.isEmpty(), qPrintable(busy.refusals.join(u' ')));
    QCOMPARE(own, 150);
    QVERIFY2(between >= 50, qPrintable(u"Only %1 edits came between"_s.arg(between)));
    for (qint64 n = 0; n < busy.done; ++n)
        expected[theirs.at(n % kEach)] = moved(expected.value(theirs.at(n % kEach)), 0.5, 0.25);

    const qint64 end = window->revision();
    QCOMPARE(end, start + own + busy.done);
    window->waitForView(end);
    QCOMPARE(window->shown.size(), qsizetype(2 * kEach));
    for (auto box = expected.cbegin(); box != expected.cend(); ++box) {
        QCOMPARE(text(bounds(*agent, box.key())), text(box.value()));
        QCOMPARE(text(window->shown.value(box.key()).box), text(box.value()));
    }
    // The selection moved with the edits of both and stayed what the person chose.
    QCOMPARE(agent->run("selection.get"_L1).value("value"_L1)["total"_L1].toInteger(), 2);
    checkActivities(*window);
}

void AcceptClients::cancelRunning() {
    const Folder folder;
    const QString drawing = folder.drawing(kSlowImport);
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 0, 0));
    agent->run("draw.circle"_L1, circle(u"l1"_s));
    const QString before = state(*window);
    const qint64 revision = window->revision();

    const qint64 request = agent->command("project.import"_L1, importing(drawing));
    const QJsonObject started =
        window->notification("activity.started"_L1, 0, [](const QJsonObject& params) {
            return params.value("command"_L1) == "project.import"_L1;
        });
    const QJsonArray clients =
        window
            ->notification("session.clients"_L1, 0,
                           [](const QJsonObject& params) {
                               return !params.value("clients"_L1).toArray().isEmpty();
                           })["clients"_L1]
            .toArray();
    QCOMPARE(started.value("client"_L1), clients.at(0)["client"_L1]);
    QCOMPARE(started.value("role"_L1), "mcp"_L1);
    QCOMPARE(started.value("dry_run"_L1), QJsonValue(false));

    // While the command runs, control traffic of everybody is served.
    QCOMPARE(window->revision(), revision);
    QCOMPARE(agent->revision(), revision);
    QVERIFY2(!agent->answered(request), "The import was over before it could be cancelled.");

    const QJsonValue number = started.value("activity"_L1);
    QCOMPARE(window->call("cancel"_L1, {{"activity"_L1, number}}),
             (QJsonObject{{"accepted"_L1, true}}));
    const QJsonObject error = agent->error(request);
    QCOMPARE(error.value("code"_L1).toInteger(), -32003);
    QCOMPARE(data(error).value("code"_L1), "cancelled"_L1);
    QCOMPARE(data(error).value("by"_L1), "gui"_L1);
    QCOMPARE(data(error).value("revision"_L1).toInteger(), revision);
    const QJsonObject end = ended(*window, number.toInteger());
    QCOMPARE(end.value("outcome"_L1), "cancelled"_L1);
    QCOMPARE(end.value("revision"_L1).toInteger(), revision);

    QCOMPARE(state(*window), before);
    QCOMPARE(state(*agent), before);
    QCOMPARE(window->shownRevision, revision);
    // It has ended, so there is nothing left to cancel, and the agent can go on.
    QCOMPARE(window->call("cancel"_L1, {{"activity"_L1, number}}),
             (QJsonObject{{"accepted"_L1, false}}));
    const QJsonObject next = agent->run("draw.circle"_L1, circle(u"l1"_s));
    QCOMPARE(next.value("revision"_L1).toInteger(), revision + 1);
    window->waitForView(revision + 1);
    checkActivities(*window);
}

void AcceptClients::cancelWaiting() {
    const Folder folder;
    const QString drawing = folder.drawing(kSlowImport);
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const ClientPtr script = host.attach(u"cli"_s);

    const qint64 first = agent->command("project.import"_L1, importing(drawing));
    const qint64 running = activity(*window, "activity.started"_L1, "project.import"_L1);
    const qint64 second = script->command("draw.circle"_L1, circle(u"l1"_s));
    const qint64 waiting = activity(*window, "activity.queued"_L1, "draw.circle"_L1);
    QVERIFY(running != waiting);

    QCOMPARE(window->call("cancel"_L1, {{"activity"_L1, waiting}}),
             (QJsonObject{{"accepted"_L1, true}}));
    const QJsonObject error = script->error(second);
    QCOMPARE(error.value("code"_L1).toInteger(), -32003);
    QCOMPARE(data(error).value("by"_L1), "gui"_L1);
    QCOMPARE(ended(*window, waiting).value("outcome"_L1), "cancelled"_L1);
    QVERIFY2(!agent->answered(first), "The import was over before the other could be cancelled.");

    // The one in front of it is left alone.
    const QJsonObject result = agent->result(first);
    QCOMPARE(result.value("revision"_L1).toInteger(), 1);
    QCOMPARE(result.value("value"_L1)["total"_L1].toInteger(), kSlowImport);
    QCOMPARE(ended(*window, running).value("outcome"_L1), "done"_L1);
    QCOMPARE(ended(*window, running).value("revision"_L1).toInteger(), 1);
    QCOMPARE(count(*script, u"all"_s), kSlowImport);
    for (const QJsonObject& params : window->notified("activity.started"_L1))
        QVERIFY(params.value("activity"_L1).toInteger() != waiting);

    // The same with a command that waits behind one of the window itself.
    const qsizetype from = window->log.size();
    const qint64 own = window->command("project.import"_L1, importing(drawing));
    // So that the window's command is there first, as far as another connection can know.
    QCOMPARE(window->revision(), 1);
    const qint64 behind = agent->command("draw.circle"_L1, circle(u"l1"_s));
    const qint64 number = activity(*window, "activity.queued"_L1, "draw.circle"_L1, from);
    QCOMPARE(window->call("cancel"_L1, {{"activity"_L1, number}}),
             (QJsonObject{{"accepted"_L1, true}}));
    QCOMPARE(data(agent->error(behind)).value("by"_L1), "gui"_L1);
    QVERIFY(!window->answered(own));
    QCOMPARE(window->call("cancel"_L1, {{"id"_L1, own}}), (QJsonObject{{"accepted"_L1, true}}));
    QCOMPARE(data(window->error(own)).value("by"_L1), "gui"_L1);
    QCOMPARE(window->revision(), 1);
    checkActivities(*window);
}

void AcceptClients::cancelRace() {
    const Folder folder;
    constexpr int kLines = 8000;
    const QString drawing = folder.drawing(kLines);
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);

    QElapsedTimer clock;
    clock.start();
    agent->run("project.import"_L1, importing(drawing));
    const auto whole = clock.nsecsElapsed();

    constexpr int kRounds = 30;
    int cancelled = 0;
    qint64 objects = kLines;
    qint64 revision = 1;
    for (int round = 0; round < kRounds; ++round) {
        const qsizetype from = window->log.size();
        const qint64 request = agent->command("project.import"_L1, importing(drawing));
        const qint64 number = activity(*window, "activity.started"_L1, "project.import"_L1, from);
        clock.restart();
        while (clock.nsecsElapsed() < whole * round / kRounds)
            QCoreApplication::processEvents();
        const bool accepted =
            window->call("cancel"_L1, {{"activity"_L1, number}}).value("accepted"_L1).toBool();
        const QJsonObject reply = agent->reply(request);
        QCOMPARE(reply.contains("error"_L1), accepted);
        QCOMPARE(ended(*window, number).value("outcome"_L1), accepted ? "cancelled"_L1 : "done"_L1);
        if (accepted) {
            ++cancelled;
            QCOMPARE(data(reply.value("error"_L1).toObject()).value("code"_L1), "cancelled"_L1);
        } else {
            ++revision;
            objects += kLines;
        }
        QCOMPARE(agent->revision(), revision);
        QCOMPARE(count(*agent, u"all"_s), objects);
    }
    qInfo("%d of %d imports cancelled", cancelled, kRounds);
    QVERIFY(cancelled > 0);
    window->waitForView(revision);
    QCOMPARE(window->shown.size(), qsizetype(objects));
    checkActivities(*window);
}

void AcceptClients::cancelRules() {
    const Folder folder;
    const QString drawing = folder.drawing(kSlowImport);
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const ClientPtr script = host.attach(u"cli"_s);

    const qint64 request = agent->command("project.import"_L1, importing(drawing));
    const qint64 number = activity(*window, "activity.started"_L1, "project.import"_L1);
    for (Client* other : {script.get(), agent.get()}) {
        const QJsonObject error = other->error(other->send("cancel"_L1, {{"activity"_L1, number}}));
        QCOMPARE(error.value("code"_L1).toInteger(), -32008);
        QCOMPARE(data(error).value("code"_L1), "not_allowed"_L1);
    }
    // An id is one of the same connection, also if another has a command with that number.
    QCOMPARE(script->call("cancel"_L1, {{"id"_L1, request}}).value("accepted"_L1),
             QJsonValue(false));
    QCOMPARE(window->call("cancel"_L1, {{"activity"_L1, number + 1000}}).value("accepted"_L1),
             QJsonValue(false));
    for (const QJsonObject& params :
         {QJsonObject{}, QJsonObject{{"id"_L1, request}, {"activity"_L1, number}}})
        QCOMPARE(window->error(window->send("cancel"_L1, params)).value("code"_L1).toInteger(),
                 -32602);
    QVERIFY2(!agent->answered(request), "The import was over too early.");

    QCOMPARE(agent->call("cancel"_L1, {{"id"_L1, request}}).value("accepted"_L1), QJsonValue(true));
    QCOMPARE(data(agent->error(request)).value("by"_L1), "mcp"_L1);
    QCOMPARE(ended(*window, number).value("outcome"_L1), "cancelled"_L1);
    QCOMPARE(window->revision(), 0);
    QVERIFY(script->notified("activity.started"_L1).isEmpty());
    QVERIFY(script->notified("session.clients"_L1).isEmpty());
    checkActivities(*window);
}

void AcceptClients::changedItems() {
    const Folder folder;
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const ClientPtr script = host.attach(u"cli"_s);
    const auto draw = [&](double x) {
        return drawn(window->run("draw.rectangle"_L1, rectangle(u"l1"_s, x, 0)));
    };
    const auto refusedFor = [&](Client& client, const QStringList& ids, qint64 since,
                                const QStringList& failing, bool dry = false) {
        const QString before = state(*script);
        const qint64 revision = script->revision();
        QJsonObject controls = unchanged(since, ids);
        controls.insert("dry_run"_L1, dry);
        const QJsonObject error =
            client.refused("transform.move"_L1, move(ids.join(u' '), 7, 7), controls);
        need(error.value("code"_L1).toInteger() == -32007 &&
                 data(error).value("code"_L1) == "items_changed"_L1 &&
                 data(error).value("revision"_L1).toInteger() == revision &&
                 strings(data(error).value("ids"_L1)) == failing &&
                 data(error).value("total"_L1).toInteger() == failing.size(),
             u"Refused in another way than for %1: %2"_s.arg(failing.join(u' '), text(error)));
        need(state(*script) == before, u"A refused edit changed something"_s);
    };

    const QString a = draw(0);
    const QString b = draw(100);
    const QString c = draw(200);
    const qint64 began = window->seen();
    QCOMPARE(began, 3);

    // Changed, deleted, and next to one that nobody touched.
    agent->run("transform.move"_L1, move(b, 0, 5));
    refusedFor(*window, {b}, began, {b});
    refusedFor(*window, {b}, began, {b}, true);
    refusedFor(*window, {a, b, c}, began, {b});
    agent->run("arrange.delete"_L1, {{"objects"_L1, c}});
    refusedFor(*window, {c}, began, {c});
    refusedFor(*window, {a, b, c}, began, {b, c});
    window->run("transform.move"_L1, move(a, 1, 0), unchanged(began, {a}));

    // What the window itself changed afterwards does not hide the agent's change.
    window->waitForView(window->revision());
    const qint64 later = window->seen();
    agent->run("transform.move"_L1, move(b, 0, 5));
    window->run("transform.move"_L1, move(b, 0, 5));
    window->run("transform.move"_L1, move(b, 0, 5));
    refusedFor(*window, {b}, later, {b});
    // Whoever has seen the agent's change may go on, but the agent has not seen the window's.
    window->run("transform.move"_L1, move(b, 1, 0), unchanged(later + 1, {b}));
    refusedFor(*agent, {b}, later + 1, {b});
    refusedFor(*script, {b}, later + 3, {b});

    // A preview changes nothing, so it is no reason to refuse.
    window->waitForView(window->revision());
    qint64 since = window->seen();
    agent->run("transform.move"_L1, move(a, 3, 3), {{"dry_run"_L1, true}});
    window->run("transform.move"_L1, move(a, 1, 0), unchanged(since, {a}));

    // Undo and redo are changes by whoever asked for them, here of the window's own step.
    since = window->revision();
    agent->run("project.undo"_L1);
    refusedFor(*window, {a}, since, {a});
    since = window->revision();
    agent->run("project.redo"_L1);
    refusedFor(*window, {a}, since, {a});

    // A member of a group stands for the group.
    const QString d = draw(300);
    const QString e = draw(400);
    const QString group =
        drawn(window->run("arrange.group"_L1, {{"objects"_L1, QString(d + u' ' + e)}}));
    window->waitForView(window->revision());
    since = window->seen();
    agent->run("shape.rectangle"_L1, {{"object"_L1, d}, {"width"_L1, 50}});
    refusedFor(*window, {group}, since, {group});
    // Its other member did not change.
    window->run("shape.rectangle"_L1, {{"object"_L1, e}, {"width"_L1, 60}}, unchanged(since, {e}));

    // An id that never was, and controls that make no sense.
    const qint64 now = window->revision();
    refusedFor(*window, {u"v999"_s}, now, {u"v999"_s});
    const auto invalid = [&](const QJsonObject& controls) {
        const QJsonObject error = window->refused("transform.move"_L1, move(a, 1, 1), controls);
        return error.value("code"_L1).toInteger();
    };
    QCOMPARE(invalid(unchanged(now + 1, {a})), -32602);
    QCOMPARE(invalid(unchanged(now, {u"s1"_s})), -32602);
    QCOMPARE(invalid({{"unchanged_since"_L1, now}}), -32602);
    QCOMPARE(invalid({{"unchanged_ids"_L1, QJsonArray{a}}}), -32602);
    QCOMPARE(window->revision(), now);
    checkActivities(*window);
}

void AcceptClients::changedSelection() {
    const Folder folder;
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const QString a = drawn(window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 0, 0)));
    const QString b = drawn(window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 100, 0)));
    const QString c = drawn(window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 200, 0)));
    const QString group =
        drawn(window->run("arrange.group"_L1, {{"objects"_L1, QString(a + u' ' + b)}}));
    const auto select = [&](Client& client, const QStringList& ids) {
        return client.run("selection.set"_L1, {{"ids"_L1, QJsonArray::fromStringList(ids)}})
            .value("value"_L1)["generation"_L1]
            .toInteger();
    };
    const auto controls = [](qint64 since, qint64 generation) {
        return QJsonObject{{"unchanged_since"_L1, since}, {"unchanged_selection"_L1, generation}};
    };
    const QJsonObject nudge = move(u"selected"_s, 0.5, 0);

    const qint64 generation = select(*window, {group});
    const qint64 since = window->revision();
    agent->run("transform.move"_L1, move(c, 0, 50));
    window->run("transform.move"_L1, nudge, controls(since, generation));
    window->run("transform.move"_L1, nudge, controls(since, generation));
    QCOMPARE(text(bounds(*window, group)), text(Box{1, 0, 141, 20}));

    agent->run("shape.rectangle"_L1, {{"object"_L1, b}, {"height"_L1, 30}});
    QJsonObject error = window->refused("transform.move"_L1, nudge, controls(since, generation));
    QCOMPARE(error.value("code"_L1).toInteger(), -32007);
    QCOMPARE(strings(data(error).value("ids"_L1)), QStringList{group});
    QCOMPARE(data(error).value("total"_L1).toInteger(), 1);

    // Another selection is told apart first, whatever changed.
    const qint64 newer = select(*agent, {c});
    QVERIFY(newer > generation);
    error = window->refused("transform.move"_L1, nudge, controls(since, generation));
    QCOMPARE(error.value("code"_L1).toInteger(), -32007);
    QVERIFY(data(error).value("ids"_L1).isArray());
    QVERIFY(data(error).value("ids"_L1).toArray().isEmpty());
    QCOMPARE(data(error).value("total"_L1).toInteger(-1), 0);
    QCOMPARE(text(bounds(*window, c)), text(Box{200, 50, 240, 70}));
    window->run("transform.move"_L1, nudge, controls(window->revision(), newer));
    QCOMPARE(text(bounds(*window, c)), text(Box{200.5, 50, 240.5, 70}));
}

void AcceptClients::drag() {
    const Folder folder;
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const QString id = drawn(window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 100, 100)));
    const QString other = drawn(agent->run("draw.rectangle"_L1, rectangle(u"l1"_s, 0, 0)));
    window->waitForView(2);
    Busy busy(*agent, [&](qint64) { return std::pair("transform.move"_L1, move(other, 1, 0)); });

    Box expected{100, 100, 140, 120};
    for (int round = 0; round < 20; ++round) {
        window->holdView(true);
        const qint64 nudged =
            window->run("transform.move"_L1, move(id, 10, 0), unchanged(window->seen(), {id}))
                .value("revision"_L1)
                .toInteger();
        expected = moved(expected, 10, 0);
        QVERIFY2(text(window->shown.value(id).box) != text(expected), "The view was not held.");
        // A drag takes the size from the display, so it has to wait for the nudge there.
        window->holdView(false);
        window->waitForView(nudged);
        const Box saw = window->shown.value(id).box;
        QCOMPARE(text(saw), text(expected));
        // The handle at the top right, half as far again or back.
        const double factor = round % 2 == 0 ? 1.5 : 1 / 1.5;
        const double width = round % 2 == 0 ? 60 : 40;
        window->run("transform.scale"_L1,
                    {{"objects"_L1, id},
                     {"x"_L1, factor},
                     {"y"_L1, 1},
                     {"about"_L1, QJsonArray{saw.left, saw.bottom}}},
                    unchanged(window->seen(), {id}));
        expected.right = expected.left + width;
        const Box now = bounds(*window, id);
        QVERIFY2(std::abs(now.left - expected.left) < 1e-9 &&
                     std::abs(now.right - expected.right) < 1e-9 &&
                     std::abs(now.bottom - expected.bottom) < 1e-9 &&
                     std::abs(now.top - expected.top) < 1e-9,
                 qPrintable(text(now)));
        window->waitForView(window->revision());
        expected = window->shown.value(id).box;
    }
    busy.stop();
    QVERIFY2(busy.refusals.isEmpty(), qPrintable(busy.refusals.join(u' ')));
    QVERIFY(busy.done > 20);
}

void AcceptClients::layer() {
    const Folder folder;
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const QString id =
        drawn(window->run("layer.add"_L1, {{"sheet"_L1, "s1"_L1}, {"name"_L1, "Holes"_L1}}));
    const auto place = [&] {
        const QJsonArray layers =
            window->run("project.info"_L1).value("value"_L1)["sheets"_L1][0]["layers"_L1].toArray();
        for (qsizetype i = 0; i < layers.size(); ++i)
            if (layers.at(i)["id"_L1] == id)
                return u"%1 at %2"_s.arg(layers.at(i)["name"_L1].toString()).arg(i);
        return u"gone"_s;
    };
    const auto removal = [&](qint64 since) {
        QJsonObject controls = unchanged(since, {id});
        controls.insert("unchanged_contents"_L1, QJsonArray{id});
        return window->command("layer.remove"_L1, {{"id"_L1, id}, {"with_objects"_L1, true}},
                               controls);
    };

    Busy busy(*agent, [&](qint64) { return std::pair("draw.circle"_L1, circle(id)); });
    for (int round = 0; round < 20; ++round) {
        busy.waitForMore(1);
        const QString name = u"Holes %1"_s.arg(round);
        window->run("layer.rename"_L1, {{"id"_L1, id}, {"name"_L1, name}},
                    unchanged(window->seen(), {id}));
        window->run("layer.reorder"_L1, {{"id"_L1, id}, {"position"_L1, round % 2}});
        QCOMPARE(place(), u"%1 at %2"_s.arg(name).arg(round % 2));

        const qint64 since = window->seen();
        busy.waitForMore(2);
        const QJsonObject error = window->error(removal(since));
        QCOMPARE(error.value("code"_L1).toInteger(), -32007);
        QCOMPARE(strings(data(error).value("ids"_L1)), QStringList{id});
        QCOMPARE(data(error).value("total"_L1).toInteger(), 1);
    }
    busy.stop();
    QVERIFY2(busy.refusals.isEmpty(), qPrintable(busy.refusals.join(u' ')));
    QCOMPARE(count(*window, u"layer="_s + id), busy.done);

    // The name is the layer's own, so another client's new name does count.
    window->waitForView(window->revision());
    qint64 since = window->seen();
    agent->run("layer.rename"_L1, {{"id"_L1, id}, {"name"_L1, "Theirs"_L1}});
    QCOMPARE(window
                 ->refused("layer.rename"_L1, {{"id"_L1, id}, {"name"_L1, "Mine"_L1}},
                           unchanged(since, {id}))
                 .value("code"_L1)
                 .toInteger(),
             -32007);
    QCOMPARE(place(), u"Theirs at 1"_s);

    // With everything seen the layer goes, and the agent is told so when it draws again.
    window->waitForView(window->revision());
    QCOMPARE(window->shown.size(), qsizetype(busy.done));
    window->result(removal(window->seen()));
    QCOMPARE(place(), u"gone"_s);
    QCOMPARE(agent->refused("draw.circle"_L1, circle(id)).value("code"_L1).toInteger(), -32010);
    window->waitForView(window->revision());
    QVERIFY(window->shown.isEmpty());
    checkActivities(*window);
}

namespace {

QJsonObject companion(const QJsonValue& client, QLatin1StringView role, const QJsonValue& command) {
    return {{"client"_L1, client}, {"role"_L1, role}, {"command"_L1, command}};
}

QJsonArray numbers(const QJsonArray& clients) {
    QJsonArray all;
    for (const QJsonValue& client : clients)
        all.append(client["client"_L1]);
    return all;
}

// The clients of the last session.clients, once there are `wanted` of them.
QJsonArray attached(Client& window, qsizetype wanted) {
    QJsonArray clients;
    waitUntil(
        [&] {
            window.check();
            const QList<QJsonObject> all = window.notified("session.clients"_L1);
            if (all.isEmpty())
                return false;
            clients = all.last().value("clients"_L1).toArray();
            return clients.size() == wanted;
        },
        u"%1 other clients"_s.arg(wanted));
    return clients;
}

void needRefusal(const QJsonObject& error, QLatin1StringView code, bool unsaved,
                 const QJsonArray& clients) {
    need(error.value("code"_L1).toInteger() == -32010 && data(error).value("code"_L1) == code &&
             data(error).value("unsaved"_L1) == QJsonValue(unsaved) &&
             data(error).value("clients"_L1).toArray() == clients,
         u"Refused in another way than with %1 and %2: %3"_s.arg(code, text(clients), text(error)));
}

void needClosing(Client& client, QLatin1StringView reason) {
    client.waitForEnd();
    const QList<QJsonObject> told = client.notified("session.closing"_L1);
    need(told.size() == 1 && told.first() == QJsonObject{{"reason"_L1, reason}},
         u"Not told once of the end"_s);
}

} // namespace

void AcceptClients::closeAttached() {
    const Folder folder;
    const QString drawing = folder.drawing(kSlowImport);
    Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const QJsonValue number = attached(*window, 1).at(0)["client"_L1];

    needRefusal(window->refused("project.close"_L1), "clients_attached"_L1, false,
                {companion(number, "mcp"_L1, QJsonValue::Null)});
    window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 0, 0));
    needRefusal(window->refused("project.close"_L1), "clients_attached"_L1, true,
                {companion(number, "mcp"_L1, QJsonValue::Null)});

    // Only the owner may close, whatever the arguments.
    QVERIFY(
        agent->refused("project.close"_L1, {{"discard"_L1, true}}).value("code"_L1).toInteger() !=
        0);

    const qint64 request = agent->command("project.import"_L1, importing(drawing));
    activity(*window, "activity.started"_L1, "project.import"_L1);
    const QJsonArray busy{companion(number, "mcp"_L1, "project.import"_L1)};
    needRefusal(window->refused("project.close"_L1), "clients_attached"_L1, true, busy);
    needRefusal(window->refused("project.close"_L1, {{"discard"_L1, true}}), "clients_attached"_L1,
                true, busy);
    needRefusal(window->refused("project.close"_L1, {{"disconnect"_L1, QJsonArray{number}}}),
                "unsaved_changes"_L1, true, busy);
    QVERIFY(
        window
            ->error(window->command(
                "project.close"_L1,
                {{"save"_L1, true}, {"discard"_L1, true}, {"disconnect"_L1, QJsonArray{number}}}))
            .value("code"_L1)
            .toInteger() != 0);
    // A refused close cancels nothing.
    QCOMPARE(agent->revision(), 1);
    QVERIFY2(!agent->answered(request), "The import was over before the window closed.");

    const qint64 closing = window->command(
        "project.close"_L1,
        {{"discard"_L1, true}, {"disconnect"_L1, QJsonArray{number, number.toInteger() + 50}}});
    window->result(closing);
    const QJsonObject error = agent->error(request);
    QCOMPARE(error.value("code"_L1).toInteger(), -32003);
    QCOMPARE(data(error).value("by"_L1), "gui"_L1);
    needClosing(*agent, "closed"_L1);
    needClosing(*window, "closed"_L1);
    host.waitForExit();
    QVERIFY(!QFile::exists(folder.project()));
}

void AcceptClients::closeTwo() {
    const Folder folder;
    const QString drawing = folder.drawing(kSlowImport);
    Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const ClientPtr script = host.attach(u"cli"_s);
    const QJsonArray named = numbers(attached(*window, 2));

    const qint64 first = agent->command("project.import"_L1, importing(drawing));
    activity(*window, "activity.started"_L1, "project.import"_L1);
    const qint64 second = script->command("draw.circle"_L1, circle(u"l1"_s));
    activity(*window, "activity.queued"_L1, "draw.circle"_L1);
    QJsonArray clients{companion(named.at(0), "mcp"_L1, "project.import"_L1),
                       companion(named.at(1), "cli"_L1, "draw.circle"_L1)};
    needRefusal(window->refused("project.close"_L1), "clients_attached"_L1, false, clients);
    // One of the two is not enough.
    for (const QJsonValue& one : named)
        needRefusal(window->refused("project.close"_L1,
                                    {{"discard"_L1, true}, {"disconnect"_L1, QJsonArray{one}}}),
                    "clients_attached"_L1, false, clients);

    // Nor are both, if another came meanwhile.
    const ClientPtr late = host.attach(u"cli"_s);
    const QJsonArray all = numbers(attached(*window, 3));
    clients.append(companion(all.at(2), "cli"_L1, QJsonValue::Null));
    needRefusal(
        window->refused("project.close"_L1, {{"discard"_L1, true}, {"disconnect"_L1, named}}),
        "clients_attached"_L1, false, clients);
    QVERIFY2(!agent->answered(first) && !script->answered(second), "The import was too quick.");

    window->run("project.close"_L1, {{"discard"_L1, true}, {"disconnect"_L1, all}});
    QCOMPARE(data(agent->error(first)).value("code"_L1), "cancelled"_L1);
    QCOMPARE(data(script->error(second)).value("code"_L1), "cancelled"_L1);
    for (Client* client : {agent.get(), script.get(), late.get()})
        needClosing(*client, "closed"_L1);
    host.waitForExit();
}

void AcceptClients::closeOwnImport() {
    const Folder folder;
    const QString drawing = folder.drawing(kSlowImport);
    Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const QJsonValue number = attached(*window, 1).at(0)["client"_L1];
    const QJsonArray clients{companion(number, "mcp"_L1, QJsonValue::Null)};

    qint64 request = window->command("project.import"_L1, importing(drawing));
    needRefusal(window->refused("project.close"_L1), "clients_attached"_L1, false, clients);
    QVERIFY2(!window->answered(request), "The import was over before the window closed.");
    QCOMPARE(window->result(request).value("revision"_L1).toInteger(), 1);

    request = window->command("project.import"_L1, importing(drawing));
    // Two connections have no order between them, so the circle could come first. Once this is
    // answered, the host has the import.
    needRefusal(window->refused("project.close"_L1), "clients_attached"_L1, true, clients);
    const qint64 waiting = agent->command("draw.circle"_L1, circle(u"l1"_s));
    activity(*window, "activity.queued"_L1, "draw.circle"_L1);
    needRefusal(window->refused("project.close"_L1), "clients_attached"_L1, true,
                {companion(number, "mcp"_L1, "draw.circle"_L1)});
    QVERIFY2(!window->answered(request), "The import was over before the window closed.");
    const qint64 closing = window->command(
        "project.close"_L1, {{"discard"_L1, true}, {"disconnect"_L1, QJsonArray{number}}});
    QCOMPARE(data(window->error(request)).value("code"_L1), "cancelled"_L1);
    QCOMPARE(data(window->error(request)).value("by"_L1), "gui"_L1);
    QCOMPARE(data(agent->error(waiting)).value("code"_L1), "cancelled"_L1);
    QCOMPARE(window->result(closing).value("revision"_L1).toInteger(), 1);
    needClosing(*agent, "closed"_L1);
    host.waitForExit();
}

void AcceptClients::closeSave() {
    for (int round = 0; round < 6; ++round) {
        const Folder folder;
        QString id;
        qint64 done = 0;
        {
            Host host(folder, folder.project(), u"new"_s);
            const ClientPtr window = host.begin(u"gui"_s);
            const ClientPtr agent = host.attach(u"mcp"_s);
            const QJsonArray named = numbers(attached(*window, 1));
            id = drawn(window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 0, 0)));
            Busy busy(*agent,
                      [&](qint64) { return std::pair("transform.move"_L1, move(id, 0.5, 0)); });
            busy.waitForMore(20 + 7 * round);
            const QJsonObject closed = window->run(
                "project.close"_L1,
                {{"save"_L1, true}, {"path"_L1, folder.project()}, {"disconnect"_L1, named}});
            const QJsonObject told = agent->notification("session.closing"_L1);
            QCOMPARE(told.value("reason"_L1), "closed"_L1);
            busy.stop();
            // Here both hang up as soon as they know. The other tests leave that to the host.
            window->leave();
            agent->leave();
            host.waitForExit();
            done = busy.done;
            QCOMPARE(closed.value("revision"_L1).toInteger(), 1 + done);
            QCOMPARE(agent->unanswered(), 0);
            QCOMPARE(busy.refusals.size(), 1);
            const QJsonObject last = data(QJsonDocument::fromJson(busy.refusals.first().toUtf8())
                                              .object()
                                              .value("error"_L1)
                                              .toObject());
            QVERIFY2(last.value("code"_L1) == "cancelled"_L1 ||
                         last.value("code"_L1) == "closing"_L1,
                     qPrintable(busy.refusals.first()));
        }
        // Nothing is left to recover, or open would be refused.
        const Host again(folder, folder.project(), u"open"_s);
        const ClientPtr reader = again.attach(u"cli"_s, true);
        reader->run("project.open"_L1);
        QCOMPARE(text(bounds(*reader, id)), text(moved({0, 0, 40, 20}, 0.5 * double(done), 0)));
    }
}

void AcceptClients::closeRefusedSave() {
    const Folder folder;
    Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const QJsonArray named = numbers(attached(*window, 1));
    window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 0, 0));

    QFile file(folder.project());
    QVERIFY(file.open(QFile::WriteOnly) && file.write("not yours") == 9);
    file.close();
    const QJsonObject close{
        {"save"_L1, true}, {"path"_L1, folder.project()}, {"disconnect"_L1, named}};
    const QJsonObject error = window->refused("project.close"_L1, close);
    QCOMPARE(error.value("code"_L1).toInteger(), -32010);
    QCOMPARE(data(error).value("code"_L1), "already_exists"_L1);
    QVERIFY(file.open(QFile::ReadOnly));
    QCOMPARE(file.readAll(), "not yours");
    file.close();

    // Commands are accepted again, of everybody.
    QCOMPARE(agent->run("draw.circle"_L1, circle(u"l1"_s)).value("revision"_L1).toInteger(), 2);
    QCOMPARE(window->run("draw.circle"_L1, circle(u"l1"_s)).value("revision"_L1).toInteger(), 3);
    QVERIFY(agent->notified("session.closing"_L1).isEmpty());
    QVERIFY(file.remove());
    QCOMPARE(window->run("project.close"_L1, close).value("revision"_L1).toInteger(), 3);
    needClosing(*agent, "closed"_L1);
    host.waitForExit();
    QVERIFY(QFileInfo(folder.project()).size() > 100);
}

void AcceptClients::lostClient() {
    const Folder folder;
    const QString drawing = folder.drawing(kSlowImport);
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const ClientPtr script = host.attach(u"cli"_s);
    const QJsonArray before = attached(*window, 2);

    // First the one whose command waits, then the one whose command runs.
    agent->command("project.import"_L1, importing(drawing));
    const qint64 running = activity(*window, "activity.started"_L1, "project.import"_L1);
    script->command("draw.circle"_L1, circle(u"l1"_s));
    const qint64 waiting = activity(*window, "activity.queued"_L1, "draw.circle"_L1);
    script->leave();
    QCOMPARE(ended(*window, waiting).value("outcome"_L1), "cancelled"_L1);
    QCOMPARE(attached(*window, 1), QJsonArray{before.at(0)});
    agent->leave();
    QCOMPARE(ended(*window, running).value("outcome"_L1), "cancelled"_L1);
    QCOMPARE(attached(*window, 0), QJsonArray());

    QCOMPARE(window->revision(), 0);
    QCOMPARE(count(*window, u"all"_s), 0);
    QCOMPARE(window->run("draw.circle"_L1, circle(u"l1"_s)).value("revision"_L1).toInteger(), 1);

    // Numbers of clients are never given out again.
    QSet<qint64> used;
    for (const QJsonValue& client : before)
        used.insert(client["client"_L1].toInteger());
    for (int i = 0; i < 5; ++i) {
        const ClientPtr next = host.attach(u"mcp"_s);
        const qint64 number = attached(*window, 1).at(0)["client"_L1].toInteger();
        QVERIFY(number > 0 && !used.contains(number));
        used.insert(number);
        next->leave();
        attached(*window, 0);
    }
    checkActivities(*window);
}

void AcceptClients::lostOwner() {
    const Folder folder;
    QString id;
    qint64 done = 0;
    qsizetype unanswered = 0;
    {
        Host host(folder, folder.project(), u"new"_s);
        const ClientPtr window = host.begin(u"gui"_s);
        const ClientPtr agent = host.attach(u"mcp"_s);
        id = drawn(window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 0, 0)));
        window->run("project.save"_L1, {{"path"_L1, folder.project()}});
        Busy busy(*agent, [&](qint64) { return std::pair("transform.move"_L1, move(id, 0.5, 0)); });
        busy.waitForMore(30);
        window->leave();
        needClosing(*agent, "owner_lost"_L1);
        host.waitForExit();
        done = busy.done;
        unanswered = agent->unanswered();
    }
    {
        // The edits after the save are not thrown away without a question.
        const Host again(folder, folder.project(), u"open"_s);
        const ClientPtr reader = again.attach(u"cli"_s, true);
        QCOMPARE(data(reader->refused("project.open"_L1)).value("code"_L1), "recovery_required"_L1);
    }
    const Host again(folder, folder.project(), u"recover"_s);
    const ClientPtr reader = again.attach(u"cli"_s, true);
    reader->run("project.recover"_L1);
    const double way = bounds(*reader, id).left;
    // An edit without an answer may have been committed.
    QVERIFY2(way >= 0.5 * double(done) && way <= 0.5 * double(done + unanswered),
             qPrintable(u"%1 mm after %2 edits"_s.arg(way).arg(done)));
}

void AcceptClients::staleRevisions() {
    const Folder folder;
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const ClientPtr script = host.attach(u"cli"_s);
    const std::vector<Client*> clients{window.get(), agent.get(), script.get()};
    const QString id = drawn(window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 0, 0)));

    // All three have seen the same and send at once. Exactly one may win.
    constexpr int kRounds = 60;
    for (int round = 0; round < kRounds; ++round) {
        const qint64 revision = window->revision();
        const bool whole = round % 2 == 0;
        const QJsonObject controls =
            whole ? QJsonObject{{"if_revision"_L1, revision}} : unchanged(revision, {id});
        std::vector<std::pair<Client*, qint64>> sent;
        for (size_t i = 0; i < clients.size(); ++i) {
            Client* client = clients.at((i + size_t(round)) % clients.size());
            sent.emplace_back(client,
                              client->command("transform.move"_L1, move(id, 1, 0), controls));
        }
        int won = 0;
        for (const auto& [client, request] : sent) {
            const QJsonObject reply = client->reply(request);
            if (reply.contains("result"_L1)) {
                ++won;
                QCOMPARE(reply.value("result"_L1)["revision"_L1].toInteger(), revision + 1);
                continue;
            }
            const QJsonObject error = reply.value("error"_L1).toObject();
            QCOMPARE(error.value("code"_L1).toInteger(), whole ? -32001 : -32007);
            QCOMPARE(data(error).value("code"_L1),
                     whole ? "revision_conflict"_L1 : "items_changed"_L1);
            QCOMPARE(data(error).value("revision"_L1).toInteger(), revision + 1);
        }
        QCOMPARE(won, 1);
    }
    QCOMPARE(text(bounds(*window, id)), text(Box{kRounds, 0, kRounds + 40, 20}));
    // if_revision also holds for reading.
    QCOMPARE(
        agent->refused("project.info"_L1, {}, {{"if_revision"_L1, 1}}).value("code"_L1).toInteger(),
        -32001);
    checkActivities(*window);
}

void AcceptClients::order() {
    const Folder folder;
    const QString drawing = folder.drawing(kSlowImport);
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    std::vector<ClientPtr> others;
    for (int i = 0; i < 5; ++i)
        others.push_back(host.attach(i % 2 == 0 ? u"cli"_s : u"mcp"_s));
    attached(*window, 6);

    const qint64 first = agent->command("project.import"_L1, importing(drawing));
    activity(*window, "activity.started"_L1, "project.import"_L1);
    std::vector<qint64> requests;
    qsizetype from = window->log.size();
    // The last one attached goes first, so that the order is not that of attaching.
    std::ranges::reverse(others);
    QList<qint64> queued;
    for (const ClientPtr& other : others) {
        requests.push_back(other->command("draw.circle"_L1, circle(u"l1"_s)));
        queued.append(activity(*window, "activity.queued"_L1, "draw.circle"_L1, from));
        from = window->log.size();
    }
    // Nobody may have two at once, and the refused one leaves the first alone.
    const QJsonObject error = others.front()->refused("project.info"_L1);
    QCOMPARE(error.value("code"_L1).toInteger(), -32002);
    QCOMPARE(data(error).value("code"_L1), "busy"_L1);
    QVERIFY2(!agent->answered(first), "The import was over too early.");

    QCOMPARE(agent->result(first).value("revision"_L1).toInteger(), 1);
    for (size_t i = 0; i < others.size(); ++i)
        QCOMPARE(others.at(i)->result(requests.at(i)).value("revision"_L1).toInteger(),
                 qint64(i) + 2);
    ended(*window, queued.last());
    QList<qint64> started;
    for (const QJsonObject& params : window->notified("activity.started"_L1))
        if (params.value("command"_L1) == "draw.circle"_L1)
            started.append(params.value("activity"_L1).toInteger());
    QCOMPARE(started, queued);
    checkActivities(*window);
}

void AcceptClients::stalledReplies() {
    const Folder folder;
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const ClientPtr hung = host.attach(u"cli"_s);
    attached(*window, 2);
    const QString id = drawn(window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 0, 0)));
    window->run("transform.array"_L1, {{"objects"_L1, id},
                                       {"kind"_L1, "grid"_L1},
                                       {"columns"_L1, 32},
                                       {"rows"_L1, 32},
                                       {"spacing"_L1, QJsonArray{50, 25}}});
    const QJsonObject list{{"objects"_L1, "all"_L1}};
    const auto size =
        QJsonDocument(agent->run("query.list"_L1, list)).toJson(QJsonDocument::Compact).size();
    // The program may keep 16 MiB for it, and the system some more.
    const qsizetype enough = 2 * 16'777'216 / size;

    hung->stall();
    qsizetype asked = 0;
    qint64 slowest = 0;
    double way = 0;
    const auto connected = [&] {
        return window->notified("session.clients"_L1).last()["clients"_L1].toArray().size();
    };
    while (connected() == 2) {
        QVERIFY2(asked <= enough, "A client that reads nothing is kept for ever.");
        const qsizetype from = window->log.size();
        hung->command("query.list"_L1, list);
        ++asked;
        QElapsedTimer clock;
        clock.start();
        window->run("transform.move"_L1, move(id, 0.5, 0));
        agent->run("transform.move"_L1, move(id, 0.5, 0));
        way += 1;
        slowest = std::max(slowest, clock.elapsed());
        waitUntil(
            [&] {
                window->check();
                for (qsizetype i = from; i < window->log.size(); ++i) {
                    const QJsonObject& message = window->log.at(i);
                    if (message.value("method"_L1) == "session.clients"_L1)
                        return true;
                    if (message.value("method"_L1) != "activity.started"_L1 ||
                        message.value("params"_L1)["command"_L1] != "query.list"_L1)
                        continue;
                    const QJsonValue number = message.value("params"_L1)["activity"_L1];
                    for (const QJsonObject& end : window->notified("activity.ended"_L1))
                        if (end.value("activity"_L1) == number)
                            return true;
                }
                return false;
            },
            u"the end of a query that nobody reads"_s);
    }
    qInfo("Disconnected after %lld replies of %lld bytes, the others waited %lld ms at most",
          qlonglong(asked), qlonglong(size), qlonglong(slowest));
    QVERIFY2(asked * size > 8'000'000, "It was disconnected far too early.");
    QVERIFY2(slowest < 5000, "The others had to wait for it.");
    QCOMPARE(text(bounds(*agent, id)), text(Box{way, 0, way + 40, 20}));
    checkActivities(*window);
}

void AcceptClients::stalledView() {
    const Folder folder;
    constexpr int kLines = 20'000;
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const ClientPtr viewer = host.attach(u"cli"_s);
    agent->run("project.import"_L1, importing(folder.drawing(kLines)));
    viewer->call("view.subscribe"_L1);
    viewer->waitForView(1);
    QCOMPARE(viewer->shown.size(), qsizetype(kLines));

    // Every move sends all objects again, together much more than the host may keep for one.
    viewer->stall();
    qint64 slowest = 0;
    constexpr int kMoves = 40;
    for (int i = 0; i < kMoves; ++i) {
        QElapsedTimer clock;
        clock.start();
        agent->run("transform.move"_L1, move(u"all"_s, 0.5, 0));
        window->revision();
        slowest = std::max(slowest, clock.elapsed());
    }
    const qint64 revision = agent->revision();
    QCOMPARE(revision, 1 + kMoves);
    window->waitForView(revision);
    // One move of so many lines alone takes about 5 s with the sanitizers.
    constexpr qint64 kNoWait = hobel::test::kIsSanitized ? 50'000 : 5000;
    QVERIFY2(slowest < kNoWait, "The others had to wait for it.");

    // Views are paced, so it may still be there. Then it must end up with the same picture.
    viewer->resume();
    waitUntil(
        [&] {
            viewer->check();
            return viewer->closed || viewer->shownRevision == revision;
        },
        u"the last view or the end"_s);
    qInfo("The viewer %s, with %lld full views. The others waited %lld ms at most",
          viewer->closed ? "was disconnected" : "caught up", qlonglong(viewer->snapshots),
          qlonglong(slowest));
    if (!viewer->closed) {
        QCOMPARE(viewer->shown.size(), window->shown.size());
        for (auto object = window->shown.cbegin(); object != window->shown.cend(); ++object) {
            const Shown same = viewer->shown.value(object.key());
            QVERIFY(same.box == object->box && same.order == object->order &&
                    same.layer == object->layer);
        }
    }
}

void AcceptClients::selection() {
    const Folder folder;
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const ClientPtr script = host.attach(u"cli"_s);
    QStringList ids;
    for (int i = 0; i < 5; ++i)
        ids.append(drawn(window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 60 * i, 0))));
    const qint64 revision = window->revision();
    const auto get = [](Client& client) {
        const QJsonObject value = client.run("selection.get"_L1).value("value"_L1).toObject();
        return u"%1: %2"_s.arg(value.value("generation"_L1).toInteger(-1))
            .arg(strings(value.value("ids"_L1)).join(u' '));
    };
    const auto expect = [&](qint64 generation, const QStringList& selected) {
        const QString all = u"%1: %2"_s.arg(generation).arg(selected.join(u' '));
        for (Client* client : {window.get(), agent.get(), script.get()})
            need(get(*client) == all, get(*client) + u" instead of "_s + all);
        qsizetype told = 0;
        for (const QJsonObject& params : window->notified("selection.changed"_L1)) {
            ++told;
            need(params.value("generation"_L1).toInteger() == told, u"A generation is missing"_s);
        }
        need(told == generation, u"Told of %1 of %2 changes"_s.arg(told).arg(generation));
        need(agent->notified("selection.changed"_L1).isEmpty(), u"Told to somebody else"_s);
        if (told > 0) {
            const QJsonObject last = window->notified("selection.changed"_L1).last();
            need(last.value("total"_L1).toInteger(-1) == selected.size(), text(last));
        }
    };
    const auto set = [](Client& client, const QStringList& selected) {
        return client.run("selection.set"_L1, {{"ids"_L1, QJsonArray::fromStringList(selected)}})
            .value("value"_L1)
            .toObject();
    };

    expect(0, {});
    set(*agent, {ids.at(3), ids.at(0), ids.at(1)});
    expect(1, {ids.at(0), ids.at(1), ids.at(3)});
    // The same again is no change, whoever asks.
    set(*window, {ids.at(0), ids.at(1), ids.at(3)});
    expect(1, {ids.at(0), ids.at(1), ids.at(3)});
    script->run("selection.set"_L1, {{"select"_L1, "all"_L1}});
    expect(2, ids);
    QCOMPARE(window->revision(), revision);

    // Pages belong to one generation.
    const QJsonObject page{{"offset"_L1, 2}, {"limit"_L1, 2}, {"generation"_L1, 2}};
    QCOMPARE(strings(agent->run("selection.get"_L1, page).value("value"_L1)["ids"_L1]),
             ids.mid(2, 2));
    set(*window, ids.first(4));
    const QJsonObject error = agent->refused("selection.get"_L1, page);
    QCOMPARE(error.value("code"_L1).toInteger(), -32010);
    QCOMPARE(data(error).value("code"_L1), "selection_changed"_L1);
    expect(3, ids.first(4));

    // Two go in one commit of another client: one generation more.
    agent->run("arrange.delete"_L1, {{"objects"_L1, QString(ids.at(0) + u' ' + ids.at(4))}});
    expect(4, ids.mid(1, 3));
    QCOMPARE(window->notified("selection.changed"_L1).last()["revision"_L1].toInteger(),
             revision + 1);
    const QString group = drawn(
        script->run("arrange.group"_L1, {{"objects"_L1, QString(ids.at(1) + u' ' + ids.at(2))}}));
    expect(5, {ids.at(3)});
    // An edit that leaves all of them there is no change of the selection.
    agent->run("transform.move"_L1, move(ids.at(3), 1, 0));
    expect(5, {ids.at(3)});

    // A selection of what is gone, grouped or there takes what is there.
    const QJsonObject value = set(*window, {ids.at(0), ids.at(1), ids.at(3), group});
    QCOMPARE(value.value("ignored"_L1)["total"_L1].toInteger(), 2);
    QCOMPARE(strings(value.value("ignored"_L1)["ids"_L1]), ids.first(2));
    expect(6, {ids.at(3), group});
    // "selected" means what is selected when the command runs.
    agent->run("arrange.delete"_L1, {{"objects"_L1, "selected"_L1}});
    expect(7, {});
    QCOMPARE(count(*window, u"all"_s), 0);
    // Undo brings objects back, but not into the selection.
    agent->run("project.undo"_L1);
    expect(7, {});
    checkActivities(*window);
}

void AcceptClients::pages() {
    const Folder folder;
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const QString mine = drawn(window->run("draw.rectangle"_L1, rectangle(u"l1"_s, 0, 0)));
    const QString theirs = drawn(agent->run("draw.rectangle"_L1, rectangle(u"l1"_s, 0, 0)));
    const auto array = [](const QString& id, int columns) {
        return QJsonObject{{"objects"_L1, id},
                           {"kind"_L1, "grid"_L1},
                           {"columns"_L1, columns},
                           {"spacing"_L1, QJsonArray{0.5, 0}}};
    };
    const qint64 request = agent->command("transform.array"_L1, array(theirs, 1501));
    const QJsonObject result = agent->result(request);
    QCOMPARE(result.value("truncated"_L1), QJsonValue(true));
    QCOMPARE(result.value("counts"_L1)["created"_L1].toInteger(), 1500);
    QStringList all = strings(result.value("created"_L1));
    QCOMPARE(all.size(), 1024);
    const qint64 revision = result.value("revision"_L1).toInteger();

    // Edits and long results of another client do not touch it.
    const qint64 own = window->command("transform.array"_L1, array(mine, 1101));
    window->result(own);
    window->run("arrange.delete"_L1, {{"objects"_L1, "all"_L1}});
    const auto page = [](qint64 id, qint64 offset) {
        return QJsonObject{{"request"_L1, id},
                           {"list"_L1, "created"_L1},
                           {"offset"_L1, offset},
                           {"limit"_L1, 300}};
    };
    while (all.size() < 1500) {
        const QJsonObject more = agent->call("result.ids"_L1, page(request, all.size()));
        QCOMPARE(more.value("revision"_L1).toInteger(), revision);
        QCOMPARE(more.value("total"_L1).toInteger(), 1500);
        QCOMPARE(more.value("offset"_L1).toInteger(), all.size());
        QVERIFY(!strings(more.value("ids"_L1)).isEmpty());
        all += strings(more.value("ids"_L1));
    }
    QCOMPARE(all.size(), 1500);
    QVERIFY(std::ranges::is_sorted(all));
    QCOMPARE(QSet<QString>(all.begin(), all.end()).size(), 1500);

    // A number of another connection's request says nothing here, and the next command ends it.
    const auto expired = [&](Client& client, qint64 id) {
        return data(client.error(client.send("result.ids"_L1, page(id, 0)))).value("code"_L1);
    };
    QVERIFY(own != request);
    QCOMPARE(expired(*agent, own), "result_expired"_L1);
    agent->run("project.info"_L1);
    QCOMPARE(expired(*agent, request), "result_expired"_L1);
}

void AcceptClients::takeover() {
    const Folder folder;
    const QString drawing = folder.drawing(kSlowImport);
    Host host(folder, folder.project(), u"new"_s);
    const ClientPtr agent = host.begin(u"mcp"_s);
    const ClientPtr script = host.attach(u"cli"_s);
    QCOMPARE(script->hello.value("owner"_L1), QJsonValue(false));
    QCOMPARE(script->hello.value("state"_L1), "ready"_L1);
    // Without a window there is no selection.
    for (const auto& [name, args] :
         {std::pair("selection.get"_L1, QJsonObject{}),
          std::pair("query.find"_L1, QJsonObject{{"objects"_L1, "selected"_L1}})}) {
        const QJsonObject error = agent->refused(name, args);
        QCOMPARE(error.value("code"_L1).toInteger(), -32010);
        QCOMPARE(data(error).value("code"_L1), "no_gui"_L1);
    }

    // A window that comes while others work is told what runs and what waits.
    const qint64 first = agent->command("project.import"_L1, importing(drawing));
    QCOMPARE(agent->revision(), 0);
    const qint64 second = script->command("draw.circle"_L1, circle(u"l1"_s));
    QCOMPARE(script->revision(), 0);
    const ClientPtr window = host.attach(u"gui"_s);
    QCOMPARE(window->hello.value("owner"_L1), QJsonValue(true));
    QCOMPARE(window->hello.value("state"_L1), "ready"_L1);
    QCOMPARE(window->hello.value("revision"_L1).toInteger(-1), 0);
    const QJsonArray clients = attached(*window, 2);
    QCOMPARE(clients.at(0)["role"_L1], "mcp"_L1);
    QCOMPARE(clients.at(1)["role"_L1], "cli"_L1);
    QVERIFY(clients.at(0)["client"_L1].toInteger() < clients.at(1)["client"_L1].toInteger());
    activity(*window, "activity.started"_L1, "project.import"_L1);
    const qint64 waiting = activity(*window, "activity.queued"_L1, "draw.circle"_L1);
    QVERIFY2(!agent->answered(first), "The import was over before the window came.");
    QCOMPARE(agent->notification("session.detached"_L1), QJsonObject());
    QVERIFY(script->notified("session.detached"_L1).isEmpty());

    QCOMPARE(agent->result(first).value("revision"_L1).toInteger(), 1);
    QCOMPARE(script->result(second).value("revision"_L1).toInteger(), 2);
    QCOMPARE(ended(*window, waiting).value("outcome"_L1), "done"_L1);
    // The former owner cannot close, and its end is no longer that of the session.
    QVERIFY(data(agent->refused("project.close"_L1,
                                {{"discard"_L1, true}, {"disconnect"_L1, numbers(clients)}}))
                .value("code"_L1)
                .isString());
    agent->leave();
    QCOMPARE(attached(*window, 1).at(0)["role"_L1], "cli"_L1);
    idle(300);
    QVERIFY(host.runs());
    QCOMPARE(script->run("draw.circle"_L1, circle(u"l1"_s)).value("revision"_L1).toInteger(), 3);
    checkActivities(*window);
}

void AcceptClients::connections() {
    const Folder folder;
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.begin(u"gui"_s);

    const auto refused = [&](const QString& role, const QJsonObject& greeting) {
        const ClientPtr client = host.connect(role);
        const QJsonObject error = client->error(client->send("hello"_L1, greeting));
        client->waitForEnd();
        return error.value("code"_L1).toInteger();
    };
    QCOMPARE(refused(u"second gui"_s, host.greeting(u"gui"_s)), -32002);
    QJsonObject stale = host.greeting(u"mcp"_s);
    stale.insert("instance"_L1, randomId());
    QCOMPARE(refused(u"stale mcp"_s, stale), -32005);
    QJsonObject newer = host.greeting(u"mcp"_s);
    newer.insert("major"_L1, 2);
    QCOMPARE(refused(u"newer mcp"_s, newer), -32000);

    // One that breaks the rules is cut off, and nobody else notices.
    const ClientPtr agent = host.attach(u"mcp"_s);
    const auto cutOff = [&](quint8 kind, const QByteArray& body) {
        const ClientPtr odd = host.attach(u"cli"_s);
        attached(*window, 2);
        odd->sendRaw(kind, body);
        odd->waitForEnd();
        attached(*window, 1);
    };
    cutOff(9, "{}");
    cutOff(2, "{}");
    cutOff(1, "");
    cutOff(1, "{\"jsonrpc\":");
    cutOff(1, "{}");
    QCOMPARE(agent->run("draw.circle"_L1, circle(u"l1"_s)).value("revision"_L1).toInteger(), 1);

    // At most 32 connections, and room again after one has left.
    std::vector<ClientPtr> many;
    for (int i = 2; i < 32; ++i)
        many.push_back(host.attach(u"cli"_s));
    attached(*window, 31);
    bool attachedTooMany = false;
    try {
        const ClientPtr tooMany = host.attach(u"cli"_s);
        attachedTooMany = true;
    } catch (const Broken&) {
        attachedTooMany = false;
    }
    QVERIFY(!attachedTooMany);
    QCOMPARE(agent->revision(), 1);
    many.back()->leave();
    many.pop_back();
    attached(*window, 30);
    many.push_back(host.attach(u"cli"_s));
    attached(*window, 31);
    std::vector<qint64> requests;
    for (const ClientPtr& client : many)
        requests.push_back(client->command("draw.circle"_L1, circle(u"l1"_s)));
    QSet<qint64> revisions;
    for (size_t i = 0; i < many.size(); ++i)
        revisions.insert(many.at(i)->result(requests.at(i)).value("revision"_L1).toInteger());
    QCOMPARE(revisions.size(), 30);
    QCOMPARE(window->revision(), 31);
}

void AcceptClients::files() {
    const Folder folder;
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr window = host.attach(u"gui"_s, true);
    window->revision();
    const bool told = !window->notified("session.file"_L1).isEmpty();
    window->run("project.new"_L1);
    const ClientPtr agent = host.attach(u"mcp"_s);
    const ClientPtr script = host.attach(u"cli"_s);
    const auto expect = [&](const QString& path, const QJsonValue& saved) {
        const QJsonObject wanted{
            {"path"_L1, path}, {"shown"_L1, path}, {"saved_revision"_L1, saved}};
        for (Client* client : {window.get(), agent.get(), script.get()})
            client->notification("session.file"_L1, 0,
                                 [&](const QJsonObject& params) { return params == wanted; });
    };
    expect(folder.project(), QJsonValue::Null);
    window->run("draw.circle"_L1, circle(u"l1"_s));
    agent->run("project.save"_L1, {{"path"_L1, folder.project()}});
    expect(folder.project(), 1);
    script->run("draw.circle"_L1, circle(u"l1"_s));
    const QString elsewhere = folder.project(u"other.hbl"_s);
    window->run("project.save-as"_L1, {{"path"_L1, elsewhere}});
    expect(elsewhere, 2);
    const QJsonObject error = agent->refused("project.save"_L1, {{"path"_L1, folder.project()}});
    QCOMPARE(data(error).value("code"_L1), "path_changed"_L1);
    QCOMPARE(data(error).value("path"_L1), elsewhere);

    QVERIFY2(told, "The starter gets no session.file after its hello.");
}

namespace {

// What a client was told, in order. A reply is "reply".
QStringList told(const Client& client) {
    QStringList all;
    for (const QJsonObject& message : client.log)
        all.append(message.contains("method"_L1) ? message.value("method"_L1).toString()
                                                 : u"reply"_s);
    return all;
}

QJsonObject fileNote(const QString& path, const QJsonValue& saved) {
    return {{"path"_L1, path}, {"shown"_L1, path}, {"saved_revision"_L1, saved}};
}

// Every session.file so far, and none that is still on its way.
void needFileNotes(Client& client, const QList<QJsonObject>& wanted) {
    if (!client.closed)
        client.call("ping"_L1);
    const QList<QJsonObject> notes = client.notified("session.file"_L1);
    QStringList got;
    for (const QJsonObject& note : notes)
        got.append(text(note));
    need(notes == wanted, u"Told of another file, or not once: "_s + got.join(u' '));
}

} // namespace

// The answer, and then the file once, whether it is loaded or not.
void AcceptClients::afterHello() {
    const Folder folder;
    const QString drawing = folder.drawing(kSlowImport);
    const QString path = folder.project();
    const Host host(folder, path, u"new"_s);
    const ClientPtr agent = host.attach(u"mcp"_s, true);
    agent->call("ping"_L1);
    QCOMPARE(told(*agent), (QStringList{u"reply"_s, u"session.file"_s, u"reply"_s}));
    needFileNotes(*agent, {fileNote(path, QJsonValue::Null)});

    agent->run("project.new"_L1);
    needFileNotes(*agent, {fileNote(path, QJsonValue::Null), fileNote(path, QJsonValue::Null)});

    const ClientPtr script = host.attach(u"cli"_s);
    script->call("ping"_L1);
    QCOMPARE(told(*script), (QStringList{u"reply"_s, u"session.file"_s, u"reply"_s}));
    needFileNotes(*script, {fileNote(path, QJsonValue::Null)});

    const qint64 first = agent->command("project.import"_L1, importing(drawing));
    QCOMPARE(agent->revision(), 0);
    script->command("draw.circle"_L1, circle(u"l1"_s));
    QCOMPARE(script->revision(), 0);
    const ClientPtr window = host.attach(u"gui"_s);
    activity(*window, "activity.queued"_L1, "draw.circle"_L1);
    QVERIFY2(!agent->answered(first), "The import was over before the window came.");
    // The document does not say in which order a window gets the rest.
    QCOMPARE(told(*window).first(), u"reply"_s);
    needFileNotes(*window, {fileNote(path, QJsonValue::Null)});
}

void AcceptClients::fileWhileLoading() {
    const Folder folder;
    const QString path = folder.project();
    const QJsonObject empty = fileNote(path, QJsonValue::Null);
    {
        const Host host(folder, path, u"new"_s);
        const ClientPtr window = host.begin(u"gui"_s);
        window->run("draw.circle"_L1, circle(u"l1"_s));
        window->run("project.save"_L1, {{"path"_L1, path}});
        needFileNotes(*window, {empty, empty, fileNote(path, 1)});
    }
    {
        // Without an edit after the save there is nothing to recover.
        const Host host(folder, path, u"open"_s);
        const ClientPtr window = host.attach(u"gui"_s, true);
        needFileNotes(*window, {empty});
        const QJsonObject opened = window->run("project.open"_L1);
        QCOMPARE(opened.value("revision"_L1).toInteger(-1), 0);
        needFileNotes(*window, {empty, fileNote(path, 0)});
        window->run("draw.circle"_L1, circle(u"l1"_s));
        window->run("draw.circle"_L1, circle(u"l1"_s));
    }
    {
        const Host host(folder, path, u"recover"_s);
        const ClientPtr window = host.attach(u"gui"_s, true);
        needFileNotes(*window, {empty});
        QCOMPARE(window->run("project.recover"_L1).value("revision"_L1).toInteger(), 2);
        needFileNotes(*window, {empty, fileNote(path, 0)});
        const ClientPtr agent = host.attach(u"mcp"_s);
        QCOMPARE(agent->hello.value("revision"_L1).toInteger(), 2);
        needFileNotes(*agent, {fileNote(path, 0)});
    }

    // One that cannot be read. What was said after hello is all.
    const QString bad = folder.project(u"bad.hbl"_s);
    QFile file(bad);
    QVERIFY(file.open(QFile::WriteOnly) && file.write("no project") == 10);
    file.close();
    Host host(folder, bad, u"open"_s);
    const ClientPtr window = host.attach(u"gui"_s, true);
    window->refused("project.open"_L1);
    needClosing(*window, "closed"_L1);
    needFileNotes(*window, {fileNote(bad, QJsonValue::Null)});
    window->leave();
    waitUntil([&] { return !host.runs(); }, u"the end of the host"_s);
}

// With nothing else to refuse: no changes would be lost, and everybody is named.
void AcceptClients::closeByAnother() {
    QJsonArray everybody;
    for (int number = 1; number <= 40; ++number) // those that are not there are ignored
        everybody.append(number);
    const Folder folder;
    const Host host(folder, folder.project(), u"new"_s);
    const ClientPtr owner = host.begin(u"mcp"_s);
    const ClientPtr script = host.attach(u"cli"_s);
    const QJsonObject all{{"discard"_L1, true}, {"disconnect"_L1, everybody}};
    script->refused("project.close"_L1, all);
    const ClientPtr window = host.attach(u"gui"_s); // is the owner now
    owner->refused("project.close"_L1, all);
    script->refused("project.close"_L1, all);
    QCOMPARE(script->run("draw.circle"_L1, circle(u"l1"_s)).value("revision"_L1).toInteger(), 1);
    QCOMPARE(owner->revision(), 1);
    window->run("project.close"_L1, all);
    needClosing(*owner, "closed"_L1);
    needClosing(*script, "closed"_L1);
}

HOBEL_PARTS_TEST_MAIN(AcceptClients)
#include "accept_clients.moc"
