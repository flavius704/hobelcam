# SPDX-License-Identifier: EUPL-1.2
"""Compares the paths of pdf_paths with those of `mutool trace` (MuPDF), for every page.

compare.py PDF_PATHS FILE...   Prints numbers only, no names and no coordinates.
"""
import subprocess
import sys
import xml.etree.ElementTree as ET

TOLERANCE = 0.02  # points; mutool prints single precision


def ours(program, name):
    text = subprocess.run([program, "points", name], capture_output=True, text=True, check=True)
    paths = []
    for line in text.stdout.splitlines():
        words = line.split()
        paths.append((words[0], pieces(words[1:])))
    return paths


def pieces(words):
    out, i = [], 0
    size = {"m": 2, "l": 2, "c": 6, "h": 0}
    while i < len(words):
        n = size[words[i]]
        out.append((words[i], [float(w) for w in words[i + 1 : i + 1 + n]]))
        i += 1 + n
    return out


def theirs(name):
    text = subprocess.run(["mutool", "trace", name], capture_output=True, check=True).stdout
    paths = []
    for path in ET.fromstring(text).iter():
        if path.tag not in ("fill_path", "stroke_path"):
            continue
        a, b, c, d, e, f = map(float, path.get("transform").split())
        out = []
        for item in path:
            values = [float(item.get(k)) for k in ("x1", "y1", "x2", "y2", "x3", "y3", "x", "y")
                      if item.get(k) is not None]
            moved = []
            for x, y in zip(values[::2], values[1::2]):
                moved += [a * x + c * y + e, b * x + d * y + f]
            out.append(({"moveto": "m", "lineto": "l", "curveto": "c", "closepath": "h"}[item.tag],
                        moved))
        paths.append(("f" if path.tag == "fill_path" else "s", out))
    return paths


def simplified(path):
    """MuPDF leaves out lines of no length, except the first after a move, and makes a line
    of a curve with both handles at its end."""
    out, now, start = [], None, None
    for kind, values in path:
        if kind == "c" and max(abs(values[i] - values[4 + i % 2]) for i in range(4)) < 0.0002:
            kind, values = "l", values[4:]
        if kind == "l" and values and now and max(abs(values[0] - now[0]),
                                                 abs(values[1] - now[1])) < 0.0002:
            continue
        out.append((kind, values))
        now = values[-2:] if values else start
        start = now if kind == "m" else start
    return out


def main():
    bad = 0
    for number, name in enumerate(sys.argv[2:], 1):
        mine, other = ours(sys.argv[1], name), theirs(name)
        worst, different = 0.0, abs(len(mine) - len(other))
        for (kind, a), (kind2, b) in zip(mine, other):
            a, b = simplified(a), simplified(b)
            if kind != kind2 or [p[0] for p in a] != [p[0] for p in b]:
                different += 1
                continue
            far = max((abs(x - y) for p, q in zip(a, b) for x, y in zip(p[1], q[1])), default=0.0)
            worst = max(worst, far)
            different += far > TOLERANCE
        print(f"file {number}: {len(mine)} fills and strokes, mutool {len(other)}, "
              f"{different} different, farthest {worst:.4f} pt")
        bad += different
    return 1 if bad else 0


sys.exit(main())
