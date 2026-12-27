// SPDX-License-Identifier: EUPL-1.2
// A TrueType font of one letter, "A", made of many small squares. No font installed everywhere has
// letters of so many points.
#pragma once

#include <QByteArray>
#include <QString>
#include <QtEndian>

#include <utility>
#include <vector>

namespace hobel::test {

class MadeFont {
public:
    // At most 16383 squares: a glyph has no more than 65535 points.
    static QByteArray ofSquares(const QString& family, int squares) {
        return ofSquares({{0x409, 1, family}, {0x409, 2, QStringLiteral("Regular")}}, squares);
    }

    struct Name {
        // As Windows counts them: 0x407 is German, 0x409 English.
        int language = 0x409;
        // 1 is the family, 2 the style.
        int kind = 1;
        QString text;
    };
    // "advance" is how far the pen goes on
    // after a letter. The names in order of their language and then of their kind. "isBold" sets
    // the mark that the system goes by.
    static QByteArray ofSquares(const std::vector<Name>& names, int squares, bool isBold = false,
                                int advance = 2048) {
        constexpr int kUnits = 2048;
        constexpr int kAcross = 128;
        constexpr int kStep = kUnits / kAcross;
        constexpr int kSide = kStep / 2;

        QByteArray glyph;
        put(glyph, {squares, 0, 0, kUnits, kUnits});
        for (int i = 0; i < squares; ++i)
            put(glyph, {4 * i + 3});
        put(glyph, {0});                                // no instructions
        glyph.append(QByteArray(4 * squares, char(1))); // on the curve, both steps in two bytes
        QByteArray down;
        int x = 0;
        int y = 0;
        for (int i = 0; i < squares; ++i) {
            const int left = i % kAcross * kStep;
            const int bottom = i / kAcross * kStep;
            put(glyph, {left - x, 0, kSide, 0});
            put(down, {bottom - y, kSide, 0, -kSide});
            x = left + kSide;
            y = bottom;
        }
        glyph += down;
        glyph.append(QByteArray(-glyph.size() & 3, char(0)));

        QByteArray head;
        put(head, {1, 0, 1, 0, 0, 0, 0x5F0F, 0x3CF5, 0, kUnits});
        head.append(QByteArray(16, char(0))); // when it was made
        put(head, {0, 0, kUnits, kUnits, isBold ? 1 : 0, 8, 2, 1, 0});
        QByteArray hhea;
        put(hhea, {1, 0, kUnits, 0, 0, advance, 0, 0, kUnits, 1, 0, 0, 0, 0, 0, 0, 0, 2});
        QByteArray maxp;
        put(maxp, {1, 0, 2, 4 * squares, squares, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0});
        QByteArray hmtx;
        put(hmtx, {kUnits, 0, advance, 0});
        QByteArray cmap;
        put(cmap, {0, 1, 3, 1, 0, 12});
        put(cmap, {4, 32, 0, 4, 4, 1, 0, 'A', 0xFFFF, 0, 'A', 0xFFFF, 1 - 'A', 1, 0, 0});
        QByteArray loca;
        for (const auto offset : {qsizetype(0), qsizetype(0), glyph.size()})
            put(loca, {int(offset >> 16), int(offset & 0xFFFF)});

        QByteArray name;
        QByteArray texts;
        put(name, {0, int(names.size()), 6 + 12 * int(names.size())});
        for (const Name& each : names) {
            put(name,
                {3, 1, each.language, each.kind, int(2 * each.text.size()), int(texts.size())});
            for (const QChar c : each.text)
                put(texts, {c.unicode()});
        }
        name += texts;
        name.append(QByteArray(-name.size() & 3, char(0)));
        QByteArray post;
        put(post, {3, 0});
        post.append(QByteArray(28, char(0)));

        return file({{"cmap", cmap},
                     {"glyf", glyph},
                     {"head", head},
                     {"hhea", hhea},
                     {"hmtx", hmtx},
                     {"loca", loca},
                     {"maxp", maxp},
                     {"name", name},
                     {"post", post}});
    }

private:
    static void put(QByteArray& to, std::initializer_list<int> numbers) {
        for (const int number : numbers) {
            char two[2];
            qToBigEndian(quint16(number), two);
            to.append(two, 2);
        }
    }

    // The checksums stay empty, nothing that reads fonts here looks at them.
    static QByteArray file(const std::vector<std::pair<QByteArray, QByteArray>>& tables) {
        QByteArray start;
        put(start, {1, 0, int(tables.size()), 128, 3, int(16 * tables.size()) - 128});
        QByteArray rest;
        const qsizetype first = 12 + 16 * qsizetype(tables.size());
        for (const auto& [tag, data] : tables) {
            const qsizetype at = first + rest.size();
            start += tag;
            put(start, {0, 0, int(at >> 16), int(at & 0xFFFF), int(data.size() >> 16),
                        int(data.size() & 0xFFFF)});
            rest += data;
            rest.append(QByteArray(-rest.size() & 3, char(0)));
        }
        return start + rest;
    }
};

} // namespace hobel::test
