// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QObject>

#include <functional>
#include <memory>
#include <vector>

namespace hobel::shell {

// Drawings on the clipboard of the desktop, as SVG. One serves all the projects of a window, so
// what is copied in one can be pasted in another.
class Clipboard : public QObject {
    Q_OBJECT
public:
    explicit Clipboard(QObject* parent = nullptr);

    // Whether there is something that looks like a drawing, or is about to be.
    bool hasDrawing() const { return m_hasDrawing || !m_coming.expired(); }
    // Empty if there is none. Whether it is one after all, only who reads it can say.
    QByteArray drawing() const;
    // As a picture for other programs, and as text for an editor or a message.
    void put(const QByteArray& svg);

    // While something is on its way to the clipboard. Whoever holds it is the one that brings it.
    using Coming = std::shared_ptr<const void>;
    Coming coming();
    // Calls `act` once nothing is on its way any more, unless `who` is gone by then. Whoever
    // pastes right after copying means the new drawing, not the one before it.
    void whenHere(QObject* who, std::function<void()> act);

signals:
    void changed(); // hasDrawing()

private:
    void look();
    void carryOut();

    bool m_hasDrawing = false;
    std::weak_ptr<const void> m_coming;
    std::vector<std::function<void()>> m_waiting;
};

} // namespace hobel::shell
