// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"

#include <QDialog>

class QLineEdit;
class QPushButton;

namespace hobel::shell {

// Asks for a width and a height.
class SizeDialog : public QDialog {
    Q_OBJECT
public:
    // `accept` is the word on the button.
    SizeDialog(const QString& title, const QString& about, const QString& accept, doc::Size size,
               QWidget* parent = nullptr);

    // What was typed. Zero for what is no number, but then the dialog cannot be accepted.
    doc::Size typed() const;

private:
    QLineEdit* m_width;
    QLineEdit* m_height;
    QPushButton* m_accept;
};

// Asks for the work area of the machine.
class NewProjectDialog : public SizeDialog {
    Q_OBJECT
public:
    explicit NewProjectDialog(doc::Size size, QWidget* parent = nullptr);

    doc::Size workArea() const { return typed(); }
};

} // namespace hobel::shell
