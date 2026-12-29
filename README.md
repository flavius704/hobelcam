# HobelCAM

A free, open-source program for CNC router work. It is meant to cover the way from the drawing to the cut.

**Early development.** The part for 2D vectors works and is being completed. Toolpaths come next and do not exist yet,
so HobelCAM cannot run a job on its own today.

## What it does now

- **Draw:** lines, curves, arcs, rectangles, circles, ellipses, polygons, stars and text.
- **Edit:** nodes and segments, snapping, moving, turning and scaling with the mouse or exactly by numbers, mirroring.
  The numbers of a drawn shape and the words of a text can be changed later.
- **Shape:** union, subtract, intersect, offsets of shapes and of open lines with round, sharp or bevelled corners,
  fillets, chamfers, dogbones and T-bones.
- **Repair:** join and close open vectors in several ways, find doubled ones. Import joins nothing by itself.
- **Prepare the sheet:** Cut Leftover draws the line that keeps the largest rectangle of a sheet, Chop Contour the lines
  that cut the waste around the parts into pieces.
- **Import** SVG, DXF, DWG, PDF, AI, EPS, CDR and WMF. **Export** SVG and DXF.
- **Three ways in:** the window, the command line and an MCP server for AI agents. All use the same commands and
  the same undo, so what a person changes in the window an agent or a script can change too.

## Building

Needed: a C++20 compiler, CMake 3.25 or later, Ninja and Qt 6.8 or later.

```
cmake --preset release
cmake --build --preset release
build/release/bin/hobelcam
```

On Linux this installs it for you alone, with its icons and as the program for `.hbl` files:

```
cmake --install build/release --prefix ~/.local
update-mime-database ~/.local/share/mime
update-desktop-database ~/.local/share/applications
```

`~/.local/bin` has to be in the `PATH` of your desktop for this. Otherwise the menu does not show the program, and `.hbl` files open
in another one.

On Windows the window enters itself as the program for `.hbl` files when it starts, unless another one has them.

`build/release/bin/hobel` is the command line, which is also the MCP server.

Parts can be left out with an option in the first command, for example `-DHOBEL_MCP=OFF`. Drawing, files, geometry and
the command line are always there.

| Option | Default | |
|---|---|---|
| `HOBEL_QT6` | `ON` | The window. Without it QtWidgets is not needed. |
| `HOBEL_TTAT` | `OFF` | Reserved for another interface. |
| `HOBEL_MCP` | `ON` | The MCP server. |
| `HOBEL_CAM` | `ON` | Toolpaths. There are none yet, so this and the next two change nothing so far. |
| `HOBEL_CAM_2D` | `ON` | Toolpaths for milling and cutting in 2D. |
| `HOBEL_CAM_LASER` | `ON` | Toolpaths for lasers. |
| `HOBEL_CAM_3D` | `OFF` | Reserved for toolpaths in 3D. |

The preset `drawing` is for development without toolpaths and the MCP server.

To build for development and run the tests, use the preset `dev`, then
`ctest --preset dev`. The tests also run with Lithuanian number formats and fail without the locale
`lt_LT.UTF-8`. Some are skipped without Ghostscript or the fonts Noto Sans and DejaVu Sans.

Some imports need another program, which is called if it is installed: Ghostscript for EPS, LibreDWG for DWG, and
cdr2xhtml from libcdr or Inkscape for CDR.

So far it was only built with GCC 15 and Qt 6.11 on Linux. Warnings are errors, so another compiler may stop at one.
Windows and macOS are planned, but the program has not been built there yet. The tests are always built too, which takes
most of the time.

## Documentation

- [Command line](docs/command-line.md)
- [All commands](docs/commands.md)
- [MCP server for agents](docs/mcp.md)
- [The .hbl file format](docs/hbl-format.md)
- [Protocol between the programs](docs/protocol.md)

## Licence

[EUPL-1.2](LICENSE). The only library used is Qt.
