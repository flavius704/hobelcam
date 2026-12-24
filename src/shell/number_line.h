// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QLineEdit>

namespace hobel::shell {

// A field for a number. As long as nothing was typed in it, Undo and Redo are about the project.
class NumberLine : public QLineEdit {
    Q_OBJECT
public:
    using QLineEdit::QLineEdit;

    // Shows this instead of what was typed, which does not come back with Undo.
    void showText(const QString& now);

protected:
    bool event(QEvent* event) override;
};

} // namespace hobel::shell
