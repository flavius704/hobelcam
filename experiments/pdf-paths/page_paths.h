// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "pdf_file.h"

#include <QMap>

#include <array>

namespace pdf {

struct Point {
    double x = 0.0;
    double y = 0.0;
};

struct Matrix {
    double a = 1.0, b = 0.0, c = 0.0, d = 1.0, e = 0.0, f = 0.0;

    Point map(Point p) const { return {a * p.x + c * p.y + e, b * p.x + d * p.y + f}; }
};
// first, then second.
Matrix then(const Matrix& first, const Matrix& second);

struct Piece {
    char kind = 'm'; // m, l, c or h, as in the file; "re", "v" and "y" are turned into these
    std::array<Point, 3> points{};
};

struct Path {
    std::vector<Piece> pieces; // in points of the page, y upwards
    bool isFilled = false;
    bool isStroked = false;
    bool isEvenOdd = false;
    double width = 0.0; // of the stroke, in points
    bool isDashed = false;
    QByteArray fill, stroke; // colour space and components, as in the file
    std::vector<int> layers; // indexes of the groups around it, from the outside
    int clips = 0;           // in force where it is drawn
    bool isCut = false;      // reaches beyond the bounds of a clip
};

struct Layer {
    QString name;
    bool isVisible = true;
};

struct Page {
    double width = 0.0; // points, with UserUnit
    double height = 0.0;
    std::vector<Layer> layers; // in the order of the file's list
    std::vector<Path> paths;
    QMap<QString, int> skipped; // what is not a path, and how often
};

int pageCount(const File& file);
Page readPage(const File& file, int index);

} // namespace pdf
