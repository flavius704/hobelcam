# HobelCAM project archive 1.0

M0-03 proposal for review by A and approval by the owner, including the
file portion of decision 001. This specifies native projects. Importing
arbitrary SVG is a different operation.

## Container and ownership

One single-disk ZIP, case-sensitive UTF-8 entry names (bit 11), no directory
entries. Write classic ZIP, method 0 (stored), sizes and CRC-32 in local
headers, no extra fields, descriptors, encryption or comments. Order as
below, iterating sheets in project order. Write the DOS date and time
1980-01-01 00:00:00 in both local and central headers for every entry,
without timezone conversion. Readers also accept method 8
(raw DEFLATE) except for mimetype. Byte identity means **uncompressed
entry bytes and names**. ZIP metadata and compression are excluded.

| Entry | Authoritative content |
| --- | --- |
| mimetype | First local header at offset zero. Exact ASCII `application/x-hobelcam`, no newline |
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
   replace arcs with rise c|b|/2 below 0.000000001 mm (decision 001,
   kFlatArc) by L and omit their bulges. On input report that conversion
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
| text | text, family, style, weight, italic, em, x, y | Three Unicode strings, integer weight 1–1000, boolean italic, positive em size and baseline anchor |

Read by name. Apply the same duplicate-key and unknown-member preservation
rules as in JSON entries, including when a known parameter changes. Minor
versions can add optional fields. For example, an older reader keeps an
unrecognized text spacing field and the stored outline on load and on
moving the object. If a requested edit requires regenerating an outline
with unsupported parameters, refuse that edit with a diagnostic. Explicit
conversion to an ordinary path still uses the stored outline.

Rectangles have positive width and height. Text uses a left baseline anchor,
LF between lines, advancing down by 1.2 em. Parameters own future edits.
The stored path owns present geometry even on machines without the font.
Keep it until an explicit edit regenerates it. Report missing fonts on
editing and require a replacement choice. Node conversion removes both
live attributes and retains the path. Do not regenerate on load. Store
circles as arcs and approximate noncircular ellipses within the shared
curve tolerance (currently 0.001 mm in sheet space).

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
      <path id="v4" d="M 70 10 L 72 10 L 72 18 L 70 18 L 70 10 Z" h:kind="text" h:params="{&quot;text&quot;:&quot;I&quot;,&quot;family&quot;:&quot;Example&quot;,&quot;style&quot;:&quot;Regular&quot;,&quot;weight&quot;:400,&quot;italic&quot;:false,&quot;em&quot;:10,&quot;x&quot;:70,&quot;y&quot;:10,&quot;matrix&quot;:[1,0,0,1,0,0]}"/>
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
the affected entry or object, measured size and allowed size. Dry runs
perform the same check. While writing the temporary archive, independently
enforce the limits on actual output, including the final ZIP directory.
Validate structure, required entries, number ranges and encoding before
replacement. On failure discard the temporary file, report the specific
limit or invalid field and leave the destination untouched. A compressed
input may fit the read budgets but exceed the stored ZIP budget. If so,
offer read-only access and report why it cannot be resaved.

- Maximum 512 MiB archive, 4096 entries, 128 MiB per expanded entry,
  512 MiB total expanded including extensions, 8 MiB per JSON entry,
  64 KiB manifest. Enforce while streaming as well as on declarations.
  Use checked ranges, reject overlaps, duplicate names, inconsistent
  local/central headers, CRC or size mismatch, trailing compressed data,
  unsupported flags and ZIP64. Never extract entries onto the filesystem.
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
