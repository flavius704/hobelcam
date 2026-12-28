// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"

#include <QStringList>
#include <QTreeWidget>

#include <cstdint>
#include <optional>
#include <vector>

namespace hobel::shell {

// A list of things with ids. The first column has the name, which can be edited in place. The
// rows can be put in another order with the mouse or with Alt and the arrow keys. That is only
// asked for: the list changes when the caller sets the rows again.
class NamedList : public QTreeWidget {
    Q_OBJECT
public:
    explicit NamedList(const QStringList& headings, QWidget* parent = nullptr);

    // Makes these the rows and returns them. Rows of ids that stay are kept, so the cursor,
    // and what is being typed, stay too.
    std::vector<QTreeWidgetItem*> setRows(const std::vector<doc::Id>& ids);
    // Leaves the name alone while it is being edited.
    void setName(QTreeWidgetItem* item, const QString& name);

    doc::Id currentId() const; // empty if none
    static doc::Id idOf(const QTreeWidgetItem* item);
    void setCurrentId(const doc::Id& id); // nothing if it is not there
    void editCurrentName();
    bool isNaming() const { return m_edited != nullptr; }
    // Takes the name as it is written by now, as a click elsewhere does.
    void finishNaming();
    // The number given to noteRevision() last when the editing of the name began.
    std::int64_t editedSince() const { return m_editedSince; }
    void noteRevision(std::int64_t revision) { m_revision = revision; }

signals:
    void moveAsked(int from, int to); // rows, `to` as it is after the move
    void stepAsked(int from, int by); // the same for one up or down, and maybe past an end
    void removeAsked();               // the delete key
    void chosen();                    // the return key
    // The name was typed, or left as it was. The caller sets the name again.
    void editingEnded();

protected:
    bool event(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    friend class NameDelegate;

    const QTreeWidgetItem* m_edited = nullptr;
    std::int64_t m_revision = 0;
    std::int64_t m_editedSince = 0;
};

} // namespace hobel::shell
