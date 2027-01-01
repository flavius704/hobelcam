// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QObject>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace hobel::shell {

// Drawings on the clipboard of the desktop, as SVG. One serves all the projects of a window, so
// what is copied in one can be pasted in another.
class Clipboard : public QObject {
    Q_OBJECT
public:
    explicit Clipboard(QObject* parent = nullptr);

    // Whether there is something that looks like a drawing, or is about to be.
    bool hasDrawing() const { return m_hasDrawing || !m_newest.isOver(); }
    // Empty if there is none. Whether it is one after all, only who reads it can say.
    QByteArray drawing() const;

    // Something is on its way to the clipboard as long as anyone holds this. Each has its own, as
    // a copy can be of what an earlier one still has to bring.
    struct OnItsWay;
    using Coming = std::shared_ptr<OnItsWay>;
    Coming coming();
    // As a picture for other programs, and as text for an editor or a message.
    void put(const QByteArray& svg, const Coming& coming);

    // Whoever pastes right after copying means the new drawing, not the one before it.
    class Awaited {
    public:
        bool isOver() const { return m_coming.expired(); }
        // What it brought, even if the clipboard has something else by now. None if it failed.
        std::optional<QByteArray> drawing() const { return m_drawing ? *m_drawing : std::nullopt; }

    private:
        friend class Clipboard;
        std::weak_ptr<const OnItsWay> m_coming;
        std::shared_ptr<const std::optional<QByteArray>> m_drawing;
    };
    // What was copied last, if it is still on its way.
    Awaited awaited() const { return m_newest.isOver() ? Awaited() : m_newest; }
    // Calls `act` once it is over, and not before this returns, unless `who` is gone by then.
    void whenOver(const Awaited& awaited, QObject* who, std::function<void()> act);

signals:
    void changed(); // hasDrawing()

private:
    void look();
    void carryOut();

    bool m_hasDrawing = false;
    Awaited m_newest;
    struct Waiting {
        Awaited awaited;
        std::function<void()> act;
    };
    std::vector<Waiting> m_waiting;
};

} // namespace hobel::shell
