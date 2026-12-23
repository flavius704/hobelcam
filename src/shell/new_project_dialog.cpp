// SPDX-License-Identifier: EUPL-1.2
#include "shell/new_project_dialog.h"

#include "shell/number_text.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>

namespace hobel::shell {

SizeDialog::SizeDialog(const QString& title, const QString& about, const QString& accept,
                       doc::Size size, QWidget* parent)
    : QDialog(parent), m_width(new QLineEdit(numberText(size.width))),
      m_height(new QLineEdit(numberText(size.height))) {
    setWindowTitle(title);
    auto* form = new QFormLayout(this);
    auto* what = new QLabel(about);
    what->setTextFormat(Qt::PlainText);
    form->addRow(what);
    m_width->setObjectName(QStringLiteral("width"));
    m_height->setObjectName(QStringLiteral("height"));
    form->addRow(tr("&Width (X):"), m_width);
    form->addRow(tr("&Height (Y):"), m_height);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    m_accept = buttons->button(QDialogButtonBox::Ok);
    m_accept->setText(accept);
    form->addRow(buttons);

    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    const auto check = [this] {
        const auto fits = [](double side) { return side > 0.0 && side <= doc::kLargestDimension; };
        const doc::Size now = typed();
        m_accept->setEnabled(fits(now.width) && fits(now.height));
    };
    connect(m_width, &QLineEdit::textChanged, this, check);
    connect(m_height, &QLineEdit::textChanged, this, check);
    check();
    m_width->selectAll();
}

doc::Size SizeDialog::typed() const {
    return {readNumber(m_width->text()).value_or(0.0), readNumber(m_height->text()).value_or(0.0)};
}

NewProjectDialog::NewProjectDialog(doc::Size size, QWidget* parent)
    : SizeDialog(tr("New Project"), tr("The work area of your machine, in millimetres."),
                 tr("Create"), size, parent) {}

} // namespace hobel::shell
