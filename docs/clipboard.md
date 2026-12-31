# Vectors on the clipboard

Copy, Cut and Paste use SVG. The same document is offered as `image/svg+xml` and as plain text, so
it can go through a text editor or a chat message. The commands behind them are `svg.copy`,
`svg.cut` and `svg.paste`, see [commands.md](commands.md).

## What HobelCAM writes

The document looks like `vectors.svg` in a project file, see [hbl-format.md](hbl-format.md). It has
only the chosen objects and the layers they are on. The coordinates are millimetres here too, but
there is no `viewBox`. The outer group has `scale(3.7795275590551181)` in front instead, the pixels
of SVG in a millimetre. Inkscape does not look at the `viewBox` of what it pastes, and 80 mm would
become 21 mm there. A few attributes are added. They are not part of
the project file:

| Attribute | On | Meaning |
|---|---|---|
| `inkscape:groupmode="layer"`, `inkscape:label` | layers | Other programs show a layer with its name |
| `h:layer` | layers | Name, colour and other settings, as in `sheet.json` |
| `h:group="1"` | groups | This is a group of ours |
| `h:check` | live shapes and texts | Checksum of the path and its parameters |

## What HobelCAM reads

- Its own SVG keeps everything exactly: places, live shapes, texts, groups.
- Any other SVG goes through the normal import, with the same limits.
- If another program changed a live shape or text, the path is right and the parameters are not. It
  arrives as an ordinary path, and HobelCAM says so. The same happens if there is a transform around
  it that HobelCAM never writes.
- If the font of a text is missing, the outline and the parameters are kept.
- Damaged or incomplete SVG is refused. Nothing changes.

Inkscape puts everything it copies into a group with a transform, also what nobody changed. So
shapes and texts that went through Inkscape arrive as ordinary paths. They are placed relative to
the corner of Inkscape's page.
