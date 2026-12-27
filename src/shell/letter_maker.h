// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "shell/draw_tool.h"

#include <QObject>
#include <QThread>

#include <atomic>
#include <memory>
#include <optional>

namespace hobel::shell {

// Makes the letters of a text in a thread of its own, as a long text takes seconds, and one whose
// lines lie on top of each other for a moment takes minutes. So the one that is being made is given
// up as soon as another one is asked for.
class LetterMaker : public QObject {
    Q_OBJECT
public:
    explicit LetterMaker(QObject* parent = nullptr);
    ~LetterMaker() override;

    // Does nothing for the text that was asked for last.
    void request(const doc::TextShape& shape);
    // Nothing that was asked for before this is made known any more.
    void forget();

signals:
    void made(std::shared_ptr<const hobel::shell::Letters> letters);

private:
    void makeNext();

    QThread m_thread; // begins with the first request
    QObject m_worker; // lives there
    std::optional<doc::TextShape> m_last;
    std::optional<doc::TextShape> m_next;
    // For the one that is being made: whether it is given up.
    std::shared_ptr<std::atomic<bool>> m_stop;
};

} // namespace hobel::shell
