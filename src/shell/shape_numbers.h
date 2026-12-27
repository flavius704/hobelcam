// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "geom/transform.h"
#include "shell/draw_tool.h"

#include <QJsonObject>
#include <QString>

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

namespace hobel::shell {

// A shape that was drawn, in the numbers that it has on the sheet. The project keeps those from
// before it was turned and scaled, and that is what the commands take.
class ShapeNumbers {
public:
    struct Number {
        const PathField* field;
        // Nothing if it does not say how the shape looks, as it was stretched to one side.
        std::optional<double> value;
    };
    // What a person did to a text. All that differs from `shown` is new.
    struct Rewritten {
        Lettering shown;
        Lettering now;
        bool hasFont = true; // `shown` has the font of the text, or that one is not installed
        // By the person, in place of one that is not installed. It may be the one that was shown.
        bool isFontChosen = false;
    };
    struct Call {
        QString command;
        QJsonObject args; // without the object
    };

    // From what query.get says about an object, or nothing if it has no numbers to change. Then
    // `why` is said to the person.
    static std::optional<ShapeNumbers> of(const QJsonObject& object, QString& why);

    const doc::Id& id() const { return m_id; }
    // That draws a shape like this one.
    const DrawTool& tool() const { return *m_tool; }
    std::span<const Number> numbers() const { return m_numbers; }
    const std::optional<Lettering>& lettering() const { return m_lettering; } // of a text
    QString whyOff() const; // empty if all numbers can be changed

    // What brings these numbers about, in the order of numbers(). The others stay. Nothing if that
    // changes nothing or cannot be, and then `why` says so.
    std::optional<Call> call(const std::vector<std::optional<double>>& typed,
                             const std::optional<Rewritten>& rewritten, QString& why) const;
    // As it is once the command has done it.
    ShapeNumbers after(const Call& call) const;

private:
    ShapeNumbers(doc::Id id, QJsonObject shape, const geom::Transform& matrix);

    double stored(const char* name) const;
    void work(); // out the numbers
    std::optional<double> onSheet(const PathField& field) const;
    void store(const PathField& field, double value, QJsonObject& args) const;

    doc::Id m_id;
    QJsonObject m_shape;
    geom::Transform m_matrix;
    double m_scaleX; // how long 1 mm along each side of the shape is on the sheet
    double m_scaleY;
    const DrawTool* m_tool = nullptr;
    std::vector<Number> m_numbers;
    std::optional<Lettering> m_lettering;
};

} // namespace hobel::shell
