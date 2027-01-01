// SPDX-License-Identifier: EUPL-1.2
#include "shell/working_copy.h"

#include "geom/transform.h"
#include "shell/node_editor.h"
#include "shell/text_refusal.h"

#include <QHash>
#include <QJsonArray>

#include <algorithm>
#include <utility>

namespace hobel::shell {
namespace {

// The protocol lets an edit name this many objects. More are named by the selection.
constexpr std::size_t kMostNamed = 1024;
constexpr qsizetype kMostSaid = 3;

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

QJsonArray json(const auto& ids) {
    QJsonArray array;
    for (const doc::Id& id : ids)
        array.append(id);
    return array;
}

const proto::RpcError* refusal(const ProjectClient::Outcome& outcome) {
    return std::get_if<proto::RpcError>(&outcome);
}

QJsonObject valueOf(const ProjectClient::Outcome& outcome) {
    return std::get<QJsonObject>(outcome).value(text("value")).toObject();
}

} // namespace

bool changedAnything(const QJsonObject& result) {
    return !result.value(text("changed")).toArray().isEmpty() ||
           !result.value(text("deleted")).toArray().isEmpty();
}

WorkingCopy::WorkingCopy(ProjectClient& client, QObject* parent)
    : QObject(parent), m_client(client),
      m_shown(std::make_shared<Selected>(std::make_shared<IdSet>(), 0)) {
    connect(&client, &ProjectClient::viewChanged, this, &WorkingCopy::takeView);
    connect(&client, &ProjectClient::selectionAnnounced, this, &WorkingCopy::announced);
    // Somebody may be waiting for the picture to catch up with it.
    connect(&client, &ProjectClient::historyDropped, this, [this] {
        emit stepRefused();
        if (!isBehind())
            emit changed();
    });
}

void WorkingCopy::begin() {
    m_began = m_client.seen();
}

void WorkingCopy::end() {
    m_began.reset();
    showSelection();
}

void WorkingCopy::asSeen(std::int64_t revision, const std::function<void()>& act) {
    const std::optional<std::int64_t> before = std::exchange(m_asSeen, revision);
    act();
    m_asSeen = before;
}

// ---- Edits

void WorkingCopy::takeView() {
    const std::int64_t revision = m_client.view()->revision;
    std::erase_if(m_edits,
                  [&](const Edit& edit) { return edit.revision && *edit.revision <= revision; });
    build();
    emit changed();
    showLeft();
    showSelection();
}

void WorkingCopy::build() {
    m_view = m_client.view();
    if (m_edits.empty() || !m_view)
        return;
    struct Change {
        geom::Transform way;
        proto::DrawablePtr shape = {}; // before it goes that way
        bool isRemoved = false;
        doc::Id layer;
    };
    QHash<doc::Id, Change> changes;
    for (const Edit& edit : m_edits) {
        if (!isShown(edit))
            continue;
        for (std::size_t i = 0; i < edit.ids.size(); ++i) {
            Change& change = changes[edit.ids[i]];
            if (edit.way)
                change.way = geom::compose(*edit.way, change.way);
            else if (edit.isRemoval)
                change.isRemoved = true;
            else if (!edit.shapes.empty()) // it has what came before
                change = {{}, edit.shapes[i], edit.shapes[i]->contours.empty(), change.layer};
            else
                change.layer = edit.layer;
        }
    }
    if (changes.isEmpty())
        return;
    auto view = std::make_shared<proto::View>(*m_view);
    for (proto::ViewSheet& sheet : view->sheets) {
        QHash<doc::Id, std::vector<proto::DrawablePtr>> arriving;
        for (const proto::ViewLayer& layer : sheet.layers)
            arriving.insert(layer.id, {});
        for (proto::ViewLayer& layer : sheet.layers) {
            std::erase_if(layer.drawables, [&](proto::DrawablePtr& drawable) {
                const auto change = changes.constFind(drawable->id);
                if (change == changes.constEnd())
                    return false;
                if (change->isRemoved)
                    return true;
                if (change->shape)
                    drawable = change->shape;
                // If the layer is gone they stay where they are, until the host refuses.
                const auto target = arriving.find(change->layer);
                const bool leaves = change->layer != layer.id && target != arriving.end();
                if (change->way == geom::Transform{}) {
                    if (leaves)
                        target->push_back(std::move(drawable));
                    return leaves;
                }
                auto moved = std::make_shared<proto::Drawable>();
                moved->id = drawable->id;
                moved->contours.reserve(drawable->contours.size());
                for (const geom::Contour& contour : drawable->contours)
                    moved->contours.push_back(contour.transformed(change->way));
                if (leaves)
                    target->push_back(std::move(moved));
                else
                    drawable = std::move(moved);
                return leaves;
            });
        }
        // On top, in the order of the document, as the host does it.
        for (proto::ViewLayer& layer : sheet.layers) {
            const std::vector<proto::DrawablePtr>& more = arriving[layer.id];
            layer.drawables.insert(layer.drawables.end(), more.begin(), more.end());
        }
    }
    m_view = std::move(view);
}

void WorkingCopy::move(const std::vector<doc::Id>& ids, geom::Vec2 by) {
    send(text("transform.move"), {{text("by"), QJsonArray{by.x, by.y}}},
         {ids, tr("Nothing was moved."), geom::Transform::translation(by)}, seen());
}

void WorkingCopy::pull(const std::vector<doc::Id>& ids, const QString& command,
                       const QJsonObject& args, const geom::Transform& way, const QString& failed,
                       Done done) {
    Edit edit{ids, failed, way};
    edit.isAboutPlace = true;
    edit.done = std::move(done);
    send(command, args, std::move(edit), seen());
}

void WorkingCopy::remove(const std::vector<doc::Id>& ids) {
    send(text("arrange.delete"), {}, {ids, tr("Nothing was deleted."), {}, true}, seen());
}

void WorkingCopy::moveToLayer(const std::vector<doc::Id>& ids, const doc::Id& layer,
                              std::int64_t seen) {
    send(text("layer.move-objects"), {{text("to"), layer}},
         {ids, tr("Nothing was moved."), {}, false, layer}, seen);
}

void WorkingCopy::reorder(const std::vector<doc::Id>& ids, const QString& to) {
    send(text("arrange.reorder"), {{text("to"), to}}, {ids, tr("The order was not changed."), {}},
         seen());
}

void WorkingCopy::change(const std::vector<doc::Id>& ids, const QString& command,
                         const QJsonObject& args, const QString& failed, Done done,
                         ProjectClient::Reply tried) {
    Edit edit{ids, failed, {}};
    edit.done = std::move(done);
    edit.tried = std::move(tried);
    send(command, args, std::move(edit), seen());
}

void WorkingCopy::changeAt(const std::vector<doc::Id>& ids, const QString& command,
                           const QJsonObject& args, const QString& failed,
                           std::function<void()> lost) {
    Edit edit{ids, failed, {}};
    edit.lost = std::move(lost);
    if (edit.ids.size() > kMostNamed)
        edit.ids.resize(kMostNamed);
    edit.isAtPlace = true;
    send(command, args, std::move(edit), seen());
}

void WorkingCopy::reshape(const std::vector<NodeEdit>& edits, const QString& failed) {
    if (edits.empty())
        return;
    Edit edit{{}, failed, {}};
    edit.isAtPlace = true;
    QJsonArray steps;
    for (const NodeEdit& each : edits) {
        edit.ids.push_back(each.object);
        if (each.shape)
            edit.shapes.push_back(each.shape);
        steps.append(QJsonObject{{text("name"), each.command}, {text("args"), each.args}});
    }
    // Only if all of them can be shown.
    if (edit.shapes.size() < edit.ids.size())
        edit.shapes.clear();
    if (edits.size() == 1)
        send(edits.front().command, edits.front().args, std::move(edit), seen());
    else
        send(text("project.batch"), {{text("steps"), steps}}, std::move(edit), seen());
}

void WorkingCopy::run(const QString& command, const QJsonObject& args, ProjectClient::Reply reply,
                      ProjectClient::Controls controls) {
    m_client.command(command, args, step(std::move(reply)), std::move(controls));
}

void WorkingCopy::wasRun(std::int64_t revision) {
    m_stepped = std::max(m_stepped, revision);
}

void WorkingCopy::undo(ProjectClient::Reply reply, ProjectClient::Seen seen) {
    m_client.undo(step(std::move(reply)), std::move(seen));
}

void WorkingCopy::redo(ProjectClient::Reply reply, ProjectClient::Seen seen) {
    m_client.redo(step(std::move(reply)), std::move(seen));
}

ProjectClient::Reply WorkingCopy::step(ProjectClient::Reply reply) {
    const Step isWaiting = std::make_shared<bool>(true);
    std::erase_if(m_steps, [](const auto& each) { return each.expired(); });
    m_steps.push_back(isWaiting);
    return [this, isWaiting, reply = std::move(reply)](const ProjectClient::Outcome& outcome) {
        *isWaiting = false;
        const proto::RpcError* error = refusal(outcome);
        if (!error)
            wasRun(std::get<QJsonObject>(outcome).value(text("revision")).toInteger());
        else if (error->code() != u"no_history") // Then all is as whoever goes on thinks it is.
            emit stepRefused();
        reply(outcome);
        // The view with it comes later than the reply, and says so itself.
        if (!isBehind())
            emit changed();
    };
}

void WorkingCopy::leaveOutUnanswered() {
    for (Edit& edit : m_edits)
        edit.isLeftOut = !edit.revision;
}

bool WorkingCopy::giveUp(bool withLeftOut) {
    bool isAny = false;
    for (Edit& edit : m_edits) {
        if (edit.revision || (edit.isLeftOut && !withLeftOut))
            continue;
        isAny = true;
        if (const auto lost = std::exchange(edit.lost, {}))
            lost();
    }
    return isAny;
}

bool WorkingCopy::isBehind() const {
    const auto isWaiting = [](const std::weak_ptr<bool>& each) {
        const Step step = each.lock();
        return step && *step;
    };
    return std::ranges::any_of(m_edits, [](const Edit& edit) { return !isShown(edit); }) ||
           std::ranges::any_of(m_steps, isWaiting) ||
           (m_client.view() && m_client.view()->revision < m_stepped);
}

bool WorkingCopy::isAhead() const {
    return std::ranges::any_of(m_edits, &WorkingCopy::isShown);
}

bool WorkingCopy::isShown(const Edit& edit) {
    return edit.way || edit.isRemoval || !edit.shapes.empty() || !edit.layer.isEmpty();
}

void WorkingCopy::send(const QString& command, QJsonObject args, Edit edit, std::int64_t seen) {
    if (edit.ids.empty() || m_client.state() != ProjectClient::State::Ready)
        return;
    QJsonObject controls{{text("unchanged_since"), qint64(seen)}};
    ProjectClient::Controls later;
    SelectionPtr chosen; // by the person, if others have to be selected for it
    // Some of them have another part in it than the others, and all are guarded alike.
    const bool isShared = edit.isAtPlace || args.contains(text("objects"));
    // The layer they go to counts too: it may have become another one meanwhile.
    QJsonArray unchanged;
    if (!edit.layer.isEmpty())
        unchanged.append(edit.layer);
    if (edit.ids.size() + static_cast<std::size_t>(unchanged.size()) <= kMostNamed) {
        if (!isShared)
            args.insert(text("objects"), QStringList(edit.ids.begin(), edit.ids.end()).join(u' '));
        for (const doc::Id& id : edit.ids)
            unchanged.append(id);
        controls.insert(text("unchanged_ids"), unchanged);
        later = [controls] { return controls; };
    } else {
        // Some of what is selected may be on another sheet, or locked.
        // Or something else was selected while this waited.
        if (auto ids = std::make_shared<const IdSet>(edit.ids.begin(), edit.ids.end());
            *ids != *m_shown->ids) {
            chosen = m_shown->ids;
            sendSelection(std::move(ids));
        }
        if (!isShared)
            args.insert(text("objects"), text("selected"));
        if (!unchanged.isEmpty())
            controls.insert(text("unchanged_ids"), unchanged);
        // The host has answered to the selection before it gets this. If it knows another one
        // or none, the generation is not the current one, and it refuses.
        later = [controls, selected = m_shown]() mutable {
            controls.insert(text("unchanged_selection"), qint64(selected->generation.value_or(0)));
            return controls;
        };
    }
    if (ProjectClient::Reply tried = std::exchange(edit.tried, {}))
        m_client.preview(command, args, std::move(tried), later);
    m_edits.push_back(std::move(edit));
    const auto added = std::prev(m_edits.end());
    added->number = m_client.command(
        command, args, [this, added](const auto& outcome) { edited(added, outcome); },
        std::move(later));
    // Nobody saw that there was another one for a moment.
    if (chosen)
        sendSelection(std::move(chosen));
    build();
    emit changed();
}

void WorkingCopy::edited(std::list<Edit>::iterator edit, const ProjectClient::Outcome& outcome) {
    const proto::RpcError* error = refusal(outcome);
    if (const Done done = std::exchange(edit->done, {}); done && !error)
        done(std::get<QJsonObject>(outcome));
    if (!error) {
        // The view with it comes later than the reply. Not every reply says that something has
        // changed: moving a sheet lists nothing.
        edit->revision = std::get<QJsonObject>(outcome).value(text("revision")).toInteger();
        if (m_client.view()->revision < *edit->revision)
            return;
    }
    if (error && isShown(*edit))
        dropAfter(edit);
    const QString nothing = edit->failed;
    if (error && edit->lost)
        edit->lost();
    m_edits.erase(edit);
    build();
    if (error)
        emit refused(reasonOf(*error) + u' ' + nothing);
    emit changed();
}

// What was done at a place of the same object after this was meant for a picture that never came
// to be. The host cannot know that. It has not got any of them yet, as each waits for the answer
// to the one before.
void WorkingCopy::dropAfter(std::list<Edit>::iterator refused) {
    IdSet wrong(refused->ids.begin(), refused->ids.end());
    for (auto edit = std::next(refused); edit != m_edits.end();) {
        const bool isWrong =
            (edit->isAtPlace || edit->isAboutPlace) &&
            std::ranges::any_of(edit->ids, [&](const doc::Id& id) { return wrong.contains(id); });
        if (isWrong) {
            m_client.cancel(edit->number);
            if (edit->lost)
                edit->lost();
            // Neither will this one have happened, and it can be about more objects.
            wrong.unite(IdSet(edit->ids.begin(), edit->ids.end()));
        }
        edit = isWrong ? m_edits.erase(edit) : std::next(edit);
    }
}

QString WorkingCopy::reasonOf(const proto::RpcError& error) const {
    if (error.code() != u"items_changed")
        return refusalText(error.code(), error.message, error.data);
    QStringList ids;
    for (const QJsonValue& id : error.data.value(text("ids")).toArray())
        if (ids.size() < kMostSaid)
            ids << nameOf(id.toString());
    const qint64 more = error.data.value(text("total")).toInteger() - ids.size();
    if (more > 0)
        ids << tr("%n more", nullptr, static_cast<int>(more));
    return ids.isEmpty()
               ? tr("Another program changed the selection meanwhile.")
               : tr("Another program changed this meanwhile: %1.").arg(ids.join(text(", ")));
}

QString WorkingCopy::nameOf(const doc::Id& id) const {
    for (const proto::ViewSheet& sheet : m_client.view()->sheets)
        for (const proto::ViewLayer& layer : sheet.layers)
            if (layer.id == id)
                return tr("the layer %1").arg(layer.name);
    return id;
}

// ---- The selection

void WorkingCopy::select(const std::vector<doc::Id>& ids) {
    if (m_client.state() != ProjectClient::State::Ready)
        return;
    sendSelection(std::make_shared<const IdSet>(ids.begin(), ids.end()));
    emit changed();
}

void WorkingCopy::sendSelection(SelectionPtr ids) {
    // What someone else selected before is of no more interest.
    m_reading.reset();
    m_shown = std::make_shared<Selected>(std::move(ids), std::nullopt);
    ++m_selecting;
    m_client.command(
        text("selection.set"), {{text("ids"), json(*m_shown->ids)}},
        [this, selected = m_shown](const auto& outcome) { wasSelected(selected, outcome); });
}

void WorkingCopy::wasSelected(const std::shared_ptr<Selected>& selected,
                              const ProjectClient::Outcome& outcome) {
    --m_selecting;
    if (refusal(outcome)) {
        // Whatever the reason, the host has another one.
        m_known = -1;
        readSelection();
        return;
    }
    const QJsonObject value = valueOf(outcome);
    const std::int64_t generation = value.value(text("generation")).toInteger();
    m_known = std::max(m_known, generation);
    const QJsonObject ignored = value.value(text("ignored")).toObject();
    if (ignored.value(text("total")).toInteger() == 0) {
        selected->generation = generation;
    } else if (selected == m_shown) {
        // Some are gone. The edits that count on them keep a selection that the host refuses.
        IdSet left = *selected->ids;
        const QJsonArray gone = ignored.value(text("ids")).toArray();
        for (const QJsonValue& id : gone)
            left.remove(id.toString());
        const std::int64_t revision =
            std::get<QJsonObject>(outcome).value(text("revision")).toInteger();
        m_left = Left{selected, std::make_shared<IdSet>(std::move(left)), generation, revision};
        m_announcedAt = std::max(m_announcedAt, revision);
        if (gone.size() < ignored.value(text("total")).toInteger())
            m_known = -1;
        showLeft();
    }
    readSelection();
}

void WorkingCopy::showLeft() {
    if (!m_left || (m_client.view() && m_client.view()->revision < m_left->revision))
        return;
    // Only with the picture that shows why, as that can lead to something else to select.
    const Left left = *std::exchange(m_left, std::nullopt);
    if (left.of != m_shown)
        return;
    m_shown = std::make_shared<Selected>(left.ids, left.generation);
    emit changed();
}

void WorkingCopy::announced(qint64 generation, qint64 revision) {
    m_announced = generation;
    m_announcedAt = revision;
    readSelection();
}

void WorkingCopy::readSelection() {
    // The person's own comes last, so it counts.
    if (m_selecting > 0 || m_announced <= m_known)
        return;
    if (m_reading && !m_reading->isComplete)
        return; // its next page is refused, and then it starts again
    m_reading = std::make_shared<Reading>();
    readPage();
}

void WorkingCopy::readPage() {
    QJsonObject args{{text("offset"), qint64(m_reading->ids.size())}};
    if (m_reading->generation)
        args.insert(text("generation"), qint64(*m_reading->generation));
    m_client.command(text("selection.get"), args, [this, reading = m_reading](const auto& outcome) {
        if (reading != m_reading)
            return;
        if (refusal(outcome)) {
            m_reading.reset();
            if (refusal(outcome)->code() == u"selection_changed")
                readSelection();
            return;
        }
        const QJsonObject value = valueOf(outcome);
        const qsizetype before = reading->ids.size();
        for (const QJsonValue& id : value.value(text("ids")).toArray())
            reading->ids.insert(id.toString());
        reading->generation = value.value(text("generation")).toInteger();
        if (reading->ids.size() < value.value(text("total")).toInteger() &&
            reading->ids.size() > before)
            return readPage();
        reading->isComplete = true;
        m_known = *reading->generation;
        readSelection(); // if there is a newer one by now
        showSelection();
    });
}

void WorkingCopy::showSelection() {
    // Not under the hands of the person, and not before the objects are there.
    if (m_began || !m_reading || !m_reading->isComplete || !m_client.view() ||
        m_client.view()->revision < m_announcedAt)
        return;
    const std::shared_ptr<Reading> read = std::exchange(m_reading, nullptr);
    // The same ones stay the same, so that the picture does.
    if (read->ids == *m_shown->ids) {
        m_shown = std::make_shared<Selected>(m_shown->ids, read->generation);
        return;
    }
    m_shown =
        std::make_shared<Selected>(std::make_shared<IdSet>(std::move(read->ids)), read->generation);
    emit changed();
}

} // namespace hobel::shell
