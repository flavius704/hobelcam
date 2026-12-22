// SPDX-License-Identifier: EUPL-1.2
#include "shell/new_project_dialog.h"

#include "shell/number_text.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>

namespace hobel::shell {

NewProjectDialog::NewProjectDialog(doc::Size size, QWidget* parent)
    : QDialog(parent), m_width(new QLineEdit(numberText(size.width))),
      m_height(new QLineEdit(numberText(size.height))) {
    setWindowTitle(tr("New Project"));
    auto* form = new QFormLayout(this);
    auto* about = new QLabel(tr("The work area of your machine, in millimetres."));
    form->addRow(about);
    m_width->setObjectName(QStringLiteral("width"));
    m_height->setObjectName(QStringLiteral("height"));
    form->addRow(tr("&Width (X):"), m_width);
    form->addRow(tr("&Height (Y):"), m_height);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    m_create = buttons->button(QDialogButtonBox::Ok);
    m_create->setText(tr("Create"));
    form->addRow(buttons);

    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    const auto check = [this] {
        const auto fits = [](double side) { return side > 0.0 && side <= doc::kLargestDimension; };
        const doc::Size typed = workArea();
        m_create->setEnabled(fits(typed.width) && fits(typed.height));
    };
    connect(m_width, &QLineEdit::textChanged, this, check);
    connect(m_height, &QLineEdit::textChanged, this, check);
    check();
    m_width->selectAll();
}

doc::Size NewProjectDialog::workArea() const {
    return {readNumber(m_width->text()).value_or(0.0), readNumber(m_height->text()).value_or(0.0)};
}

} // namespace hobel::shell
