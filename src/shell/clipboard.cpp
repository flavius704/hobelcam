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

void Clipboard::put(const QByteArray& svg) {
    auto data = std::make_unique<QMimeData>();
    data->setData(kFormats.front(), svg);
    data->setText(QString::fromUtf8(svg));
    QGuiApplication::clipboard()->setMimeData(data.release()); // it takes it
}

Clipboard::Coming Clipboard::coming() {
    Coming one = m_coming.lock();
    if (!one) {
        struct OnItsWay {
            QPointer<Clipboard> to;
            ~OnItsWay() {
                // Later, as whoever lets go of it may be in the middle of something.
                if (to)
                    QMetaObject::invokeMethod(to, &Clipboard::carryOut, Qt::QueuedConnection);
            }
        };
        auto way = std::make_shared<OnItsWay>();
        way->to = this;
        m_coming = one = std::move(way);
        emit changed();
    }
    return one;
}

void Clipboard::whenHere(QObject* who, std::function<void()> act) {
    if (m_coming.expired())
        return act();
    m_waiting.push_back([who = QPointer(who), act = std::move(act)] {
        if (who)
            act();
    });
}

void Clipboard::carryOut() {
    if (!m_coming.expired())
        return;
    emit changed();
    for (const auto& act : std::exchange(m_waiting, {}))
        act();
}

} // namespace hobel::shell
