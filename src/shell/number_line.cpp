// SPDX-License-Identifier: EUPL-1.2
#include "shell/number_line.h"

#include <QKeyEvent>
#include <QSignalBlocker>

namespace hobel::shell {

void NumberLine::showText(const QString& now) {
    if (now != text() || isUndoAvailable()) {
        const QSignalBlocker blocker(this);
        setText(now);
    }
    // The next key replaces it.
    if (hasFocus())
        selectAll();
}

bool NumberLine::event(QEvent* event) {
    // A field keeps Undo for itself even when it has nothing to take back.
    if (event->type() == QEvent::ShortcutOverride) {
        const auto* key = static_cast<const QKeyEvent*>(event);
        if ((key->matches(QKeySequence::Undo) && !isUndoAvailable()) ||
            (key->matches(QKeySequence::Redo) && !isRedoAvailable())) {
            event->ignore();
            return true;
        }
    }
    return QLineEdit::event(event);
}

} // namespace hobel::shell
