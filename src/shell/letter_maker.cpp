// SPDX-License-Identifier: EUPL-1.2
#include "shell/letter_maker.h"

#include "shell/text_refusal.h"
#include "text/outline.h"

#include <utility>

namespace hobel::shell {
namespace {

std::shared_ptr<const Letters> lettersOf(const Wording& wording, const std::atomic<bool>& stop) {
    auto letters = std::make_shared<Letters>();
    letters->of = wording;
    const auto goesOn = [&stop] { return !stop; };
    const auto& along = wording.along;
    auto outline = along ? text::outlineAlong({.curve = along->line,
                                               .text = wording.text,
                                               .family = wording.family,
                                               .style = wording.style,
                                               .weight = wording.weight,
                                               .italic = wording.italic,
                                               .em = wording.em,
                                               .align = wording.align,
                                               .letterSpacing = wording.letterSpacing,
                                               .offset = along->offset,
                                               .side = along->side,
                                               .distance = along->distance},
                                              goesOn)
                         : text::outlineOf(wording, goesOn);
    if (!outline) {
        const doc::Error& error = outline.error();
        letters->refused = refusalText(error.code, error.message, error.data);
        if (letters->refused == error.message && !error.hint.isEmpty())
            letters->refused += u' ' + error.hint;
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

void LetterMaker::request(const Wording& wording) {
    if (m_last == wording)
        return;
    m_last = wording;
    m_next = wording;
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
        &m_worker, [this, stop = m_stop, wording = *std::exchange(m_next, std::nullopt)] {
            QMetaObject::invokeMethod(this, [this, letters = lettersOf(wording, *stop)] {
                const bool isGivenUp = *std::exchange(m_stop, nullptr);
                if (m_next)
                    makeNext();
                if (!isGivenUp)
                    emit made(letters);
            });
        });
}

} // namespace hobel::shell
