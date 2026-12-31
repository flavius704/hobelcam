// SPDX-License-Identifier: EUPL-1.2
#include "shell/import_dialog.h"

#include "geom/compare.h"
#include "geom/tolerance.h"
#include "shell/number_text.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace hobel::shell {
namespace {

QString text(const char* latin1) {
    return QString::fromLatin1(latin1);
}

struct Unit {
    const char* name; // as the command takes it
    const char* title;
    double millimetres;
};
constexpr Unit kUnits[] = {
    {"mm", QT_TRANSLATE_NOOP("hobel::shell::ImportDialog", "Millimetres"), 1.0},
    {"cm", QT_TRANSLATE_NOOP("hobel::shell::ImportDialog", "Centimetres"), 10.0},
    {"m", QT_TRANSLATE_NOOP("hobel::shell::ImportDialog", "Metres"), 1000.0},
    {"inch", QT_TRANSLATE_NOOP("hobel::shell::ImportDialog", "Inches"), 25.4},
    {"foot", QT_TRANSLATE_NOOP("hobel::shell::ImportDialog", "Feet"), 304.8},
    {"point", QT_TRANSLATE_NOOP("hobel::shell::ImportDialog", "Points (1/72 inch)"), 25.4 / 72},
    {"pixel", QT_TRANSLATE_NOOP("hobel::shell::ImportDialog", "Pixels (1/96 inch)"), 25.4 / 96},
};

const char* const kAsInFile = "file";
const char* const kCorner = "corner";
const char* const kCentre = "centre";

// To a hundredth of a millimetre. More says nothing about the size of a drawing.
QString millimetres(double value) {
    return numberText(std::round(value * 100.0) / 100.0 + 0.0);
}

QString sizeText(double width, double height) {
    return millimetres(width) + text(" \xd7 ") + millimetres(height) + text(" mm");
}

geom::Bounds boundsOf(const QJsonObject& object) {
    const QJsonArray min = object.value(text("min")).toArray();
    const QJsonArray max = object.value(text("max")).toArray();
    geom::Bounds bounds;
    if (min.size() == 2 && max.size() == 2) {
        bounds.include(geom::Vec2{min[0].toDouble(), min[1].toDouble()});
        bounds.include(geom::Vec2{max[0].toDouble(), max[1].toDouble()});
    }
    return bounds;
}

} // namespace

ImportDialog::ImportDialog(ProjectClient& client, QString path, doc::Id sheet, doc::Size size,
                           QWidget* parent)
    : QDialog(parent), m_client(client), m_path(std::move(path)), m_sheet(std::move(sheet)),
      m_sheetSize(size), m_form(new QFormLayout), m_size(new QLabel), m_warning(new QLabel),
      m_units(new QComboBox), m_page(new QSpinBox), m_layersBy(new QComboBox),
      m_place(new QComboBox), m_merge(new QCheckBox(tr("&Use layers of the sheet that have the "
                                                       "same name"))),
      m_layers(new QTreeWidget), m_notesTitle(new QLabel(tr("Not exactly as in the file:"))),
      m_notes(new QPlainTextEdit), m_progress(new QProgressBar) {
    setWindowTitle(tr("Import %1").arg(QFileInfo(m_path).fileName()));
    // Names and messages come from the file, and must not be read as HTML.
    for (QLabel* label : {m_size, m_warning}) {
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
    }
    m_size->setObjectName(text("size"));
    m_warning->setObjectName(text("warning"));
    m_units->setObjectName(text("units"));
    m_page->setObjectName(text("page"));
    m_layersBy->setObjectName(text("layersBy"));
    m_place->setObjectName(text("place"));
    m_merge->setObjectName(text("merge"));
    m_layers->setObjectName(text("layers"));
    m_notes->setObjectName(text("notes"));

    m_units->addItem(tr("As the file says"), QString());
    for (const Unit& unit : kUnits)
        m_units->addItem(tr(unit.title), text(unit.name));
    m_page->setRange(1, 1);
    // Each number on the way to 12 would be a page to read.
    m_page->setKeyboardTracking(false);
    m_layersBy->addItem(tr("Those of the file"), text("file"));
    m_layersBy->addItem(tr("One for each colour"), text("colour"));
    m_place->addItem(tr("Where the file has it"), text(kAsInFile));
    m_place->addItem(tr("At the lower left corner of the sheet"), text(kCorner));
    m_place->addItem(tr("In the middle of the sheet"), text(kCentre));
    m_merge->setChecked(true);

    m_form->addRow(tr("Size:"), m_size);
    m_form->addRow(tr("&One unit is:"), m_units);
    m_form->addRow(tr("&Page:"), m_page);
    m_form->addRow(tr("&Layers:"), m_layersBy);
    m_form->addRow(tr("Pos&ition:"), m_place);
    m_form->addRow(m_merge);
    m_form->setRowVisible(m_page, false);
    m_form->setRowVisible(m_layersBy, false);
    m_form->setRowVisible(m_merge, false);

    m_layers->setHeaderLabels({tr("Layer"), tr("Objects"), QString()});
    m_layers->setRootIsDecorated(false);
    m_layers->setSelectionMode(QAbstractItemView::NoSelection);
    m_layers->header()->setStretchLastSection(true);
    m_notes->setReadOnly(true);
    m_notesTitle->hide();
    m_notes->hide();
    m_progress->setTextVisible(false);
    // Otherwise everything below would jump each time.
    QSizePolicy policy = m_progress->sizePolicy();
    policy.setRetainSizeWhenHidden(true);
    m_progress->setSizePolicy(policy);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    m_import = buttons->button(QDialogButtonBox::Ok);
    m_import->setText(tr("Import"));

    auto* column = new QVBoxLayout(this);
    column->addLayout(m_form);
    column->addWidget(m_warning);
    column->addWidget(m_layers, 2);
    column->addWidget(m_notesTitle);
    column->addWidget(m_notes, 1);
    column->addWidget(m_progress);
    column->addWidget(buttons);
    resize(520, 480);

    connect(buttons, &QDialogButtonBox::accepted, this, &ImportDialog::import);
    connect(buttons, &QDialogButtonBox::rejected, this, &ImportDialog::reject);
    connect(m_units, &QComboBox::currentIndexChanged, this, &ImportDialog::look);
    connect(m_page, &QSpinBox::valueChanged, this, &ImportDialog::look);
    connect(m_layersBy, &QComboBox::currentIndexChanged, this, &ImportDialog::look);
    connect(m_merge, &QCheckBox::toggled, this, &ImportDialog::look);
    // The host need not read the file again for that.
    connect(m_place, &QComboBox::currentIndexChanged, this, &ImportDialog::showPlace);
    connect(&m_client, &ProjectClient::progress, this, [this](double fraction, const QString&) {
        m_progress->setRange(0, fraction < 0.0 ? 0 : 1000);
        m_progress->setValue(static_cast<int>(1000.0 * fraction));
    });
    look();
}

// ---- What is asked of the host

QJsonObject ImportDialog::args() const {
    QJsonObject args{{text("sheet"), m_sheet},
                     {text("file"), m_path},
                     {text("same_layers"), m_merge->isChecked() ? text("merge") : text("new")}};
    if (const QString units = m_units->currentData().toString(); !units.isEmpty())
        args.insert(text("units"), units);
    // Refused for other files.
    if (m_hasPages)
        args.insert(text("page"), m_page->value());
    if (m_takesLayersBy)
        args.insert(text("layers_by"), m_layersBy->currentData().toString());
    return args;
}

void ImportDialog::look() {
    m_client.cancel(m_ticket);
    setState(State::Reading);
    m_ticket = m_client.preview(text("project.import"), args(),
                                [self = QPointer(this), round = ++m_round](const auto& outcome) {
                                    if (self && self->m_round == round)
                                        self->looked(outcome);
                                });
}

void ImportDialog::import() {
    // A page that was typed is only taken when the cursor leaves it, and not every system moves the
    // cursor to a button that is pressed. It has to be seen first.
    m_page->interpretText();
    if (m_state != State::Shown)
        return;
    setState(State::Importing);
    QJsonObject all = args();
    if (const auto at = place())
        all.insert(text("at"), QJsonArray{at->x, at->y});
    m_ticket =
        m_client.command(text("project.import"), all,
                         [self = QPointer(this), before = m_client.view()](const auto& outcome) {
                             if (self)
                                 self->finished(outcome, before);
                         });
}

void ImportDialog::reject() {
    m_client.cancel(m_ticket);
    if (m_state == State::Importing && !std::exchange(m_isLeaving, true))
        return;
    QDialog::reject();
}

// ---- What it says

// Another file without pages can be under the name by now. The one who chooses could not leave the
// page out. True if it has to be looked at again.
bool ImportDialog::forgetPages(const ProjectClient::Outcome& outcome) {
    const auto* error = std::get_if<proto::RpcError>(&outcome);
    if (!m_hasPages || !error || error->code() != u"unsupported_option" ||
        error->data.value(text("field")).toString() != u"page")
        return false;
    m_hasPages = false;
    const QSignalBlocker blocker(m_page);
    m_page->setMaximum(1);
    m_form->setRowVisible(m_page, false);
    return true;
}

void ImportDialog::looked(const ProjectClient::Outcome& outcome) {
    if (forgetPages(outcome)) {
        look();
        return;
    }
    if (const auto* error = std::get_if<proto::RpcError>(&outcome)) {
        showRefusal(*error);
        return;
    }
    showResult(std::get<QJsonObject>(outcome).value(text("value")).toObject());
}

void ImportDialog::finished(const ProjectClient::Outcome& outcome, const proto::ViewPtr& before) {
    if (const auto* result = std::get_if<QJsonObject>(&outcome)) {
        emit imported(*result, before);
        accept();
    } else if (m_isLeaving) {
        QDialog::reject();
    } else if (forgetPages(outcome)) {
        look(); // and not at once into the project, as nobody has seen it
    } else {
        showRefusal(std::get<proto::RpcError>(outcome));
    }
}

void ImportDialog::showResult(const QJsonObject& value) {
    m_bounds = boundsOf(value);
    if (const int pages = value.value(text("pages")).toInt(); pages > 0) {
        m_hasPages = true;
        const QSignalBlocker blocker(m_page);
        m_page->setMaximum(pages);
        m_page->setSuffix(tr(" of %1").arg(pages));
        m_form->setRowVisible(m_page, pages > 1);
    }
    if (value.value(text("takes_layers_by")).toBool()) {
        m_takesLayersBy = true;
        m_form->setRowVisible(m_layersBy, true);
    }

    m_layers->clear();
    const QJsonArray layers = value.value(text("layers")).toArray();
    for (const QJsonValue& layer : layers) {
        const bool isNew = layer[text("new")].toBool();
        // Once there it stays, or it would vanish under the hand that unticks it.
        if (!isNew)
            m_form->setRowVisible(m_merge, true);
        auto* item = new QTreeWidgetItem(m_layers);
        item->setText(0, layer[text("name")].toString());
        item->setText(1, QString::number(layer[text("objects")].toInteger()));
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        item->setText(2, isNew ? tr("new") : tr("already on the sheet"));
    }
    if (const auto more = value.value(text("layers_total")).toInteger() - layers.size(); more > 0)
        (new QTreeWidgetItem(m_layers))->setText(0, tr("And %1 more").arg(more));
    for (int column = 0; column < 2; ++column)
        m_layers->resizeColumnToContents(column);

    QStringList lines;
    for (const QJsonValue& note : value.value(text("notes")).toArray())
        // That there are other pages can be seen where they are chosen.
        if (note[text("code")].toString() != u"other_pages")
            lines << note[text("message")].toString();
    m_notes->setPlainText(lines.join(u'\n'));
    m_notes->setVisible(!lines.isEmpty());
    m_notesTitle->setVisible(!lines.isEmpty());

    if (value.value(text("total")).toInteger() > 0) {
        setState(State::Shown);
        showPlace();
    } else {
        setState(State::Failed);
        m_size->clear();
        m_warning->setText(tr("There is nothing in this file that can be imported."));
    }
}

std::optional<geom::Vec2> ImportDialog::place() const {
    const QString chosen = m_place->currentData().toString();
    if (chosen == QLatin1String(kCorner))
        return geom::Vec2{};
    if (chosen == QLatin1String(kCentre))
        return geom::Vec2{0.5 * (m_sheetSize.width - m_bounds.width()),
                          0.5 * (m_sheetSize.height - m_bounds.height())};
    return std::nullopt;
}

void ImportDialog::showPlace() {
    if (m_state != State::Shown)
        return;
    m_size->setText(sizeText(m_bounds.width(), m_bounds.height()));
    const geom::Vec2 at = place().value_or(m_bounds.min);
    const geom::Vec2 to = at + (m_bounds.max - m_bounds.min);
    constexpr double kNear = geom::tol::kCurve;
    QString warning;
    if (geom::isMore(m_bounds.width(), m_sheetSize.width, kNear) ||
        geom::isMore(m_bounds.height(), m_sheetSize.height, kNear))
        warning = tr("It is larger than the sheet, which has %1.")
                      .arg(sizeText(m_sheetSize.width, m_sheetSize.height));
    else if (geom::isLess(to.x, 0.0) || geom::isLess(to.y, 0.0) ||
             geom::isMore(at.x, m_sheetSize.width) || geom::isMore(at.y, m_sheetSize.height))
        warning = tr("All of it is outside the sheet.");
    else if (geom::isLess(at.x, 0.0, kNear) || geom::isLess(at.y, 0.0, kNear) ||
             geom::isMore(to.x, m_sheetSize.width, kNear) ||
             geom::isMore(to.y, m_sheetSize.height, kNear))
        warning = tr("Part of it is outside the sheet.");
    m_warning->setText(warning);
}

void ImportDialog::showRefusal(const proto::RpcError& error) {
    m_bounds = {};
    m_layers->clear();
    m_notes->clear();
    m_notes->hide();
    m_notesTitle->hide();
    m_size->clear();
    setState(State::Failed);
    const QString code = error.code();
    // Hints are for those who type the command.
    if (code == u"unknown_units") {
        showUnits(error.data);
        m_warning->setText(tr("The file does not say how large it is. Choose what one unit of it "
                              "is, by the size that it should have."));
    } else if (code == u"locked") {
        m_form->setRowVisible(m_merge, true);
        m_warning->setText(error.message + u' ' +
                           tr("Unlock it first, or do not use the layers of the sheet."));
    } else {
        m_warning->setText(error.message);
    }
}

void ImportDialog::showUnits(const QJsonObject& found) {
    m_units->setItemText(0, tr("Choose..."));
    const geom::Bounds bounds = boundsOf(found);
    if (bounds.empty())
        return;
    int index = 0;
    for (const Unit& unit : kUnits)
        m_units->setItemText(++index, tr(unit.title) + text(": ") +
                                          sizeText(bounds.width() * unit.millimetres,
                                                   bounds.height() * unit.millimetres));
}

void ImportDialog::setState(State state) {
    m_state = state;
    const bool isImporting = state == State::Importing;
    const bool isBusy = isImporting || state == State::Reading;
    if (isBusy) {
        m_progress->setRange(0, 0);
        m_warning->clear();
    }
    m_progress->setVisible(isBusy);
    m_import->setEnabled(state == State::Shown);
    for (QWidget* choice :
         std::initializer_list<QWidget*>{m_units, m_page, m_layersBy, m_place, m_merge})
        choice->setEnabled(!isImporting);
}

} // namespace hobel::shell
