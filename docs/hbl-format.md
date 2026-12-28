# HobelCAM project archive 1.0

Approved by the owner on 2026-12-22, including how arcs are kept. This specifies
native projects. Importing arbitrary SVG is a different operation.

## Container and ownership

A project is one single-disk ZIP archive with case-sensitive UTF-8 entry names.
**Byte identity** below means uncompressed entry bytes and names. ZIP metadata and
compression are excluded.

**Writers** write classic ZIP, method 0 (stored), names marked as UTF-8 (bit 11),
sizes and CRC-32 in the local headers. They write no directory entries, extra
fields, data descriptors, encryption or comments. Entries come in the order of
the table, iterating sheets in project order, so mimetype is the first local
header, at offset zero. The DOS date and time are 1980-01-01 00:00:00 in both
headers of every entry, without timezone conversion.

**Readers** also open an archive that another program has unpacked and packed
again. They accept

- method 8 (raw DEFLATE) for any entry, mimetype included
- entries in any order, mimetype anywhere
- directory entries: empty, with a name ending in "/". Without that slash they are
  checked like other names. They count as entries, and are then dropped
- names that all start with `./`, as some programs write them. One leading `./` is
  removed from every name before any other check, duplicates included. If only some
  names start with it, refuse. The directory entry `./` itself is dropped first and
  does not count for this
- extra fields and comments in either header, ignored and not kept, except a ZIP64
  field (0x0001), which is refused in either header
- the general purpose flag bits 1 and 2 (a hint about the compression level, ignored),
  3 and 11. Any other bit that is set in either header is refused
- data descriptors (bit 3). The central directory gives sizes and CRC-32. The
  local fields and the descriptor are then not read
- unused bytes between entries, and between the last one and the central directory. The
  first entry must start at offset zero.

Readers work from the central directory. Take the last end record whose comment
ends exactly at the end of the file. The central directory must end where that
record starts, and hold exactly as many entries as the record says. If not, refuse
the file and try no earlier record, so that all readers see the same entries. Each local header must lie where the directory says and agree in name,
method and encryption flag, and without bit 3 also in sizes and CRC-32. Names
without bit 11 must be ASCII. A missing mimetype, other mimetype content, any
other method, encryption, several disks and ZIP64 are refused. All of "Shared read
and write limits" applies unchanged. Entries other programs add, such as
`__MACOSX/` or `.DS_Store`, are opaque extensions like any unknown entry. The next
save writes the archive by the writer rules.

| Entry | Authoritative content |
| --- | --- |
| mimetype | Exact ASCII `application/x-hobelcam`, no newline |
| manifest.json | Integer major and minor, writer name and version |
| project.json | Name, display units, default size, sheet order, next unused ids |
| sheets/S/sheet.json | Sheet identity S, name, size, active layer and ordered layer properties |
| sheets/S/vectors.svg | Layer membership by reference, object hierarchy, drawing order, geometry, live parameters and text |
| preview.png | Optional derived thumbnail only. Never used to reconstruct the project |
| Remaining entries | Opaque extensions in UTF-8 byte name order, including reserved tools.json and sheets/S/toolpaths.json |

No selection, journal, undo stack, open file path or socket state. Lengths
are always binary64 mm, independent of display units. All numbers finite.
Dimensions positive, at most 1,000,000 mm. Stored coordinates and live shape dimensions
at most 1,000,000,000 mm in magnitude. Derived SVG arc radii may reach
2 × 10^27 mm. For example, a 2500 mm chord with a 0.00001 mm rise needs
about 7.8 × 10^10 mm. The limit covers c²/(8s) + s/2 for the maximum
chord and minimum rise s below. Ids are s (sheet), l (layer) or v (object,
including groups) plus a positive decimal integer without leading zeros.
Unique across the project. Each next counter exceeds all assigned suffixes,
including deletions and undone creations. Never roll it back with undo.
Integers are at most 9007199254740991, refuse creation on exhaustion.

## JSON and text conventions

Use the example below as the schema. Every displayed member is required
with that type. No nulls in known fields. major = 1, minor = 0 for new files. writer and
version are nonempty strings. units is "mm" or "in". size is [width,height].
sheets lists at least one id, each once. Its order is tab order.
The directory component S must equal sheet.id. layers is nonempty, ordered
bottom to top. active refers to one of them. colour is uppercase sRGB
#RRGGBB. visible and locked are independent booleans. Names are Unicode
strings, no normalization, no NUL. References must resolve in their scope.

Write UTF-8 without BOM, one final LF per JSON or SVG file. JSON is compact,
keys in the order shown, then unknown keys in UTF-8 byte order. Reject
duplicate keys and unpaired surrogates. Escape quote and backslash with
backslash. Write U+0000 through U+001F, U+FFFE and U+FFFF as lowercase
four-digit JSON Unicode escapes, including `\ufffe` and `\uffff`. Do not
otherwise escape Unicode. Apply these rules to keys and values, including
the JSON in h:params, **before** XML escaping. The two noncharacters are
[forbidden in XML 1.0](https://www.w3.org/TR/xml/#charsets) even as numeric
XML references. Keep project, sheet and layer names in JSON. Reject a
non-JSON XML field containing any forbidden character.

Print all geometry numbers with the shortest round-trip
`std::to_chars` overload without format or precision, negative zero as 0.
Use plain decimal integers for counts and ids. Parse with locale-independent
conversion, rejecting overflow. No thousands separators.

## Native SVG

Write XML 1.0, no declaration, double quotes, one space between attributes,
two spaces per indentation level, one element start or end per line, empty
paths and empty groups self-closing with no space before />. Attribute
order and spelling follow the example. Escape ampersand, less than and
double quote as named XML entities, tab, LF, CR as &#9; &#10; &#13;.
No style sheets, executable content, resources, DTD, custom entities,
processing instructions, external resolution or other transforms.

1. Root namespaces are SVG and h = urn:hobelcam:1. Root width and height in
   mm and viewBox mirror sheet size W,H. Single wrapper transform
   `translate(0 H) scale(1 -1)`, fill none and stroke-width 0.1. Use real
   bottom-left coordinates in every path. Do not apply the flip on read.
2. Exactly one direct wrapper child g per layer in sheet order with
   id and stroke. Append display="none" for hidden layers. Regenerate
   dimensions, wrapper, layer order, colour and visibility from JSON.
   Reject missing, duplicate or unlisted layer ids. Nested g has only a v
   id and one or more objects. Sibling order within a layer or group is
   back to front. Groups inherit the containing layer.
3. One path per leaf, id then d, optional h:bulges, then optional h:kind
   and h:params. No kind means an ordinary path. One or more contours
   start with M x y, followed by one or more explicit absolute commands
   L x y, C x1 y1 x2 y2 x y or A r r 0 large sweep x y. Separate all
   tokens by one space. End closed contours at the start point explicitly,
   then Z. A Z with a missing closing line on input adds that line.
   Without Z leave open even when endpoints coincide. Preserve contour
   direction, segment boundaries and starting points. Use even-odd nesting.
4. h:bulges contains one signed number per A, in traversal order with
   single spaces, absent if none. b = tan(signed sweep / 4) using radians,
   positive CCW in model space. Split generated turns above 180 degrees,
   including imported major arcs. Full circles use two semicircles.
   For endpoints with differences dx,dy compute in this order in binary64
   (nearest even, no contraction)
   `c = sqrt(dx*dx + dy*dy)`, `r = (c * (1 + b*b)) / (4 * abs(b))`.
   Require c and r positive and finite, 0 < |b| ≤ 1. Before writing,
   replace arcs with rise c|b|/2 below 0.000000001 mm (kFlatArc in
   src/geom/tolerance.h) by L and omit their bulges. On input report that conversion
   as a repair for a non-native arc. For each remaining arc large = 0,
   sweep = 1 for positive b, 0 for negative. Flags are before the Y flip.
   For matching canonical radii and flag tokens, use endpoints and b
   directly. Never rederive a matching b from rounded radii.
5. On missing, invalid, wrong-count or inconsistent bulges ignore the
   entire attribute and report the repair. For each circular A apply the
   [SVG radii correction](https://www.w3.org/TR/SVG2/implnote.html#ArcCorrectionOutOfRangeRadii)
   with R = max(r,c/2). The minor bulge magnitude is
   `(c/2)/(R + sqrt((R-c/2)*(R+c/2)))`. Use the reciprocal for large,
   sign from sweep, then split major turns. Reject coincident endpoints,
   nonpositive or unequal radii, invalid flags and unsupported drawing
   syntax. Offer separate SVG import for external edits outside this subset.

### Parametric leaves

h:params is a compact JSON **object** in an XML attribute. Emit the
required members in the order shown for that kind, then the required
`matrix`, then any unknown members in UTF-8 byte order. The matrix is a
six-number array [a,b,c,d,e,f] mapping local points to (ax+cy+e,bx+dy+f),
finite and invertible. The path is already in sheet space. Never apply
the matrix to it again. Local angles are CCW degrees from +X. Unless
specified otherwise, fields are numbers.

| h:kind | Required members before matrix | Meaning |
| --- | --- | --- |
| rectangle | x, y, width, height, radius | Lower-left corner and dimensions. Corner radius from 0 to half the smaller dimension |
| ellipse | cx, cy, rx, ry | Centre and positive radii |
| polygon | cx, cy, radius, vertices, angle | Centre, positive radius, integer count 3–10000, angle to first vertex |
| star | cx, cy, outer, inner, tips, angle | Centre, outer > inner > 0, integer count 3–10000, angle to first outer tip. Alternate equally spaced tips and valleys |
| text | text, family, style, weight, italic, em, align, letter_spacing, line_spacing, x, y | See "Text" |
| curvetext | text, family, style, weight, italic, em, align, letter_spacing, curve, offset, side, distance | See "Text along a curve" |

Read by name. Apply the same duplicate-key and unknown-member preservation
rules as in JSON entries. Minor versions can add optional fields, values of a choice such as align, and new kinds.
Every kind of every 1.x version has `matrix` with the meaning above.

**Unknown kinds.** A reader keeps a leaf whose h:kind it does not know, or whose
known kind has a member or value it does not know, with its stored path and
all attributes. It reports this once when opening. For such an object it

- allows moving, rotating, scaling and every other transform. The path and
  `matrix` change, every other member keeps its bytes. If an unknown kind has no
  valid matrix, refuse the transform
- allows deleting, copying, grouping, ordering and moving to another layer
- allows conversion to an ordinary path, which removes h:kind and h:params
- lets commands read its path like that of any object, for measuring or export
- refuses changes to its parameters, also to those it knows, since an unknown
  member may shape the outline too, and node edits before conversion,
  with the code `unknown_kind` and a hint that names conversion.

This does not depend on the minor version in the manifest. A known kind that lacks a
required member, or has a member of the wrong type or outside its range, is
invalid data instead.

Rectangles have positive width and height. Parameters own future edits.
The stored path owns present geometry even on machines without the font.
Keep it until an explicit edit regenerates it. Report missing fonts on
editing and require a replacement choice. Node conversion removes both
live attributes and retains the path. Do not regenerate on load. Store
circles as arcs and approximate noncircular ellipses within the shared
curve tolerance (currently 0.001 mm in sheet space).

### Text

| Member | Meaning |
| --- | --- |
| text | Unicode string, LF between lines, no CR |
| family, style | Unicode strings, family not empty. A style that is not empty wins over weight and italic, which then only choose a replacement if the font lacks it. An empty style leaves the choice to them |
| weight, italic | Integer 1–1000, boolean |
| em | Size of the em square in mm, positive |
| align | `"left"`, `"center"` or `"right"` |
| letter_spacing | Extra distance between neighbouring letters as a multiple of em, −1 to 10. 0 is the font's own spacing |
| line_spacing | Distance from one baseline to the next as a multiple of em, above 0, at most 10. New text has 1.2 |
| x, y | Anchor, see below |

A letter is what the font sets as one unit, with its accents. Spaces are letters too.
**Ligatures:** with letter_spacing 0 the font's own are used, as for "fi", and each counts
as one letter. With any other letter_spacing the font features `liga` and `clig` are off,
so that "f" and "i" are two letters with the space between them. Forms that the script
needs stay one letter, such as lam with alef in Arabic (`rlig`) or conjuncts in Indic
scripts.
This holds for text along a curve too.

A letter's **advance** is the width the font gives it, kerning included. A line's letters
follow each other by their advances, with letter_spacing × em added between two letters,
not after the last. Their order is the one in which they stand from left to right, also
where writing directions are mixed. Characters that only say how their neighbours are set
and have no width, such as a soft hyphen inside a line or a zero-width joiner, are not
letters here and get no space of their own. The **width** of a line is the length of the
range that covers the advances of all its letters. Drawn shapes may reach slightly beyond
it. Text without any outline, such as spaces alone, is refused, since an object cannot
be empty.

y is the baseline of the first line. Line k, counted from 0, has its baseline at
y − k × line_spacing × em. x is, for every line by itself:

- left: the left end of its width
- center: the middle of its width
- right: the right end of its width.

Left and right are positions, also for scripts written from right to left.
All lengths and positions are local, before `matrix`.

### Text along a curve

One line of text whose letters stand along a contour. text, family, style, weight,
italic, em, align and letter_spacing are as for "text", but text has no LF.
There is no x, y or line_spacing.

| Member | Meaning |
| --- | --- |
| curve | Object with `d` and, if there are arcs, `bulges` |
| offset | Start offset along the curve in mm, any sign |
| side | `"left"` or `"right"` of the curve, seen along its direction |
| distance | From the curve to the baseline in mm. Positive away from the curve on the chosen side, negative across it |

curve holds exactly one contour in local coordinates, Y up. `d` and `bulges` have
the spelling and rules of the path attributes d and h:bulges in points 3 to 5
above, so arcs stay exact and closed contours end in Z. Its length must be
positive. It is a copy: no link to the object it came from is stored, and changing or
deleting that object does not change the text. The copy has the same shape but not always
the same segments: those of zero length are left out, and an arc above a half circle
becomes two halves. If the text has a `matrix`, the curve goes through its inverse on the
way in. A matrix that mirrors therefore swaps the sides: `side` is meant in local
coordinates, and on the sheet the letters stand on the other one. Its segments count towards the
segment total, and all of it towards the 1 MiB for h:params.

**Reading curve.** For side left this is the contour as stored. For side right it
is the contour reversed, from the end of an open contour or the start point of a
closed one. Letters always stand on the left of the reading curve and read along it,
so text is never mirrored, and changing side turns it round to the other side. offset
is measured along the reading curve.

Let L be the length of the reading curve and W the width of the line. The text covers
the arc lengths from B to B + W:

| align | B on an open curve | B on a closed curve |
| --- | --- | --- |
| left | offset | offset |
| center | L/2 + offset − W/2 | offset − W/2 |
| right | L + offset − W | offset − W |

So with offset 0, text on an open curve starts at its start, sits in its middle or
ends at its end. On a closed curve it starts, is centred or ends at the start point.
Positions on a closed curve wrap round at L.

**Letters** are rotated, not bent. With m the arc length at the midpoint of a letter's
advance, P the point there, T the unit direction of the reading curve and N the
direction 90 degrees to its left, the letter's baseline lies along T and the
midpoint of its advance on P + distance × N. T is the direction in which the reading
curve leaves P, at the end of an open curve the one in which it arrives. So at a corner
the segment that starts there decides, and where a cubic's derivative is zero T is
the limit along the curve. Segments of zero length are skipped. distance
does not change the spacing along the curve, so letters outside a circle spread out.

**Text that does not fit** is refused with the code `text_too_long`, and no letter is
ever left out. On an open curve that is when B is below 0 or B + W above L, on a closed
curve when W is above L, since the text would overlap its own start. Both allow
the shared length tolerance (kLength). The error gives W as width, L as length and, on
an open curve, how far the text reaches beyond each end of the reading curve as before
and after, 0 where it does not. Like all of this section these are local lengths,
before `matrix`.

The stored outline is authoritative, as for "text". These rules apply when the text or a
parameter is edited, never on load. A file whose text does not fit by them
still opens and shows the stored outline.

The rule for unknown kinds covers an unknown value of `side`, but not the spelling of
`curve`. A `d` that breaks points 3 to 5 is invalid data, and the file is refused, even if
`side` is unknown too. Wrong `bulges` are ignored as in point 5. A later version that needs
another spelling must therefore use another member or kind.

An example of h:params before XML escaping, for text over a half circle:

```json
{"text":"HOBEL","family":"Example","style":"Regular","weight":400,"italic":false,"em":10,"align":"center","letter_spacing":0,"curve":{"d":"M 0 0 A 50 50 0 0 0 100 0","bulges":"-1"},"offset":0,"side":"left","distance":2,"matrix":[1,0,0,1,0,0]}
```

## Reserved for toolpaths

Stage 2 owns tools.json and sheets/S/toolpaths.json. Version 1.0 keeps them as opaque
entries. One rule is fixed now, because programs without toolpaths will edit such files:

- Every toolpath stores the ids of its source objects in order and a
  fingerprint of their geometry. It is the lowercase hex SHA-256 of these
  bytes: for each source object, and for a group each path in it in document
  order, the d value, LF, the h:bulges value or nothing, LF, both in the canonical
  spelling of this document.
- On opening and after each edit, a toolpath whose source is missing or gives another
  fingerprint is marked outdated. It stays in the file and visible, but
  cannot be exported, by any client or option, until it is recalculated.

An older program that moves a source object keeps the toolpath's bytes, and the next
program with toolpaths then finds the mismatch.

## Complete example

All five entries of a new project, no preview. The mimetype is the exact
22 bytes specified above. The group contains a rounded end and a rectangle.
The simplified example font draws I as a single upright.

`manifest.json`

```json
{"major":1,"minor":0,"writer":"HobelCAM","version":"0.1.0"}
```

`project.json`

```json
{"name":"Sample","units":"mm","size":[100,60],"sheets":["s1"],"next":{"s":2,"l":2,"v":5}}
```

`sheets/s1/sheet.json`

```json
{"id":"s1","name":"Front","size":[100,60],"active":"l1","layers":[{"id":"l1","name":"Cut","colour":"#704020","visible":true,"locked":false}]}
```

`sheets/s1/vectors.svg`

```xml
<svg xmlns="http://www.w3.org/2000/svg" xmlns:h="urn:hobelcam:1" width="100mm" height="60mm" viewBox="0 0 100 60">
  <g transform="translate(0 60) scale(1 -1)" fill="none" stroke-width="0.1">
    <g id="l1" stroke="#704020">
      <g id="v1">
        <path id="v2" d="M 10 10 L 30 10 A 5 5 0 0 1 30 20 L 10 20 L 10 10 Z" h:bulges="1"/>
        <path id="v3" d="M 40 10 L 60 10 L 60 20 L 40 20 L 40 10 Z" h:kind="rectangle" h:params="{&quot;x&quot;:40,&quot;y&quot;:10,&quot;width&quot;:20,&quot;height&quot;:10,&quot;radius&quot;:0,&quot;matrix&quot;:[1,0,0,1,0,0]}"/>
      </g>
      <path id="v4" d="M 70 10 L 72 10 L 72 18 L 70 18 L 70 10 Z" h:kind="text" h:params="{&quot;text&quot;:&quot;I&quot;,&quot;family&quot;:&quot;Example&quot;,&quot;style&quot;:&quot;Regular&quot;,&quot;weight&quot;:400,&quot;italic&quot;:false,&quot;em&quot;:10,&quot;align&quot;:&quot;left&quot;,&quot;letter_spacing&quot;:0,&quot;line_spacing&quot;:1.2,&quot;x&quot;:70,&quot;y&quot;:10,&quot;matrix&quot;:[1,0,0,1,0,0]}"/>
    </g>
  </g>
</svg>
```

## Compatibility, preservation and saving

Validate the container and manifest first. A newer major opens read-only,
show only understood metadata and a bounded preview if possible. No
overwrite or lossy save-as. Keep newer minor versions and opaque entries
byte-for-byte as uncompressed data. Carry unknown JSON members (including
raw value tokens) and XML attributes with their owning node, identified by
id or stable root/wrapper position. Preserve namespace bindings, expanded
names and values, including on moves. Emit extra namespace declarations
by prefix then extra attributes by namespace URI and local name, after
known attributes. Never interpret unknown attributes as actions. Deleting
a node deletes its attached properties. Never silently drop opaque entries
on deletion. Refuse collisions, unsupported structure or irreconcilable
bindings with a diagnostic and read-only access.

Retain validated original entry bytes for unchanged entries. Thus even a
different writer version, optional thumbnail, opaque extension or original
number spelling survives a no-edit save. On edit update writer metadata,
rebuild only affected entries and drop an obsolete preview unless refreshed.
JSON uses ordered fields and round-tripping scalars. SVG preserves original
endpoints, controls, bulges, text outlines and the matrix without geometric
reconstruction. Unchanged native output must also reserialize identically
from those fields under the same writer. Explicit repairs of non-native
input are edits and must be reported. Stage in the destination directory,
check every write and flush to stable storage, then atomically replace
the destination and sync the directory where supported. On failure report
the stage, keep the old file until replacement and retain recovery data.

Before replacing, compare the file on disk with the one last opened or saved, by the
SHA-256 of all its bytes. If it differs, is missing or cannot be read, refuse with
`file_changed` unless overwriting was asked for explicitly. Do this after staging,
right before the replacement. A project that has never been saved, or is saved under
another path, has no file to compare with. Its destination must not exist, or is refused
the same way with `already_exists`. The recovery data records the path and the new hash
with every save, before the replacement, and confirms it afterwards. The protocol's "Saving"
section has the details.

## Shared read and write limits

All limits apply simultaneously, including on newly created projects.
Count bytes in the final UTF-8 representation after escaping. For XML
attributes count the bytes inside the quotes. Apply the embedded JSON
limits to the decoded h:params too. Include indentation, newlines,
preserved extensions and preview bytes in the relevant entry totals.
The archive limit includes all ZIP headers and the central directory.
One MiB is 1048576 bytes and one KiB is 1024 bytes.

A segment count alone cannot predict the serialized size. For one open
contour with `M 0 0` and repeated 93-byte cubic commands including their
leading space, the 16 MiB d limit permits 180400 such commands. The next
one exceeds the limit, even with no other objects. Multiple smaller paths
still share the 128 MiB sheet SVG budget. Four million segments is a
project-wide ceiling across sheets, attainable only where the other limits
also fit. Do not silently split an object or discard precision to fit.

Before committing a document change, check the candidate against the same
limits using the writer's exact byte counts (cached unchanged sizes plus
recounted affected entries). This includes any implicit closing segments
or arc splits. Refuse an unrepresentable change atomically with `limit`,
the affected entry or object, measured size and allowed size (measured, allowed). Dry runs
perform the same check. While writing the temporary archive, independently
enforce the limits on actual output, including the final ZIP directory.
Validate structure, required entries, number ranges and encoding before
replacement. On failure discard the temporary file, report the specific
limit or invalid field and leave the destination untouched.

Only the result of the check is fixed, not how it is computed. In shortest spelling a
binary64 number has at most 24 characters, which gives an upper bound for each segment
without printing it. Where such a bound fits all limits, the exact count can be skipped,
and nothing is accepted or refused differently. A compressed
input may fit the read budgets but exceed the stored ZIP budget. If so,
offer read-only access and report why it cannot be resaved.

- Maximum 512 MiB archive, 4096 entries, 128 MiB per expanded entry,
  512 MiB total expanded including extensions, 8 MiB per JSON entry,
  64 KiB manifest. Enforce while streaming as well as on declarations.
  Use checked ranges, reject overlaps, duplicate names, inconsistent
  local/central headers, CRC or size mismatch, trailing compressed data,
  the flags refused above and ZIP64. Never extract entries onto the filesystem.
- Names at most 512 UTF-8 bytes and 16 components. Reject absolute paths,
  backslashes, colons, any `..` substring, empty or dot components, controls,
  links and special files. Require regular file contents.
- JSON and XML depth at most 64 each, group nesting 32. Maximum 128
  attributes per element, 16 MiB per string or attribute, 1 MiB per
  h:params, 64 bytes per number. Maximum 1024 sheets, 65536 layers,
  1,000,000 objects and 4,000,000 segments total. Count before allocating.
  Preview at most 8 MiB and 2048 × 2048 pixels. Ignore invalid image data
  with a warning and preserve the original bytes.
- On invalid required data or exhausted limits fail the open atomically.
  Report a stable code, entry and location if known. No partial project,
  no overwriting the source and no resolving references outside the archive.

## Tests and benchmark

The tasks that build the reader and the writer include:

1. A project with an unknown h:kind and a newer minor version: open and save without an
   edit gives identical bytes. Moving, deleting and converting it work, moving keeps all
   other members, and a parameter edit is refused with `unknown_kind`.
   The same with an unknown align value.
2. The complete example packed again by at least Info-ZIP, 7-Zip, Python's zipfile,
   libarchive, macOS Finder and Windows Explorer, compressed and stored, plus
   hand-made archives for each reader rule. Each opens to the same project, and a save
   gives every entry of the original with the same bytes. Entries the program added, such
   as `__MACOSX/` or `META-INF/MANIFEST.MF`, are kept. Every program and version
   used is written down, and those that could not be tested. Hostile archives are still refused.
3. Text and curvetext in every alignment, on open and closed curves with arcs, on both
   sides: save, load and save gives identical bytes, and arcs in the curve stay arcs.
   Also a letter at the start of a cubic whose first control point is its start point.
4. tools.json and toolpaths.json survive an edit byte for byte.
5. A save over a file that another program changed is refused and leaves it alone.
6. **Benchmark:** move all objects of a sheet with 50,000 segments, lines, arcs and
   cubics mixed, once as one object and once as 5,000. Target: 50 ms from sending the
   command to the window showing the result, in a release build, with the size check
   listed separately. Until there is a window, measure to the last view frame sent by the
   host. If it misses, use the upper bound above, measure again and report both.
