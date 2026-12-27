// SPDX-License-Identifier: EUPL-1.2
#include "shell/letter_maker.h"

#include "text/outline.h"

#include <utility>

namespace hobel::shell {
namespace {

std::shared_ptr<const Letters> lettersOf(const doc::TextShape& shape,
                                         const std::atomic<bool>& stop) {
    auto letters = std::make_shared<Letters>();
    letters->of = shape;
    auto outline = text::outlineWhile([&stop] { return !stop; }, shape);
    if (!outline) {
        const doc::Error& error = outline.error();
        letters->refused = error.hint.isEmpty() ? error.message : error.message + u' ' + error.hint;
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
    if (m_stop)
        *m_stop = true;
    m_thread.quit();
    m_thread.wait();
}

void LetterMaker::request(const doc::TextShape& shape) {
    if (m_last == shape)
        return;
    m_last = shape;
    m_next = shape;
    if (m_stop)
        *m_stop = true;
    else
        makeNext();
}

void LetterMaker::forget() {
    m_last.reset();
    m_next.reset();
    if (m_stop)
        *m_stop = true;
}

void LetterMaker::makeNext() {
    m_stop = std::make_shared<std::atomic<bool>>(false);
    if (!m_thread.isRunning())
        m_thread.start(QThread::LowPriority);
    QMetaObject::invokeMethod(
        &m_worker, [this, stop = m_stop, shape = *std::exchange(m_next, std::nullopt)] {
            QMetaObject::invokeMethod(this, [this, letters = lettersOf(shape, *stop)] {
                const bool isGivenUp = *std::exchange(m_stop, nullptr);
                if (m_next)
                    makeNext();
                if (!isGivenUp)
                    emit made(letters);
            });
        });
}

} // namespace hobel::shell
