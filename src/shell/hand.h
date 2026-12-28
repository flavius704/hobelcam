// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <Qt>

class QKeyEvent;
class QMouseEvent;
class QPainter;

namespace hobel::shell {

// What the left button and the keys do in a canvas instead of selecting and moving objects. The
// canvas still moves and zooms the sheet itself.
class Hand {
public:
    virtual ~Hand() = default;

    virtual void press(const QMouseEvent& event) = 0;
    virtual void move(const QMouseEvent& event) = 0; // with or without the button
    virtual void release(const QMouseEvent& event) = 0;
    virtual void doubleClick(const QMouseEvent& event) = 0;
    virtual void pointerLeft() = 0;
    // False if the key means nothing for it.
    virtual bool keyPress(const QKeyEvent& event) = 0;
    virtual bool keyRelease(const QKeyEvent& event) = 0;
    // Ends what the person is doing. What the arrow keys have done stays, a drag does not.
    virtual void leave() = 0;
    // Whether leave() would do what the arrow keys have done.
    virtual bool isNudging() const = 0;

    virtual void selectAll() = 0;
    virtual void selectNone() = 0;
    virtual void removeSelected() = 0;

    virtual void paint(QPainter& painter) const = 0;
    virtual Qt::CursorShape cursor() const = 0;
};

} // namespace hobel::shell
