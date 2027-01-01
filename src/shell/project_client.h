// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "proto/host_finder.h"
#include "proto/message.h"
#include "proto/view.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QTimer>

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

namespace hobel::shell {

struct ClientTimes {
    proto::FindTimes find;
    std::chrono::milliseconds ping{2000};
    std::chrono::milliseconds silent{10000};
    std::chrono::milliseconds exit{5000}; // for a host to end after its last word
};

// The window's side of one project: the connection to its host, the read-only copy to draw,
// and the commands on their way (docs/protocol.md). It does not ask or show anything. Deleting
// it before it has ended kills a host that it started.
class ProjectClient : public QObject {
    Q_OBJECT
public:
    enum class State {
        Finding, // or starting a host
        Loading,
        Ready,
        Closing, // the host has agreed to close
        Ended    // of no more use
    };
    enum class End {
        Closed,  // as asked, by this window or by the host
        Failed,  // the project could not be opened. error() says why
        Crashed, // the host is gone or does not speak the protocol
        Stopped  // by stop()
    };
    using Outcome = std::variant<QJsonObject, proto::RpcError>;
    using Reply = std::function<void(const Outcome&)>;

    // Another program connected to the same project.
    struct Other {
        std::int64_t number = 0;
        QString role;
        QString command; // running or waiting. Empty if none
    };

    // `program` is the path of `hobel`.
    ProjectClient(proto::Registry registry, proto::ProjectPath path, proto::Mode mode,
                  QString program, ClientTimes times = {}, QObject* parent = nullptr);
    ~ProjectClient() override;

    // `args` are those of project.open, project.new or project.recover. Not used if the project
    // is open already.
    void start(QJsonObject args = {});

    State state() const;
    End end() const { return m_end; }
    const doc::Error& error() const { return m_error; }
    // Whether a save-as was under way at the end, or had ended without word of the new path.
    bool mayHaveMoved() const { return m_mayHaveMoved; }
    // The path that this one had asked for then. Empty if it was someone else.
    const QString& movesTo() const { return m_movesTo; }

    // Null before the first one.
    const proto::ViewPtr& view() const { return m_reader.view(); }

    // The path all programs know the project by. It changes when anyone saves it elsewhere.
    const QString& path() const { return m_path; }
    bool isUntitled() const;
    const QString& shownPath() const { return m_shown; }
    bool hasUnsaved() const;
    // The newest revision that the window shows or has made itself, with nothing unknown
    // before it.
    std::int64_t seen() const { return m_seen; }
    // What project.open had to say, see its declaration. Empty if another program opened it.
    const QJsonArray& notes() const { return m_notes; }
    const QString& readOnly() const { return m_readOnly; }
    // It was opened by project.recover, and the command that ran when it stopped, if any.
    bool isRecovered() const { return m_isRecovered; }
    const QString& interrupted() const { return m_interrupted; }

    std::vector<Other> others() const;

    // Commands run one after the other. They are only taken when the state is Ready. The reply
    // comes later, and never after the client has ended.
    // `controls` gives the preconditions, once all commands before it have been answered.
    using Controls = std::function<QJsonObject()>;
    // The number is for cancel().
    std::int64_t command(const QString& name, const QJsonObject& args, Reply reply,
                         Controls controls = {});
    // The same without changing the project: the reply says what the command would do.
    std::int64_t preview(const QString& name, const QJsonObject& args, Reply reply,
                         Controls controls = {});
    // Asks the host to stop it, and the reply says whether that came in time. One that still
    // waits here is dropped without a reply, and so is an undo() that is meant for it. Nothing
    // happens if it was answered already.
    void cancel(std::int64_t command);
    // seen() as it is now. Later only the replies to commands of this client take it further, and
    // not what others do.
    using Seen = std::shared_ptr<std::int64_t>;
    Seen seenNow();
    // Refused if the project has changes that were not seen when the person asked for it. Each is
    // meant for the step that was the last one for the person at that moment. It is dropped
    // without a reply if the host would take another one, as when that step was refused, and if it
    // waits directly behind something that is refused, see historyDropped(). That is not so for
    // questions, previews, and an undo or redo with nothing to take. Without `seen` they are asked
    // for now.
    void undo(Reply reply, Seen seen = {});
    void redo(Reply reply, Seen seen = {});
    // Whether something that this client asked for is still to be done, other than questions. A
    // copy for the clipboard counts, as it is for after this project too.
    bool isOccupied() const;
    // Asks the host to close, ahead of all commands. The args are those of project.close. If
    // it agrees the client ends. With `ifRevision` it refuses once the project has a newer one.
    // `agreed` gets the answer of a host that closes, if it is to be heard.
    void close(const QJsonObject& args, Reply refused, std::optional<std::int64_t> ifRevision = {},
               Reply agreed = {});

    // The host did not answer in time. It gets that much more.
    bool isSilent() const { return m_isSilent; }
    void waitLonger();
    // Whether stop() ends the host. If not, that goes on without this window. It is so on macOS
    // for a host that another program started (M3-01).
    bool canStop() const { return m_process || m_peer; }
    void stop();

signals:
    void stateChanged();
    // Some undo() or redo() will get no reply. It comes after that of the refused command.
    void historyDropped();
    void unoccupied();
    void viewChanged();
    // Somebody's undo, this window's too, led to this revision. It comes before that view.
    void undone(qint64 revision);
    void fileChanged(); // path, name or unsaved changes
    void othersChanged();
    // The host has another selection than before, since this revision.
    void selectionAnnounced(qint64 generation, qint64 revision);
    void silentChanged();
    // Of the project being opened or of the oldest command. Below zero if it is not known.
    void progress(double fraction, const QString& message);

private:
    struct Waiting {
        QString name;
        QJsonObject args;
        Reply reply;
        // For undo and redo: the revision that the person had seen.
        Seen seen;
        Controls controls;
        bool isPreview = false;
        std::int64_t number = 0;
    };
    // A step, or an undo or redo of one, since nothing waited.
    struct Asked {
        enum class Kind { Step, Undo, Redo };
        enum class Fate {
            Open,
            Done,
            Nothing, // it changed nothing, or had nothing to undo or redo
            Missing  // refused or dropped
        };
        std::int64_t number = 0;
        Kind kind = Kind::Step;
        Fate fate = Fate::Open;
        std::int64_t missingSince = 0; // the last command that was asked for before
    };
    enum class By { Person, Host };

    void connected();
    void load();
    void loaded();
    void subscribe();
    std::int64_t send(const QString& method, const QJsonObject& params, Reply reply);
    std::int64_t add(Waiting waiting);
    void sendNext();
    void note(std::int64_t command, Asked::Fate fate);
    bool dropBehind(const Waiting& refused); // undos and redos; whether there were any
    std::int64_t stepFor(const Asked& history, By by) const;
    bool isMeantForAnother(std::int64_t history) const;
    void finished(const Outcome& outcome);
    void readSocket();
    void take(const proto::Frame& frame);
    void takeNotification(const proto::Notification& notification);
    void takeView(proto::ViewReader::Step step);
    void see(std::int64_t revision);
    void ping();
    void answered(std::int64_t ping);
    void timeIsUp();
    void setSilent(bool isSilent);
    void lost();
    void finish(End end);

    proto::Registry m_registry;
    proto::ProjectPath m_start;
    proto::Mode m_mode;
    QString m_program;
    ClientTimes m_times;
    QJsonObject m_startArgs;

    State m_state = State::Finding; // never Closing, as that can be taken back
    bool m_isClosing = false;
    bool m_isClosed = false; // the host has agreed to it
    bool m_mayHaveMoved = false;
    QString m_movesTo;
    End m_end = End::Closed;
    doc::Error m_error;

    std::unique_ptr<proto::HostFinder> m_finder;
    std::unique_ptr<QProcess> m_process;
    std::unique_ptr<proto::ForeignProcess> m_peer;
    std::unique_ptr<QLocalSocket> m_socket;
    proto::FrameReader m_frames{proto::FrameReader::End::Client};
    QByteArray m_rest;
    std::int64_t m_lastId = 1; // that of hello
    std::map<std::int64_t, Reply> m_replies;

    std::deque<Waiting> m_waiting;
    std::optional<Waiting> m_running;
    std::int64_t m_runningId = 0;
    std::vector<Asked> m_asked; // newest last
    std::int64_t m_lastCommand = 0;

    proto::ViewReader m_reader;
    std::int64_t m_seen = 0;
    std::int64_t m_told = 0; // the newest revision that any message named
    std::vector<std::weak_ptr<std::int64_t>> m_seenThen; // of all that still wait

    QString m_path;
    QString m_shown;
    std::optional<std::int64_t> m_savedRevision;
    QJsonArray m_notes;
    QString m_readOnly;
    bool m_isRecovered = false;
    QString m_interrupted;

    std::map<std::int64_t, QString> m_clients;
    struct Activity {
        std::int64_t client;
        QString command;
        bool isPreview;
    };
    std::map<std::int64_t, Activity> m_activities;

    QTimer m_ping;
    QTimer m_patience;
    std::int64_t m_answered = 0; // the newest ping
    bool m_isSilent = false;
};

} // namespace hobel::shell
