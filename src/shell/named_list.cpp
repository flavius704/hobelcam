// SPDX-License-Identifier: EUPL-1.2
#include "shell/named_list.h"

#include <QDropEvent>
#include <QHash>
#include <QHeaderView>
#include <QKeyEvent>
#include <QStyledItemDelegate>

#include <algorithm>

namespace hobel::shell {
namespace {

constexpr int kId = Qt::UserRole;

} // namespace

// Edits only the names, and knows when.
class NameDelegate : public QStyledItemDelegate {
public:
    explicit NameDelegate(NamedList* list) : QStyledItemDelegate(list), m_list(list) {}

    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem& option,
                          const QModelIndex& index) const override {
        if (index.column() != 0)
            return nullptr;
        m_list->m_edited = m_list->itemFromIndex(index);
        m_list->m_editedSince = m_list->m_revision;
        return QStyledItemDelegate::createEditor(parent, option, index);
    }

    void destroyEditor(QWidget* editor, const QModelIndex& index) const override {
        m_list->m_edited = nullptr;
        QStyledItemDelegate::destroyEditor(editor, index);
        // The list may be in the middle of removing the row.
        QMetaObject::invokeMethod(m_list, &NamedList::editingEnded, Qt::QueuedConnection);
    }

private:
    NamedList* m_list;
};

NamedList::NamedList(const QStringList& headings, QWidget* parent) : QTreeWidget(parent) {
    setColumnCount(static_cast<int>(headings.size()));
    setHeaderLabels(headings);
    setRootIsDecorated(false);
    setUniformRowHeights(true);
    setAllColumnsShowFocus(true);
    header()->setStretchLastSection(false);
    header()->setSectionsMovable(false);
    header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    header()->setSectionResizeMode(0, QHeaderView::Stretch);
    setDragDropMode(QAbstractItemView::InternalMove);
    setContextMenuPolicy(Qt::ActionsContextMenu);
    setItemDelegate(new NameDelegate(this));
}

doc::Id NamedList::idOf(const QTreeWidgetItem* item) {
    return item ? item->data(0, kId).toString() : doc::Id();
}

doc::Id NamedList::currentId() const {
    return idOf(currentItem());
}

void NamedList::setCurrentId(const doc::Id& id) {
    for (int row = 0; row < topLevelItemCount(); ++row)
        if (idOf(topLevelItem(row)) == id)
            return setCurrentItem(topLevelItem(row));
}

void NamedList::editCurrentName() {
    if (QTreeWidgetItem* item = currentItem())
        editItem(item, 0);
}

void NamedList::setName(QTreeWidgetItem* item, const QString& name) {
    if (item != m_edited)
        item->setText(0, name);
}

std::vector<QTreeWidgetItem*> NamedList::setRows(const std::vector<doc::Id>& ids) {
    QHash<doc::Id, QTreeWidgetItem*> old;
    std::vector<QTreeWidgetItem*> rows;
    for (int row = 0; row < topLevelItemCount(); ++row) {
        rows.push_back(topLevelItem(row));
        old.insert(idOf(rows.back()), rows.back());
    }
    if (std::ranges::equal(rows, ids, {}, &NamedList::idOf))
        return rows;

    // This one stays where it is and the others go around it. A row that is taken out loses
    // the cursor and what is being typed.
    const doc::Id kept = m_edited ? idOf(m_edited) : currentId();
    const bool isKept = std::ranges::find(ids, kept) != ids.end();
    for (int row = topLevelItemCount() - 1; row >= 0; --row)
        if (!isKept || idOf(topLevelItem(row)) != kept)
            takeTopLevelItem(row);
    if (!isKept)
        m_edited = nullptr;
    rows.clear();
    for (const doc::Id& id : ids) {
        QTreeWidgetItem* item = old.take(id);
        if (!item) {
            item = new QTreeWidgetItem;
            item->setData(0, kId, id);
            // Between the others is a place, on one is none.
            item->setFlags((item->flags() | Qt::ItemIsEditable) & ~Qt::ItemIsDropEnabled);
        }
        if (!isKept || id != kept)
            insertTopLevelItem(static_cast<int>(rows.size()), item);
        rows.push_back(item);
    }
    qDeleteAll(old);
    return rows;
}

bool NamedList::event(QEvent* event) {
    // Here these keys are about the list, not about the drawing as in the menu.
    if (event->type() == QEvent::ShortcutOverride) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (key->matches(QKeySequence::Delete) ||
            (key->key() == Qt::Key_F2 && key->modifiers() == Qt::NoModifier)) {
            event->accept();
            return true;
        }
    }
    return QTreeWidget::event(event);
}

void NamedList::finishNaming() {
    if (!m_edited)
        return;
    if (QWidget* editor = indexWidget(indexFromItem(m_edited))) {
        commitData(editor);
        closeEditor(editor, QAbstractItemDelegate::NoHint);
    }
}

void NamedList::keyPressEvent(QKeyEvent* event) {
    const int row = indexOfTopLevelItem(currentItem());
    if (state() == EditingState) {
        // Return and others come here too after the name's editor has seen them.
        QTreeWidget::keyPressEvent(event);
    } else if (event->matches(QKeySequence::Delete)) {
        emit removeAsked();
    } else if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        emit chosen();
    } else if (event->key() == Qt::Key_F2 && event->modifiers() == Qt::NoModifier) {
        // As the menu says. Qt has another key for it on macOS.
        editCurrentName();
    } else if (event->modifiers() & Qt::AltModifier && event->key() == Qt::Key_Up) {
        if (row >= 0)
            emit stepAsked(row, -1);
    } else if (event->modifiers() & Qt::AltModifier && event->key() == Qt::Key_Down) {
        if (row >= 0)
            emit stepAsked(row, 1);
    } else {
        QTreeWidget::keyPressEvent(event);
    }
}

void NamedList::dropEvent(QDropEvent* event) {
    // Whatever Qt would do to the rows itself, the host decides.
    event->setDropAction(Qt::IgnoreAction);
    event->accept();
    setState(NoState);
    viewport()->update();
    const int from = indexOfTopLevelItem(currentItem());
    if (from < 0 || (event->source() && event->source() != this))
        return;
    const QPoint point = event->position().toPoint();
    const QModelIndex under = indexAt(point);
    int gap = topLevelItemCount();
    if (under.isValid())
        gap = under.row() + (point.y() > visualRect(under).center().y() ? 1 : 0);
    const int to = gap > from ? gap - 1 : gap;
    if (to != from)
        emit moveAsked(from, to);
}

} // namespace hobel::shell
