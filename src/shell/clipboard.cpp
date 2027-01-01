// SPDX-License-Identifier: EUPL-1.2
#include "shell/clipboard.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>
#include <QPointer>

#include <algorithm>
#include <array>
#include <utility>

namespace hobel::shell {

namespace {

// The first is the one that programs agree on. Inkscape has its own as well, with its own layers.
constexpr std::array kFormats{QLatin1String("image/svg+xml"),
                              QLatin1String("image/x-inkscape-svg")};

// Text can be anything, so only what begins as SVG does counts, behind a declaration or comment.
bool looksLikeSvg(QStringView text) {
    constexpr qsizetype kHead = 65536;
    text = text.first(std::min(text.size(), kHead));
    while (!text.isEmpty() && (text.front().isSpace() || text.front() == QChar::ByteOrderMark))
        text = text.sliced(1);
    return text.startsWith(u'<') && (text.contains(u"<svg") || text.contains(u":svg"));
}

// As text it is no longer in the encoding that its declaration names.
QByteArray withoutDeclaration(QStringView text) {
    while (!text.isEmpty() && (text.front().isSpace() || text.front() == QChar::ByteOrderMark))
        text = text.sliced(1);
    if (text.startsWith(u"<?xml "))
        if (const qsizetype end = text.indexOf(u"?>"); end >= 0)
            text = text.sliced(end + 2);
    return text.trimmed().toUtf8();
}

} // namespace

Clipboard::Clipboard(QObject* parent) : QObject(parent) {
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, &Clipboard::look);
    look();
}

void Clipboard::look() {
    const QMimeData* data = QGuiApplication::clipboard()->mimeData();
    m_hasDrawing =
        data && (std::ranges::any_of(kFormats, [&](auto each) { return data->hasFormat(each); }) ||
                 (data->hasText() && looksLikeSvg(data->text())));
    emit changed();
}

QByteArray Clipboard::drawing() const {
    const QMimeData* data = QGuiApplication::clipboard()->mimeData();
    if (!data)
        return {};
    for (const QLatin1String format : kFormats)
        if (QByteArray svg = data->data(format); !svg.isEmpty())
            return svg;
    const QString text = data->text();
    return looksLikeSvg(text) ? withoutDeclaration(text) : QByteArray();
}

struct Clipboard::OnItsWay {
    explicit OnItsWay(Clipboard* clipboard) : to(clipboard) {}
    ~OnItsWay() {
        // Later, as whoever lets go of it may be in the middle of something.
        if (to)
            QMetaObject::invokeMethod(to, &Clipboard::carryOut, Qt::QueuedConnection);
    }
    Q_DISABLE_COPY_MOVE(OnItsWay)

    QPointer<Clipboard> to;
    std::shared_ptr<std::optional<QByteArray>> drawing =
        std::make_shared<std::optional<QByteArray>>();
};

Clipboard::Coming Clipboard::coming() {
    Coming one = std::make_shared<OnItsWay>(this);
    m_newest.m_coming = one;
    m_newest.m_drawing = one->drawing;
    emit changed();
    return one;
}

void Clipboard::put(const QByteArray& svg, const Coming& coming) {
    auto data = std::make_unique<QMimeData>();
    data->setData(kFormats.front(), svg);
    data->setText(QString::fromUtf8(svg));
    QGuiApplication::clipboard()->setMimeData(data.release()); // it takes it
    *coming->drawing = svg;
}

void Clipboard::whenOver(const Awaited& awaited, QObject* who, std::function<void()> act) {
    m_waiting.push_back({awaited, [who = QPointer(who), act = std::move(act)] {
                             if (who)
                                 act();
                         }});
    // Nobody else would call it then.
    if (awaited.isOver())
        QMetaObject::invokeMethod(this, &Clipboard::carryOut, Qt::QueuedConnection);
}

void Clipboard::carryOut() {
    if (m_newest.isOver())
        m_newest = {}; // it can be large
    emit changed();
    // What one of them does can lead to others.
    std::vector<Waiting> over;
    std::vector<Waiting> left;
    for (Waiting& each : m_waiting)
        (each.awaited.isOver() ? over : left).push_back(std::move(each));
    m_waiting = std::move(left);
    for (const Waiting& each : over)
        each.act();
}

} // namespace hobel::shell
