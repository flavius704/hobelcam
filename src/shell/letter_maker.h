// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "shell/draw_tool.h"

#include <QObject>
#include <QThread>

#include <memory>
#include <optional>

namespace hobel::shell {

// Makes the letters of a text in a thread of its own, as a long text takes seconds. Only the last
// one that was asked for is made next.
class LetterMaker : public QObject {
    Q_OBJECT
public:
    explicit LetterMaker(QObject* parent = nullptr);
    ~LetterMaker() override; // waits for the one that is being made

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
    bool m_isMaking = false;
    bool m_isForgotten = false; // the one that is being made
};

} // namespace hobel::shell
