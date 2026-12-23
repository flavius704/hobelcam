// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"

#include <QDialog>

class QLineEdit;
class QPushButton;

namespace hobel::shell {

// Asks for the work area of the machine.
class NewProjectDialog : public QDialog {
    Q_OBJECT
public:
    explicit NewProjectDialog(doc::Size size, QWidget* parent = nullptr);

    // What was typed. Zero for what is no number, but then the dialog cannot be accepted.
    doc::Size workArea() const;

private:
    QLineEdit* m_width;
    QLineEdit* m_height;
    QPushButton* m_create;
};

} // namespace hobel::shell
