// SPDX-License-Identifier: EUPL-1.2
#include "shell/letter_maker.h"

#include "text/outline.h"

#include <utility>

namespace hobel::shell {
namespace {

std::shared_ptr<const Letters> lettersOf(const doc::TextShape& shape) {
    auto letters = std::make_shared<Letters>();
    letters->of = shape;
    auto outline = text::outlineOf(shape);
    if (!outline) {
        letters->refused = outline.error().message;
        return letters;
    }
    letters->contours = std::move(outline.value());
    for (const geom::Contour& contour : letters->contours)
        letters->bounds.include(contour.bounds());
    return letters;
}

} // namespace

LetterMaker::LetterMaker(QObject* parent) : QObject(parent) {
    m_worker.moveToThread(&m_thread);
    m_thread.setObjectName(QStringLiteral("letters"));
}

LetterMaker::~LetterMaker() {
    m_thread.quit();
    m_thread.wait();
}

void LetterMaker::request(const doc::TextShape& shape) {
    if (m_last == shape)
        return;
    m_last = shape;
    m_next = shape;
    if (!m_isMaking)
        makeNext();
}

void LetterMaker::forget() {
    m_last.reset();
    m_next.reset();
    m_isForgotten = m_isMaking;
}

void LetterMaker::makeNext() {
    m_isMaking = true;
    if (!m_thread.isRunning())
        m_thread.start(QThread::LowPriority);
    QMetaObject::invokeMethod(&m_worker, [this, shape = *std::exchange(m_next, std::nullopt)] {
        QMetaObject::invokeMethod(this, [this, letters = lettersOf(shape)] {
            m_isMaking = false;
            const bool isForgotten = std::exchange(m_isForgotten, false);
            if (m_next)
                makeNext();
            if (!isForgotten)
                emit made(letters);
        });
    });
}

} // namespace hobel::shell
