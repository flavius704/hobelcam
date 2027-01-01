// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/transform.h"
#include "shell/project_client.h"
#include "shell/sheet_index.h"

#include <QObject>

#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <vector>

namespace hobel::shell {

struct NodeEdit;

// Whether the command with this result did, or in a dry run would do, anything to the project.
// What is new is on a layer that changed.
bool changedAnything(const QJsonObject& result);

// What the window shows of a project: the view of the host, with the person's own edits on it
// that are not in that view yet, and the selection (docs/protocol.md, "GUI selection" and
// "Preconditions for edits"). So nothing a person does has to wait for the host. An edit that
// the host refuses disappears again.
class WorkingCopy : public QObject {
    Q_OBJECT
public:
    // The client must live longer.
    explicit WorkingCopy(ProjectClient& client, QObject* parent = nullptr);

    // Null before the first one.
    const proto::ViewPtr& view() const { return m_view; }
    const SelectionPtr& selection() const { return m_shown->ids; }

    // Around what a person does with the mouse or a key held down. The edits in it are about
    // the project as it was seen at its beginning. What others select meanwhile shows after it.
    void begin();
    void end();

    void select(const std::vector<doc::Id>& ids); // instead of what was
    void move(const std::vector<doc::Id>& ids, geom::Vec2 by);
    void remove(const std::vector<doc::Id>& ids);
    // Onto a layer of their sheet. `seen` is the revision in which the person chose the layer.
    void moveToLayer(const std::vector<doc::Id>& ids, const doc::Id& layer, std::int64_t seen);
    // `to` as arrange.reorder takes it. This one shows only once the host has done it.
    void reorder(const std::vector<doc::Id>& ids, const QString& to);
    // Any other command with the argument objects. It shows only once the host has done it too.
    // If `args` has objects already, `ids` are all that it needs unchanged. `failed` follows the
    // reason if it is refused, and `done` gets the whole result if not. With `tried` the host gets
    // a preview of it right before, which it refuses for the same reasons.
    using Done = std::function<void(const QJsonObject& result)>;
    void change(const std::vector<doc::Id>& ids, const QString& command, const QJsonObject& args,
                const QString& failed, Done done, ProjectClient::Reply tried = {});
    // The same for one that moves, turns or sizes them that way, which shows at once. It is about a
    // place that was chosen by the picture, so it is not done if one before it is refused.
    void pull(const std::vector<doc::Id>& ids, const QString& command, const QJsonObject& args,
              const geom::Transform& way, const QString& failed, Done done);
    // The same as change() for a command that finds its object itself, by a place. `ids` are those
    // that the person saw there and counts on, the most important first: of very many, not all are
    // guarded.
    // `lost` is called before refused() if it is not carried out, or by giveUp().
    void changeAt(const std::vector<doc::Id>& ids, const QString& command, const QJsonObject& args,
                  const QString& failed, std::function<void()> lost = {});
    // For commands about parts of objects, which they find by their numbers. At most 1024, each
    // about another object. They are one step to undo, and if one is refused none is done. Those
    // with a shape show at once.
    void reshape(const std::vector<NodeEdit>& edits, const QString& failed);
    // Any command that has no part in what is shown before the host has done it, such as one that
    // draws. What the person changes goes through this class, as only then isBehind() is right.
    void run(const QString& command, const QJsonObject& args, ProjectClient::Reply reply,
             ProjectClient::Controls controls = {});
    // For one that had to go another way, once it is done: the revision that it made.
    void wasRun(std::int64_t revision);
    void undo(ProjectClient::Reply reply, ProjectClient::Seen seen);
    void redo(ProjectClient::Reply reply, ProjectClient::Seen seen);
    // When no answer comes any more. Whether there was an edit that has none, so that nobody knows
    // whether the host still did it. What was left out by then may count or not.
    bool giveUp(bool withLeftOut);
    void leaveOutUnanswered(); // the person does not want to wait for what has no answer now
    // Whether something that the person did is on its way that view() does not show yet.
    bool isBehind() const;
    // Whether view() shows something of theirs that the view of the host does not have yet. What
    // is changed that way is there anew once the host has done it, at the same place.
    bool isAhead() const;
    // The revision that the person can have seen.
    std::int64_t seen() const { return m_asSeen.value_or(m_began.value_or(m_client.seen())); }
    // Runs `act`, whose edits are about the project as it was seen in this revision.
    void asSeen(std::int64_t revision, const std::function<void()>& act);

signals:
    void changed(); // the view or the selection
    // An edit was not carried out. The sentence says why. This and the next one come before
    // changed(), so that whoever waits for that knows what became of it.
    void refused(const QString& message);
    // The same for run(), undo() and redo(). What the host said goes to their reply, after this.
    // Not sent if there was nothing to undo or redo, as nothing is in doubt then.
    void stepRefused();

private:
    struct Edit {
        std::vector<doc::Id> ids;
        QString failed; // for when it is refused
        // What is shown of it before the host's view has it.
        std::optional<geom::Transform> way;
        bool isRemoval = false;
        doc::Id layer = {}; // where they go, if not empty
        bool isAtPlace = false; // so the command does not take the ids
        bool isAboutPlace = false;     // it takes them, and a place that was chosen by the picture
        std::vector<proto::DrawablePtr> shapes = {}; // what becomes of each of them
        Done done = {};
        std::function<void()> lost = {};
        ProjectClient::Reply tried = {};
        // The one it made, once the host has said so.
        std::optional<std::int64_t> revision = {};
        std::int64_t number = 0; // of the command
        bool isLeftOut = false;  // see leaveOutUnanswered()
    };
    struct Selected {
        SelectionPtr ids;
        // Under which the host knows exactly these. None before it has said so.
        std::optional<std::int64_t> generation;
    };

    // What is left of a selection of which the host no longer has some.
    struct Left {
        std::shared_ptr<Selected> of;
        SelectionPtr ids;
        std::int64_t generation = 0;
        std::int64_t revision = 0; // without the others
    };

    static bool isShown(const Edit& edit); // before the host's view has it
    // One that is still on its way. Nobody else holds it once the client has dropped it.
    using Step = std::shared_ptr<bool>;
    ProjectClient::Reply step(ProjectClient::Reply reply);
    void takeView();
    void send(const QString& command, QJsonObject args, Edit edit, std::int64_t seen);
    QString nameOf(const doc::Id& id) const; // as a person knows it
    QString reasonOf(const proto::RpcError& error) const;
    void edited(std::list<Edit>::iterator edit, const ProjectClient::Outcome& outcome);
    void dropAfter(std::list<Edit>::iterator refused);
    void build(); // m_view

    void announced(qint64 generation, qint64 revision);
    void sendSelection(SelectionPtr ids); // without saying that it changed
    void wasSelected(const std::shared_ptr<Selected>& selected,
                     const ProjectClient::Outcome& outcome);
    void readSelection();
    void readPage();
    void showSelection();
    void showLeft();

    ProjectClient& m_client;
    proto::ViewPtr m_view;
    std::list<Edit> m_edits; // oldest first
    std::vector<std::weak_ptr<bool>> m_steps;
    std::int64_t m_stepped = 0; // the newest revision that one of them made
    // The revision seen when the gesture began. None outside of one.
    std::optional<std::int64_t> m_began;
    std::optional<std::int64_t> m_asSeen;

    std::shared_ptr<Selected> m_shown;
    std::optional<Left> m_left;
    int m_selecting = 0;            // selections by the person that the host has not confirmed
    std::int64_t m_known = 0;       // the generation that was read last
    std::int64_t m_announced = 0;   // the newest one
    std::int64_t m_announcedAt = 0; // its revision
    // The selection by someone else that is being read, and then waits to be shown.
    struct Reading {
        IdSet ids;
        std::optional<std::int64_t> generation;
        bool isComplete = false;
    };
    std::shared_ptr<Reading> m_reading;
};

} // namespace hobel::shell
