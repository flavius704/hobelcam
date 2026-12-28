// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "io/pdf_file.h"

#include <QString>

#include <memory>
#include <span>
#include <vector>

// The colours of PDF files (ISO 32000-1, 8.6), as far as they are needed to tell cuts from
// engraving. They are not exact: no colour profile is read.
namespace hobel::io::pdf {

struct Paint {
    doc::Colour colour;
    // Of an ink that is none of the usual ones, for example "CutContour".
    QString spot;
    bool isPattern = false;
    bool isNothing = false; // the ink "None" leaves no mark
};

class ColourSpace;
using ColourSpacePointer = std::shared_ptr<const ColourSpace>;

class ColourSpace {
public:
    static ColourSpacePointer grey();
    static ColourSpacePointer rgb();
    static ColourSpacePointer cmyk();
    // `named` has the ones the page has given a name, and may be null. Nothing if it is unknown.
    static ColourSpacePointer from(File& file, const Value& value, const Dictionary* named);

    // What is painted with before a colour is chosen.
    Paint first() const;
    // Missing values are 0.
    Paint paint(std::span<const double> values) const;
    // What either of them costs, in bytes of instructions that take as long. A page can choose a
    // colour in a few bytes, and mixing it can take thousands of steps.
    qint64 work() const { return m_work; }

private:
    struct Function;
    // Ready to be handed out: a page may choose a colour of it a million times.
    struct Ink {
        QString name; // its beginning, if it is very long
        bool isUsual = false;
        bool isNothing = false;
    };
    enum class Kind { Grey, Rgb, Cmyk, Lab, Indexed, Inks, Pattern };

    static ColourSpacePointer simple(Kind kind);
    static ColourSpacePointer read(File& file, const Value& value, const Dictionary* named,
                                   int depth);
    static std::shared_ptr<const Function> functionFrom(File& file, const Value& value, int depth);

    Kind m_kind = Kind::Grey;
    ColourSpacePointer m_base; // of Indexed, Inks and Pattern
    QByteArray m_table;        // of Indexed
    std::size_t m_baseSize = 0;
    std::vector<Ink> m_inks;
    qint64 m_work = 0;
    std::shared_ptr<const Function> m_function; // from inks to the base. Null if not known
};

} // namespace hobel::io::pdf
