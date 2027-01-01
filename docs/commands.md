# Command reference

Generated from the command registry. Do not edit.

Names are those of the protocol. On the command line, `corner_radius` becomes `--corner-radius`.

"At most", "at least" and "up to" include the number, "below", "above", "shorter" and the like do not: see [limits.md](limits.md).

Every command that changes the document returns `revision`, `created`, `changed` and `deleted`, and also takes these arguments. In a batch they go with the whole batch. Lists of ids that are too long for one answer are cut short, and `ids_total` says how many there are, `vanished_total` and `gone_total` for those lists. `result.ids` gives all that were created, changed and deleted. An object that stayed as it was is in none of those, and the rest of `vanished` cannot be asked for.

| Argument | Meaning |
| --- | --- |
| `dry_run` | Report what would change without changing it. |
| `if_revision` | Refuse the command if the document is no longer at this revision. |
| `unchanged_since` | Refuse the command if another client changed what the other unchanged_ arguments name after this revision. Needs at least one of them. |
| `unchanged_ids` | Objects, or layers for their properties. |
| `unchanged_contents` | Layers, for all objects on them. |
| `unchanged_selection` | A generation of the GUI selection, for all objects in it. |

## arrange

### arrange.convert-to-path

Turn live shapes and text into ordinary paths.

```
hobel arrange convert-to-path <project.hbl>
```

Each keeps the contours it has now and loses its parameters, so it can be node edited, and a text no longer needs its font. Paths stay as they are. Refused with locked if an object is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |

| Result | Type | Notes | |
|---|---|---|---|
| `converted` | integer |  | How many live shapes and texts, groups' included. |

Changes the document. One undo step.

### arrange.copy

Copy objects.

```
hobel arrange copy <project.hbl>
```

Copies get new ids at every depth. Without to, a copy goes directly above its original, which must not be on a locked layer; with to, the copies go on top of that layer in document order, and it must not be locked. Refused with out_of_range if a moved copy would end beyond 1e9 mm, or if the project would hold more than 1,000,000 objects or 4,000,000 segments.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `by` | x,y | mm | Move the copies this far. |
| `to` | id |  | A layer to put the copies on top of, instead of each directly above its original. |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | can be repeated | The new top-level objects, in document order. |

Changes the document. One undo step.

### arrange.delete

Delete objects.

```
hobel arrange delete <project.hbl>
```

Refused with locked if an object is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |

| Result | Type | Notes | |
|---|---|---|---|
| `removed` | integer |  | How many top-level objects went. |

Changes the document. One undo step.

### arrange.group

Make one group of objects.

```
hobel arrange group <project.hbl>
```

The objects keep their order inside the group, and the group goes where the topmost of them was. Refused with other_layer if they are on different layers, with not_found if the selector names none, with locked if their layer is locked, and with out_of_range if groups would be nested more than 32 deep.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id |  | The new group. |

Changes the document. One undo step.

### arrange.reorder

Move objects in front of or behind others on their layer.

```
hobel arrange reorder <project.hbl>
```

Each layer's objects are ordered on their own and keep their order among themselves. up and down pass one object that is not chosen, whether or not the two overlap, and one that has none to pass stays. Refused with locked if an object is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `to` | front\|up\|down\|back | required | The front or the back of the layer, or one place up or down. |

| Result | Type | Notes | |
|---|---|---|---|
| `moved` | integer | required | How many top-level objects changed their place. |

Changes the document. One undo step.

### arrange.ungroup

Put the objects of groups back on their layer.

```
hobel arrange ungroup <project.hbl>
```

Each group's objects take its place, in their order. Groups inside it stay groups. Refused with not_a_group if an object is not a group, and with locked if one is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | can be repeated | The objects that were in the groups. |

Changes the document. One undo step.

## boolean

### boolean.intersect

Keep only the area that all the objects have in common.

```
hobel boolean intersect <project.hbl>
```

Needs two objects or more, and a group counts as one. The result takes the id and the place of the lowest object, and the others go. Refused with nothing_left if they have no area in common, and otherwise as boolean.union.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The path they became. |

Changes the document. One undo step.

### boolean.subtract

Cut the area of some objects out of others.

```
hobel boolean subtract <project.hbl>
```

Each object keeps its id and its place, and groups stay groups. One the cutters do not reach stays as it is. The cutters are removed unless keep_cutters is given; then they may be on a locked layer. Refused with open_contour if a contour is open, with other_sheet if the objects are on several sheets, and with locked if something would change on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `cutters` | selector | required | The objects whose area is taken away. |
| `keep_cutters` | true\|false | default false | Leave the cutters where they are. |

| Result | Type | Notes | |
|---|---|---|---|
| `cut` | integer | required | How many top-level objects lost only a part. |
| `removed` | integer | required | How many others went, with nothing left. |

Changes the document. One undo step.

### boolean.union

Merge objects into one path that covers what any of them covers.

```
hobel boolean union <project.hbl>
```

The result takes the id and the place of the lowest object, and the others go. It is an ordinary path; edges that nothing cuts stay as they were, arcs included. Overlaps inside one object are filled as they are drawn, even-odd. A group counts as everything in it. Refused with open_contour if a contour is open, with other_sheet if the objects are on several sheets, with nothing_left if they cover no area, and with locked if one is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The path they became. |

Changes the document. One undo step.

## corner

### corner.chamfer

Cut corners off with a line.

```
hobel corner chamfer <project.hbl>
```

Corners that point outwards and inwards are treated alike. Without at or segments, a corner that turns by less than about 0.06 degrees is left alone: smooth joins whose numbers were rounded look like that. Each point in at has to be within 0.01 mm of a corner, or the command is refused with not_found. It means every corner that is so near, also of several contours; segments can tell them apart. Objects keep their ids; one that changes becomes an ordinary path, and one without a corner to change stays as it is. Refused with locked if an object is on a locked layer. The reasons for a skipped corner: no_corner, edge_too_short, cuts_contour (the cut would meet another part of the contour). Also cuts_contour: in a closed contour, another part passes through the corner that would be cut off, or its two edges cross there.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `distance` | number | required, mm, above 1e-06 | From the corner to the cut, straight, on both edges. |
| `at` | x,y | mm, at least 1 and at most 1024 items | Only the corners at these points, instead of every corner. |
| `segments` | integer | at least 0, at least 1 and at most 1024 items | Instead of at: only the corners where these segments of the one object start, counted from 0 as query.segments lists them. |

| Result | Type | Notes | |
|---|---|---|---|
| `treated` | integer | required | How many corners changed. |
| `skipped` | object | required, can be repeated | Corners left as they were, each with object, at and reason, at most 1024. |
| `skipped_total` | integer | required | How many were left as they were. |

Changes the document. One undo step.

### corner.dogbone

Cut corners out so that a round cutter leaves room for a square part.

```
hobel corner dogbone <project.hbl>
```

Only corners the cutter cannot reach are cut: seen from its side, those that point away from it. The cutter's centre moves along the bisector until its edge touches the corner. With side nesting, the contours of all the objects on a sheet are read together: the outermost are parts, those inside them holes, and so on. A contour that another one crosses is skipped with unclear_side. Refused with open_contour if a contour is open. Each point in at has to be within 0.01 mm of a corner, or the command is refused with not_found. It means every corner that is so near, also of several contours; segments can tell them apart. Objects keep their ids; one that changes becomes an ordinary path, and one without a corner to change stays as it is. Refused with locked if an object is on a locked layer. The reasons for a skipped corner: no_corner, edge_too_short, cuts_contour (the cut would meet another part of the contour) and, for a corner that is named, reachable (or flatter than largest_angle).

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `radius` | number | required, mm, above 1e-06 | The radius of the cutter. |
| `clearance` | number | mm, at least 0, default 0 | Added to the radius. |
| `side` | inside\|outside\|nesting | required | Where the cutter runs: inside each contour, outside it, or outside parts and inside the holes in them, by how the contours are nested. |
| `largest_angle` | number | degrees, above 0 and at most 179, default 140 | Corners flatter than this are left alone. |
| `at` | x,y | mm, at least 1 and at most 1024 items | Only the corners at these points, instead of every corner. |
| `segments` | integer | at least 0, at least 1 and at most 1024 items | Instead of at: only the corners where these segments of the one object start, counted from 0 as query.segments lists them. |

| Result | Type | Notes | |
|---|---|---|---|
| `treated` | integer | required | How many corners changed. |
| `skipped` | object | required, can be repeated | Corners left as they were, each with object, at and reason, at most 1024. |
| `skipped_total` | integer | required | How many were left as they were. |

Changes the document. One undo step.

### corner.fillet

Round corners with an arc.

```
hobel corner fillet <project.hbl>
```

The arc touches both edges, on corners that point outwards and inwards alike. Without at or segments, a corner that turns by less than about 0.06 degrees is left alone: smooth joins whose numbers were rounded look like that. Each point in at has to be within 0.01 mm of a corner, or the command is refused with not_found. It means every corner that is so near, also of several contours; segments can tell them apart. Objects keep their ids; one that changes becomes an ordinary path, and one without a corner to change stays as it is. Refused with locked if an object is on a locked layer. The reasons for a skipped corner: no_corner, edge_too_short, cuts_contour (the cut would meet another part of the contour) and no_fit (no such arc touches both edges). Also cuts_contour: in a closed contour, another part passes through the corner that would be cut off, or its two edges cross there.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `radius` | number | required, mm, above 1e-06 | The radius of the arc. |
| `at` | x,y | mm, at least 1 and at most 1024 items | Only the corners at these points, instead of every corner. |
| `segments` | integer | at least 0, at least 1 and at most 1024 items | Instead of at: only the corners where these segments of the one object start, counted from 0 as query.segments lists them. |

| Result | Type | Notes | |
|---|---|---|---|
| `treated` | integer | required | How many corners changed. |
| `skipped` | object | required, can be repeated | Corners left as they were, each with object, at and reason, at most 1024. |
| `skipped_total` | integer | required | How many were left as they were. |

Changes the document. One undo step.

### corner.t-bone

Cut corners out along one edge, so that the cut shows on one side only.

```
hobel corner t-bone <project.hbl>
```

Only corners the cutter cannot reach are cut: seen from its side, those that point away from it. The centre is the radius away from the corner. With side nesting, the contours of all the objects on a sheet are read together: the outermost are parts, those inside them holes, and so on. A contour that another one crosses is skipped with unclear_side. Refused with open_contour if a contour is open. Each point in at has to be within 0.01 mm of a corner, or the command is refused with not_found. It means every corner that is so near, also of several contours; segments can tell them apart. Objects keep their ids; one that changes becomes an ordinary path, and one without a corner to change stays as it is. Refused with locked if an object is on a locked layer. The reasons for a skipped corner: no_corner, edge_too_short, cuts_contour (the cut would meet another part of the contour), not_right_angle and, for a corner that is named, reachable.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `radius` | number | required, mm, above 1e-06 | The radius of the cutter. |
| `clearance` | number | mm, at least 0, default 0 | Added to the radius. |
| `side` | inside\|outside\|nesting | required | Where the cutter runs: inside each contour, outside it, or outside parts and inside the holes in them, by how the contours are nested. |
| `edge` | longer\|shorter\|horizontal\|vertical | default longer | The edge the cutter's centre lies on. |
| `edge_near` | x,y | mm | Instead of edge, which then means nothing: of the two edges of a corner, the centre lies on the one nearer to this point. If both are equally near, on the one that reaches further left at the corner, or else further down. A single closed curve counts as two edges, one from each end to its middle. |
| `largest_deviation` | number | degrees, at least 0 and at most 45, default 5 | Up to how far from 90 degrees a corner may be to be cut. |
| `at` | x,y | mm, at least 1 and at most 1024 items | Only the corners at these points, instead of every corner. |
| `segments` | integer | at least 0, at least 1 and at most 1024 items | Instead of at: only the corners where these segments of the one object start, counted from 0 as query.segments lists them. |

| Result | Type | Notes | |
|---|---|---|---|
| `treated` | integer | required | How many corners changed. |
| `skipped` | object | required, can be repeated | Corners left as they were, each with object, at and reason, at most 1024. |
| `skipped_total` | integer | required | How many were left as they were. |

Changes the document. One undo step.

## draw

### draw.arc

Draw an arc of a circle.

```
hobel draw arc <project.hbl>
```

An ordinary path of true arcs.

| Argument | Type | Notes | |
|---|---|---|---|
| `on` | id | required | A layer, or a sheet to draw on its active layer. |
| `centre` | x,y | required, mm | Centre. |
| `radius` | number | required, mm, above 0 and at most 1e+09 | Radius. |
| `start` | number | degrees, at least -360 and at most 360, default 0 | Where it starts, counter-clockwise from +x. |
| `sweep` | number | required, degrees, at least -360 and at most 360 | How far it goes, counter-clockwise if positive. Not 0, less than 360 either way. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The new object. |

Changes the document. One undo step.

### draw.circle

Draw a circle.

```
hobel draw circle <project.hbl>
```

A live ellipse with equal radii, stored as two true arcs.

| Argument | Type | Notes | |
|---|---|---|---|
| `on` | id | required | A layer, or a sheet to draw on its active layer. |
| `centre` | x,y | required, mm | Centre. |
| `radius` | number | required, mm, above 0 and at most 1e+09 | Radius. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The new object. |

Changes the document. One undo step.

### draw.curve

Draw a chain of cubic Bezier curves.

```
hobel draw curve <project.hbl>
```

The number of points is 1 + 3 per piece. Closed, it ends exactly at its start if the last point is there, otherwise a straight line joins them.

| Argument | Type | Notes | |
|---|---|---|---|
| `on` | id | required | A layer, or a sheet to draw on its active layer. |
| `points` | x,y | required, mm, at least 4 items | The start, then for each piece its two control points and its end. |
| `closed` | true\|false | default false | Join the last point to the first. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The new object. |

Changes the document. One undo step.

### draw.curvetext

Draw one line of text along a curve.

```
hobel draw curvetext <project.hbl>
```

Letters are turned and not bent, each with the middle of its width on the curve. The path stays as it is and is not linked: changing or deleting it does not change the text. It may be on a locked layer. A text that does not fit is refused with text_too_long, with its width, the length of the curve and, on an open curve, how far it reaches before and after it, all in mm. The curve can have at most 5000 segments. Refused like draw.text for the rest.

| Argument | Type | Notes | |
|---|---|---|---|
| `on` | id | required | A layer, or a sheet to draw on its active layer. |
| `text` | text | required | The text, without a line break. |
| `family` | text | required | An installed font family. Any name of the font will do, in any language. |
| `style` | text | default  | A style of the family, such as "Bold Condensed". Empty: the one weight and italic choose. |
| `weight` | integer | at least 1 and at most 1000, default 400 | From 1 to 1000: 400 is regular, 700 bold. |
| `italic` | true\|false | default false | Italic or oblique letters. |
| `em` | number | required, mm, above 0 and at most 1e+09 | Height of the em square. |
| `align` | left\|center\|right | default left | On an open curve the text begins at its start, sits in its middle or ends at its end. On a closed one that is all about its start point. |
| `letter_spacing` | number | at least -1 and at most 10, default 0 | Extra distance between neighbouring letters, as a multiple of em. |
| `along` | id | required | The path to stand on. The text keeps a copy of it. |
| `contour` | integer | at least 0 | Which contour of that path, from 0. Needed only if it has several. |
| `offset` | number | mm, at least -1e+09 and at most 1e+09, default 0 | How far the text moves on along the curve, in the direction it reads. |
| `side` | left\|right | default left | The side of the curve, seen along its direction. On the right the text reads against that direction. |
| `distance` | number | mm, at least -1e+09 and at most 1e+09, default 0 | From the curve to the baseline. Below zero the baseline is across the curve. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The new object. |

Changes the document. One undo step.

### draw.ellipse

Draw an ellipse with axes along x and y.

```
hobel draw ellipse <project.hbl>
```

A live shape, stored as cubic curves within 0.001 mm of the ellipse.

| Argument | Type | Notes | |
|---|---|---|---|
| `on` | id | required | A layer, or a sheet to draw on its active layer. |
| `centre` | x,y | required, mm | Centre. |
| `radii` | WxH | required, mm, above 0 and at most 1e+09 | Radius along x and along y. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The new object. |

Changes the document. One undo step.

### draw.line

Draw a straight line.

```
hobel draw line <project.hbl>
```

The object goes on top of the layer. Refused with locked on a locked layer, and with degenerate for a shape that has no length or no area.

| Argument | Type | Notes | |
|---|---|---|---|
| `on` | id | required | A layer, or a sheet to draw on its active layer. |
| `from` | x,y | required, mm | Start. |
| `to` | x,y | required, mm | End. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The new object. |

Changes the document. One undo step.

### draw.polygon

Draw a regular polygon.

```
hobel draw polygon <project.hbl>
```

A live shape. By default a vertex points up.

| Argument | Type | Notes | |
|---|---|---|---|
| `on` | id | required | A layer, or a sheet to draw on its active layer. |
| `centre` | x,y | required, mm | Centre. |
| `radius` | number | required, mm, above 0 and at most 1e+09 | Distance from the centre to the vertices. |
| `vertices` | integer | required, at least 3 and at most 10000 | Number of vertices. |
| `angle` | number | degrees, at least -360 and at most 360, default 90 | Direction of the first vertex. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The new object. |

Changes the document. One undo step.

### draw.polyline

Draw straight lines through points.

```
hobel draw polyline <project.hbl>
```

A closed polyline needs three different points; a last point on the first is dropped. Refused with degenerate when two points in a row are the same.

| Argument | Type | Notes | |
|---|---|---|---|
| `on` | id | required | A layer, or a sheet to draw on its active layer. |
| `points` | x,y | required, mm, at least 2 items | The points in order. |
| `closed` | true\|false | default false | Join the last point to the first. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The new object. |

Changes the document. One undo step.

### draw.rectangle

Draw a rectangle, with round corners if wanted.

```
hobel draw rectangle <project.hbl>
```

A live shape: it keeps its parameters.

| Argument | Type | Notes | |
|---|---|---|---|
| `on` | id | required | A layer, or a sheet to draw on its active layer. |
| `corner` | x,y | required, mm | The lower left corner. |
| `size` | WxH | required, mm, above 0 and at most 1e+09 | Width and height. |
| `radius` | number | mm, at least 0 and at most 1e+09, default 0 | Radius of the corners, at most half the shorter side. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The new object. |

Changes the document. One undo step.

### draw.star

Draw a star.

```
hobel draw star <project.hbl>
```

A live shape. By default a tip points up.

| Argument | Type | Notes | |
|---|---|---|---|
| `on` | id | required | A layer, or a sheet to draw on its active layer. |
| `centre` | x,y | required, mm | Centre. |
| `outer` | number | required, mm, above 0 and at most 1e+09 | Distance from the centre to the tips. |
| `inner` | number | required, mm, above 0 and at most 1e+09 | Distance to the valleys, below outer. |
| `tips` | integer | at least 3 and at most 10000, default 5 | Number of tips. |
| `angle` | number | degrees, at least -360 and at most 360, default 90 | Direction of the first tip. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The new object. |

Changes the document. One undo step.

### draw.text

Draw text as the outlines of its letters.

```
hobel draw text <project.hbl>
```

A text object: it keeps its parameters, and its contours are the outline the installed font gives now, which stays even where the font is missing. A missing font, style or letter is refused, never replaced by another. Refused with degenerate if no letter is visible, or if rounding at the place would make a piece of the outline end where it starts, as a tiny text far from the origin can. The limit of 10000 counts characters, not UTF-16 units. A line can have at most 4096 of those units.

| Argument | Type | Notes | |
|---|---|---|---|
| `on` | id | required | A layer, or a sheet to draw on its active layer. |
| `text` | text | required | The text, lines separated by LF. |
| `family` | text | required | An installed font family. Any name of the font will do, in any language. |
| `style` | text | default  | A style of the family, such as "Bold Condensed". Empty: the one weight and italic choose. |
| `weight` | integer | at least 1 and at most 1000, default 400 | From 1 to 1000: 400 is regular, 700 bold. |
| `italic` | true\|false | default false | Italic or oblique letters. |
| `em` | number | required, mm, above 0 and at most 1e+09 | Height of the em square. |
| `align` | left\|center\|right | default left | Which point of every line lies at x: its left end, its middle or its right end. |
| `letter_spacing` | number | at least -1 and at most 10, default 0 | Extra distance between neighbouring letters, as a multiple of em. |
| `line_spacing` | number | above 0 and at most 10, default 1.2 | From one baseline to the next, as a multiple of em. |
| `at` | x,y | required, mm | The anchor: x as align says, y on the first baseline. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The new object. |

Changes the document. One undo step.

## layer

### layer.add

Add an empty layer to a sheet.

```
hobel layer add <project.hbl>
```

The active layer stays as it is.

| Argument | Type | Notes | |
|---|---|---|---|
| `sheet` | id | required | The sheet. |
| `name` | text |  | Name. If none is given, "Layer N" with the smallest N not taken on the sheet. |
| `colour` | #rrggbb |  | Colour. If none is given, black. |
| `position` | integer | at least 0 | Place from the bottom, from 0. If none is given, on top. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The new layer. |

Changes the document. One undo step.

### layer.colour

Change the colour of a layer.

```
hobel layer colour <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The layer. |
| `colour` | #rrggbb | required | The colour. |

Changes the document. One undo step.

### layer.lock

Lock or unlock a layer.

```
hobel layer lock <project.hbl>
```

The objects of a locked layer cannot be changed or moved. Its own properties, such as its name, still can.

| Argument | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The layer. |
| `locked` | true\|false | default true | Lock it. |

Changes the document. One undo step.

### layer.merge

Move the objects of a layer onto another and remove it.

```
hobel layer merge <project.hbl>
```

The objects keep their ids and order and go on top of those already there. If the removed layer was active, `into` becomes active. Refused with locked when objects would leave or join a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The layer to empty and remove. |
| `into` | id | required | The layer on the same sheet that gets the objects. |

Changes the document. One undo step.

### layer.move-objects

Move objects onto another layer of their sheet.

```
hobel layer move-objects <project.hbl>
```

The objects keep their ids and go on top of those already there, in document order. One that is on the layer already stays where it is. Refused with other_sheet if an object is on another sheet, and with locked if an object is on a locked layer or would join one.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `to` | id | required | The layer on the same sheet that gets the objects. |

| Result | Type | Notes | |
|---|---|---|---|
| `moved` | integer | required | How many top-level objects changed their layer. |

Changes the document. One undo step.

### layer.remove

Remove a layer. The last one on a sheet stays.

```
hobel layer remove <project.hbl>
```

A layer with objects is refused with not_empty unless with_objects is true, and then with locked if it is locked. If it was active, the layer below it becomes active, or the one above if it was at the bottom.

| Argument | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The layer to remove. |
| `with_objects` | true\|false | default false | Remove the objects on it too. |

Changes the document. One undo step.

### layer.rename

Rename a layer.

```
hobel layer rename <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The layer. |
| `name` | text | required | The new name. |

Changes the document. One undo step.

### layer.reorder

Move a layer up or down on its sheet.

```
hobel layer reorder <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The layer. |
| `position` | integer | required, at least 0 | Its new place from the bottom, from 0 to the number of layers less one. |

Changes the document. One undo step.

### layer.set-active

Make a layer the one that new objects on its sheet go on.

```
hobel layer set-active <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The layer. |

Changes the document. One undo step.

### layer.show

Show or hide a layer.

```
hobel layer show <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The layer. |
| `visible` | true\|false | default true | Show it. |

Changes the document. One undo step.

## node

### node.add

Add a node to a path.

```
hobel node add <project.hbl>
```

The shape stays the same. Where several segments are at one place, a point does not say which of them is meant, but segment does. Refused with not_found if the path is farther away than the radius, and with node_there if there is a node already. The numbers of other nodes and segments can change; read them again before the next step. A path that changes keeps its id and becomes an ordinary path. Refused with locked if it is on a locked layer, and with out_of_range if there is no such number.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | A path. One in a group can be named too. |
| `at` | x,y | mm | Add it where the path is nearest to this point. |
| `radius` | number | mm, at least 0 | Up to how far from the point to look, 1 if not given. |
| `segment` | integer | at least 0 | In place of a point, the number of a segment, as query.segments gives it. |
| `t` | number | at least 0 and at most 1 | The place on this segment, from 0 at its start to 1 at its end, 0.5 if not given. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The path. |
| `nodes` | integer | required | How many nodes it has now. |
| `node` | integer | required | The number of the new node. |
| `at` | x,y | required, mm | Where it is. |

Changes the document. One undo step.

### node.bend

Pull a segment through a point.

```
hobel node bend <project.hbl>
```

A line or an arc becomes the arc through the point, or a line if the point is between its ends. A curve keeps its ends and gets there with both handles, close to an end only partly. Smooth nodes stay smooth, as with node.move-handle, which can also keep the curve from getting all the way. Refused with degenerate if there is no such arc. A path that changes keeps its id and becomes an ordinary path. Refused with locked if it is on a locked layer, and with out_of_range if there is no such number.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | A path. One in a group can be named too. |
| `segment` | integer | required, at least 0 | The number of a segment, as query.segments gives it. |
| `t` | number | at least 0 and at most 1, default 0.5 | The place on a curve to pull at, from 0 at its start to 1 at its end. |
| `to` | x,y | required, mm | Where to. |
| `alone` | true\|false | default false | Leave the handles on the far sides of its ends as they are, also if the nodes were smooth. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The path. |
| `nodes` | integer | required | How many nodes it has now. |

Changes the document. One undo step.

### node.move

Move nodes of a path.

```
hobel node move <project.hbl>
```

Handles go with their nodes, and an arc keeps its angle. A line or an arc that has no length any more goes. Refused with degenerate if nothing would be left. The numbers of other nodes and segments can change; read them again before the next step. A path that changes keeps its id and becomes an ordinary path. Refused with locked if it is on a locked layer, and with out_of_range if there is no such number.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | A path. One in a group can be named too. |
| `nodes` | integer | required, at least 0, at least 1 and at most 100000 items | Numbers of nodes, as query.nodes gives them. |
| `by` | x,y | required, mm | How far, to the right and up. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The path. |
| `nodes` | integer | required | How many nodes it has now. |

Changes the document. One undo step.

### node.move-handle

Put a handle of a node at a point.

```
hobel node move-handle <project.hbl>
```

A smooth node stays smooth: the other handle turns and keeps its length, or gets the same length if the node is symmetric. Next to a line or an arc, the handle goes to the nearest place that keeps the direction, and never quite to the node. Refused with no_handle if there is no curve on that side, and with degenerate if the curve would become a point. A path that changes keeps its id and becomes an ordinary path. Refused with locked if it is on a locked layer, and with out_of_range if there is no such number.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | A path. One in a group can be named too. |
| `node` | integer | required, at least 0 | The number of a node, as query.nodes gives it. |
| `side` | in\|out | required | The handle before the node, or the one after it. |
| `to` | x,y | required, mm | Where to. |
| `alone` | true\|false | default false | Leave the other handle as it is, also if the node was smooth. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The path. |
| `nodes` | integer | required | How many nodes it has now. |

Changes the document. One undo step.

### node.remove

Remove nodes from a path.

```
hobel node remove <project.hbl>
```

The nodes on both sides are joined by one segment: a line in place of lines, an arc in place of arcs of one circle, and otherwise a curve that keeps close to the old shape. Without its end, an open contour ends at the next node, and goes if there is only one left. A closed contour with one node left becomes one curve from it back to it, but goes if it was of lines. If that node is smooth, the curve is flat and encloses nothing. A path without contours goes too: nodes is 0 then. The numbers of other nodes and segments can change; read them again before the next step. A path that changes keeps its id and becomes an ordinary path. Refused with locked if it is on a locked layer, and with out_of_range if there is no such number.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | A path. One in a group can be named too. |
| `nodes` | integer | required, at least 0, at least 1 and at most 100000 items | Numbers of nodes, as query.nodes gives them. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The path. |
| `nodes` | integer | required | How many nodes it has now. |

Changes the document. One undo step.

### node.remove-segments

Remove segments of a path and keep its nodes.

```
hobel node remove-segments <project.hbl>
```

What is left stays exactly where it is. A closed contour opens and starts after the first segment that goes, and an open one falls into two contours of the same path. A node goes only if there is no segment left beside it, and a path without contours goes too: nodes is 0 then. The numbers of other nodes and segments can change; read them again before the next step. A path that changes keeps its id and becomes an ordinary path. Refused with locked if it is on a locked layer, and with out_of_range if there is no such number.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | A path. One in a group can be named too. |
| `segments` | integer | required, at least 0, at least 1 and at most 100000 items | Numbers of segments, as query.segments lists them, from 0 through the whole path. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The path. |
| `nodes` | integer | required | How many nodes it has now. |

Changes the document. One undo step.

### node.reverse

Turn the direction of paths round.

```
hobel node reverse <project.hbl>
```

Every contour of the objects then runs the other way. A closed one keeps its start, and an open one starts where it ended. Objects keep their ids and become ordinary paths. Refused with locked if an object is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | required, can be repeated | The objects that changed. |

Changes the document. One undo step.

### node.set-kind

Make segments of a path lines, arcs or curves.

```
hobel node set-kind <project.hbl>
```

A line goes straight between the ends, and an arc goes through the middle of the old segment. A curve keeps the shape; for a large arc it takes several. What cannot be an arc, as its middle is in line with its ends, is left out with the reason straight. Refused with degenerate if nothing would be left. The numbers of other nodes and segments can change; read them again before the next step. A path that changes keeps its id and becomes an ordinary path. Refused with locked if it is on a locked layer, and with out_of_range if there is no such number.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | A path. One in a group can be named too. |
| `segments` | integer | required, at least 0, at least 1 and at most 100000 items | Numbers of segments, as query.segments lists them, from 0 through the whole path. |
| `kind` | line\|arc\|curve | required | What they become. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The path. |
| `nodes` | integer | required | How many nodes it has now. |
| `skipped` | object | required, can be repeated | Segments left as they were, each with segment and reason, at most 1024. |
| `skipped_total` | integer | required | How many were left as they were. |

Changes the document. One undo step.

### node.set-start

Choose the node at which a closed contour starts.

```
hobel node set-start <project.hbl>
```

The shape and the direction stay. Refused with open_contour if the contour is open. The numbers of other nodes and segments can change; read them again before the next step. A path that changes keeps its id and becomes an ordinary path. Refused with locked if it is on a locked layer, and with out_of_range if there is no such number.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | A path. One in a group can be named too. |
| `node` | integer | required, at least 0 | The number of a node, as query.nodes gives it. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The path. |
| `nodes` | integer | required | How many nodes it has now. |
| `node` | integer | required | The number it has now. |

Changes the document. One undo step.

### node.set-type

Make nodes corners, smooth or symmetric.

```
hobel node set-type <project.hbl>
```

The type is not stored, but follows from the shape. A smooth node that becomes a corner loses both handles, and a curve without any becomes a line. Two lines there and back become one open line. For smooth, handles turn to a line or an arc beside them, or both to the middle between their directions; two lines both become curves. Symmetric makes both equally long, and lines beside it always become curves. Left out are ends of open contours, with the reason end, and nodes whose neighbours cannot change that way, with the reason no_handles: smooth between two arcs, symmetric beside an arc, either beside a line of no length, or a corner without a curve. The numbers of other nodes and segments can change; read them again before the next step. A path that changes keeps its id and becomes an ordinary path. Refused with locked if it is on a locked layer, and with out_of_range if there is no such number.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | A path. One in a group can be named too. |
| `nodes` | integer | required, at least 0, at least 1 and at most 100000 items | Numbers of nodes, as query.nodes gives them. |
| `type` | corner\|smooth\|symmetric | required | What they become. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The path. |
| `nodes` | integer | required | How many nodes it has now. |
| `skipped` | object | required, can be repeated | Nodes left as they were, each with node and reason, at most 1024. |
| `skipped_total` | integer | required | How many were left as they were. |

Changes the document. One undo step.

## path

### path.break-apart

Make every contour a path of its own.

```
hobel path break-apart <project.hbl>
```

The first one keeps the id, and the others are put directly above it in their order. In a group they stay in the group. A hole becomes an object like any other. Objects keep their ids; one that changes becomes an ordinary path. Refused with locked if an object is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `into` | contours\|segments | default contours | What becomes a path of its own. |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | required, can be repeated | The top-level objects that changed or are new, in document order. |

Changes the document. One undo step.

### path.chop-contour

Draw lines between the parts of a sheet that cut the waste into pieces.

```
hobel path chop-contour <project.hbl>
```

Everything on visible layers counts, whatever is selected. A part is a closed contour that lies in no other one, with everything in it. Open contours are no parts. The size of the sheet is the usable area. Each line looks for a way near its place that keeps the clearance, in the middle between the parts on its two sides, and stops at a part only if there is no such way or a very long one. The lines are open paths on a layer named "Chop Contour", which is made if there is none. Every open path of straight lines on that layer is taken for a line of an earlier call and replaced, also one that was edited or drawn there by hand. To keep such a line, put it on another layer. What path.cut-leftover keeps is not cut up, as long as nothing is drawn in it. Refused with locked if the layer is locked and the lines would change.

| Argument | Type | Notes | |
|---|---|---|---|
| `sheet` | id | required | The sheet. |
| `per_x` | integer | required, at least 0 and at most 100 | Lines side by side along X. Two make three columns. |
| `per_y` | integer | required, at least 0 and at most 100 | Lines one above the other along Y. One makes two rows. |
| `clearance` | number | required, mm, at least 0 | No line comes nearer than this to any part. |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | required, can be repeated | The pieces of all lines. |
| `layer` | id |  | The layer that they are on. |
| `lines` | integer | required | How many lines there are, also those of which nothing is left. |
| `interrupted` | integer | required | How many of them had to stop at a part, so that the waste may still hang together there. |
| `open_near` | integer | required | Open contours that a line crosses or comes nearer to than the clearance. |
| `removed` | integer | required | Pieces of an earlier call that are not needed any more. |
| `leftover` | id |  | The line of path.cut-leftover, if only the waste beside it was cut up. |
| `hidden` | integer | required | Objects on hidden layers, which do not count. |

Changes the document. One undo step.

### path.close

Close open contours.

```
hobel path close <project.hbl>
```

Each by itself: by moving both ends to the middle between them, with a line from its end to its start, or with a curve that goes on in the direction of both. With none, only ends within gap are closed and the others stay open, with the reason too_far. One that would enclose nothing, as it runs along a straight line or back over all of its way, stays open, with the reason straight. So does one whose ends run along one line without pointing at each other, if a curve is asked for, with the reason no_curve. To join contours with each other, use path.join. Objects keep their ids; one that changes becomes an ordinary path. Refused with locked if an object is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `gap` | number | mm, at least 0, default 0.01 | Ends up to this far apart are moved together in any case. |
| `with` | move\|line\|curve\|none | default line | What closes a larger gap. |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | required, can be repeated | The chosen objects that changed and are left. |
| `closed` | integer | required | How many contours were closed. |
| `skipped` | object | required, can be repeated | Contours left open, each with object, at and reason, at most 1024. |
| `skipped_total` | integer | required | How many places were left as they were. |

Changes the document. One undo step.

### path.cut-leftover

Draw the line that cuts the largest unused rectangle off a sheet.

```
hobel path cut-leftover <project.hbl>
```

Everything on visible layers counts, whatever is selected, and the size of the sheet is the usable area. The line is straight and runs along X or Y from one edge of the sheet to the opposite one, or with allow_corner to the one beside it. It is an open path on a layer named "Cut Leftover", which is made if there is none. A line that an earlier call drew there does not count as drawn, and is changed, or removed if no line is drawn any more. Anything else on that layer counts, even if it is hidden, as the layer is shown with the line. The lines of path.chop-contour do not count. The distance is measured along X and Y. Refused with locked if that layer is locked and the line would change.

| Argument | Type | Notes | |
|---|---|---|---|
| `sheet` | id | required | The sheet. |
| `distance` | number | required, mm, at least 0 | The line stays at least this far from everything drawn. |
| `allow_corner` | true\|false | default false | Allow one right angle in the line, if that keeps a larger rectangle. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id |  | The line. Left out if there is no such rectangle. |
| `layer` | id |  | The layer that it is on. |
| `kept` | WxH | mm | The rectangle that stays, up to the line. The cutter takes its part of it. |
| `at` | x,y | mm | Its lower left corner. |
| `with_corner` | WxH | mm | What a line with a corner would keep, if that is more and not allowed. |
| `removed` | id |  | The line of an earlier call, if no line is drawn any more: there is no such rectangle, or nothing has to be cut off. |
| `chopped` | integer |  | Lines of path.chop-contour that may lead into the rectangle that stays. Calling that command again makes them end at it. |
| `all_free` | true\|false | required | Whether nothing on the sheet has to be cut off. |
| `hidden` | integer | required | Objects on hidden layers, which do not count. |
| `unseen` | integer |  | Objects of others on the layer of the line, which count, if there is no such rectangle and the layer stays hidden. |

Changes the document. One undo step.

### path.extend

Lengthen the end of an open contour until it meets something.

```
hobel path extend <project.hbl>
```

A line goes on straight and an arc along its circle. If something is met right at the end already, it goes on to the next. Say which path with object, or give a sheet to take the nearest on its visible layers that are not locked. Refused with not_found if there is none within the radius, with no_boundary if nothing is met, and with cubic_edge if the contour ends in a Bézier curve. Objects keep their ids; one that changes becomes an ordinary path. Refused with locked if an object is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id |  | A path. One in a group can be named too. |
| `sheet` | id |  | Instead of an object: take the nearest one on this sheet. |
| `at` | x,y | required, mm | A point near the end to lengthen. |
| `radius` | number | mm, at least 0, default 1 | Up to how far from the point to look. |
| `boundaries` | selector |  | Stop only at these and at the contour itself. Without it, everything visible on the sheet counts. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The path. |
| `to` | x,y | required, mm | Where it ends now. |

Changes the document. One undo step.

### path.fit-arcs

Replace curves and runs of short lines with arcs and lines.

```
hobel path fit-arcs <project.hbl>
```

Bézier curves become arcs that meet smoothly, and runs of lines become single lines and arcs. The new outline stays within the tolerance of the old one. Objects keep their ids; one that changes becomes an ordinary path. Refused with locked if an object is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `tolerance` | number | mm, above 1e-06, default 0.01 | How far the new outline may be from the old. |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | required, can be repeated | The chosen objects that changed and are left. |
| `before` | integer | required | Segments the objects had. |
| `after` | integer | required | Segments they have now. |

Changes the document. One undo step.

### path.join

Join open contours whose ends meet.

```
hobel path join <project.hbl>
```

Two ends are joined only if no third one is near either of them, so that nothing is guessed. Where more meet, all stay apart, with the reason several_ends. Two that run back along each other from where they meet stay apart too, with the reason doubled, as they are most often the same line drawn twice. So does a chain that would close and enclose nothing, open where its gap is widest. Remove what is doubled and join again. A gap is closed by moving both ends to its middle, with a line, or with a curve that goes on in the direction of both ends. Ends within 0.01 mm of each other are always moved. Two ends that run along one line without pointing at each other have no such curve and stay apart, with the reason no_curve. With nearest, two pairs of ends can be equally near, as with two parallel lines: then the one further left is joined, or the lower one, but none with the reason equally_near if one end belongs to both. Refused with not_two if there are not two open contours, and with not_together if they are not on one layer and in one group. Contours are joined with others on the same layer, and in a group only with others of that group. The joined contour belongs to the lowest of the objects, and objects with nothing left go. Objects keep their ids; one that changes becomes an ordinary path. Refused with locked if an object is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `gap` | number | mm, at least 0, default 0.01 | Ends up to this far apart are joined. |
| `with` | move\|line\|curve | default move | What closes the gap. |
| `nearest` | true\|false | default false | Join exactly two open contours at the two ends that are nearest to each other, whatever gap is. |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | required, can be repeated | The chosen objects that changed and are left. |
| `joined` | integer | required | At how many places ends were joined. |
| `closed` | integer | required | How many contours were closed. |
| `open` | integer | required | How many contours of the objects are open now. |
| `skipped` | object | required, can be repeated | Ends that met but were left apart, each place with at and reason, at most 1024. |
| `skipped_total` | integer | required | How many places were left as they were. |

Changes the document. One undo step.

### path.offset

Draw outlines at a distance around or inside objects.

```
hobel path offset <project.hbl>
```

Each object gets one new path directly above it and stays as it is, with both sides two: the outer one and above that the inner one. Holes shrink when the shape grows. Round corners are arcs, as a round cutter leaves them. Sharp ones are where the moved edges meet, an arc or a curve going straight on from its end; one that would be more than 10 times the distance from the old corner is cut off there. Bevelled ones are a line between the ends of the moved edges. Arcs stay arcs. A group counts as one area. The open contours of an object are moved by themselves, each into one path for a side, the left one first, and all of them into one outline. The sign of distance and side do not matter to them. A parallel line stays at the distance from its whole contour: what would be nearer to another place of it is left out, so it can be in several parts. Refused with open_contour if a contour is open and lines is not given, and with locked if an object is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `distance` | number | required, mm | How far out, or inwards if it is negative. Above 0 if side is given. |
| `side` | inwards\|outwards\|both |  | Where the new outline goes. Without it the sign of distance says it. |
| `corners` | round\|sharp\|bevel | default round | What becomes of corners that move away from their edges: outer ones on the way out, inner ones on the way in. |
| `lines` | left\|right\|both\|outline |  | What open contours get: a parallel line to their left or right, seen from their start, one on both sides, or an outline around them. Without it they are refused. |
| `ends` | round\|flat | default round | The ends of the outline around open contours. |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | required, can be repeated | The new paths, in document order. |
| `vanished` | id | required, can be repeated | The objects too narrow to leave anything at that distance, with both sides on one of them. |

Changes the document. One undo step.

### path.remove-doubled

Remove what is drawn twice, so that it is cut once.

```
hobel path remove-doubled <project.hbl>
```

Lines, arcs and curves count as one up to 0.001 mm apart. Of contours that are the same the topmost stays. Of others that run along each other, closed ones stay before open ones, then the longer ones, then the topmost. The other one loses the stretch they have in common, and what is left of it stays in the same path as one or more open contours. So two closed outlines with a common edge become one closed and one open; with whole_only they stay. Stretches up to 0.01 mm stay doubled, and rests as short as that go too. Only the chosen objects are compared, and sheets never with each other. The same line on two layers can be meant, once to engrave and once to cut, so look with dry_run before using across_layers. Live shapes and text that lose something become ordinary paths. Refused with limit if there is too much to compare.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `whole_only` | true\|false | default false | Only remove contours that lie on others for all of their length, and leave the rest as it is. |
| `across_layers` | true\|false | default false | Compare the layers of a sheet with each other too, not only what is on the same layer. |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | required, can be repeated | The chosen objects that changed and are left. |
| `gone` | id | required, can be repeated | The chosen objects of which nothing is left. |
| `removed` | integer | required | How many contours are gone. |
| `shortened` | integer | required | How many lost a part. |
| `opened` | integer | required | How many of these were closed and are open now. |
| `length` | number | required, mm | How much is cut less, in all. |
| `cuts` | object | required, can be repeated | What was taken away: the path, which contour of it counted from 0 before the change, at, length, and gone if nothing is left. At most 1024. |

Changes the document. One undo step.

### path.simplify

Leave out points that lines hardly need.

```
hobel path simplify <project.hbl>
```

Only runs of straight lines change; arcs and Bézier curves stay. For curves drawn with many short lines, path.fit-arcs is better. Objects keep their ids; one that changes becomes an ordinary path. Refused with locked if an object is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `tolerance` | number | mm, above 1e-06, default 0.01 | How far the new outline may be from the old. |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | required, can be repeated | The chosen objects that changed and are left. |
| `before` | integer | required | Segments the objects had. |
| `after` | integer | required | Segments they have now. |

Changes the document. One undo step.

### path.split

Cut a path at points or nodes.

```
hobel path split <project.hbl>
```

Every piece after the first becomes a path of its own. A closed contour cut at one point stays one piece, open there. Where several segments are at one place, a point does not say which of them is meant, but the number of a node does. Refused with not_found if the path is farther from a point than the radius, and with nothing_to_cut if all are at the ends of open contours. Objects keep their ids; one that changes becomes an ordinary path. Refused with locked if an object is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | A path. One in a group can be named too. |
| `at` | x,y | mm, at least 1 and at most 1024 items | Cut where the path is nearest to these points. |
| `radius` | number | mm, at least 0, default 1 | Up to how far from the point to look. |
| `nodes` | integer | at least 0, at least 1 and at most 1024 items | Cut at these nodes, by their numbers from query.nodes. |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | required, can be repeated | The path, and the new ones directly above it. |

Changes the document. One undo step.

### path.trim

Remove the piece of a contour between two crossings.

```
hobel path trim <project.hbl>
```

The piece reaches to the nearest places on both sides where the contour meets something, itself included, or to its end. If two pieces are left, the second becomes a path of its own. Say which path with object, or give a sheet to take the nearest on its visible layers that are not locked. Refused with not_found if there is none within the radius, with no_intersection if the contour meets nothing, with at_intersection if the point is where it does, and with nothing_left if all of it would go. Objects keep their ids; one that changes becomes an ordinary path. Refused with locked if an object is on a locked layer.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id |  | A path. One in a group can be named too. |
| `sheet` | id |  | Instead of an object: take the nearest one on this sheet. |
| `at` | x,y | required, mm | A point on the piece to remove. |
| `radius` | number | mm, at least 0, default 1 | Up to how far from the point to look. |
| `cutters` | selector |  | Only what meets these counts. Without it, everything visible on the sheet does. |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | required, can be repeated | The path, and the new ones directly above it. |

Changes the document. One undo step.

## project

### project.batch

Run several commands as one change and one undo step.

```
hobel project batch <project.hbl>
```

Each step sees the changes of the steps before it. If one is refused, nothing changes and the error names the step, counted from 0. Where a step takes an id, also in a selector, it can refer to an earlier step's result: $0.id is the id in field id of step 0, $0.ids all ids in its list ids, $0.ids.2 the third. dry_run, if_revision and the unchanged_ arguments belong to the batch, not to its steps.

| Argument | Type | Notes | |
|---|---|---|---|
| `steps` | call | required, at least 1 and at most 1024 items | The commands, in order. |

| Result | Type | Notes | |
|---|---|---|---|
| `results` | object | required, can be repeated | Each step's own result, in order. |

Changes the document. One undo step.

### project.check

Look for what would go wrong when the drawing is cut.

```
hobel project check <project.hbl>
```

Nothing is changed. open is a contour that is not closed; distance is between its ends. gap is two open ends that touch or nearly touch. duplicate is two contours that are the same up to 0.001 mm, the second above the first, whichever way they run. overlap is contours that run along each other, or one along itself, for the length given. self_crossing is a contour that crosses or touches itself, count times. tiny is a contour with count segments shorter than smallest; length is the shortest. outside is an object that reaches past the edge of its sheet, by the distance given, or is entirely off it. at is the place, or the first or worst of several. objects are what other commands take; contours say where in them it is, as query.segments counts them. Hidden and locked layers are looked at too, and each sheet by itself. Contours that cross each other are not told of. path.remove-doubled removes duplicates and overlaps.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | default all | Only these objects: ids, selected, or filters such as "layer=Cut". |
| `only` | open\|gap\|duplicate\|overlap\|self_crossing\|tiny\|outside | can be repeated | Look only for these kinds of findings. |
| `gap` | number | mm, at least 0, default 0.01 | Open ends up to this far apart are a gap. |
| `smallest` | number | mm, at least 0, default 0.01 | Segments shorter than this are tiny. |
| `limit` | integer | at least 1 and at most 1024, default 100 | The most findings of each kind in the result. |

| Result | Type | Notes | |
|---|---|---|---|
| `total` | integer | required | How many findings there are. |
| `counts` | object | required | How many there are of each kind. |
| `findings` | object | required, can be repeated | By kind, the first of each: kind, at, objects, and what the kind has. |
| `complete` | true\|false | required | False if there was too much to look at everything. |

### project.close

Close the project for everybody.

```
hobel project close <project.hbl>
```

Only for the client that owns the session. Refused with clients_attached or unsaved_changes unless the arguments allow for them. Both list the other clients and what they are doing. Commands that are running or waiting are cancelled.

| Argument | Type | Notes | |
|---|---|---|---|
| `save` | true\|false | default false | Save first. |
| `discard` | true\|false | default false | Lose unsaved changes. |
| `disconnect` | integer | at least 1, can be repeated, default  | Numbers of other clients that may be disconnected. |
| `path` | file |  | With save: the path the project is believed to have, as for project.save. |

| Result | Type | Notes | |
|---|---|---|---|
| `notes` | object | can be repeated | What the person should know about the saved file: code and message. With rights_not_kept the system did not let it keep all the access rights of the file that it replaced. Absent if there is nothing. |

### project.export

Write a sheet as an SVG or DXF file for other programs.

```
hobel project export <project.hbl>
```

Sizes are in mm. Layers keep their names, order and colours, and what is hidden or locked, as far as the format can hold it. With objects, layers without any of them are left out. DXF has no curves here: they become arcs within 0.001 mm. The project does not change, and exporting is not saving. Refused with already_exists if there is a file and overwrite is not given.

| Argument | Type | Notes | |
|---|---|---|---|
| `sheet` | id | required | The sheet. |
| `file` | file | required | The file to write. |
| `objects` | selector |  | Only these objects of the sheet: ids, selected, or filters such as "layer=Cut closed". |
| `format` | svg\|dxf |  | Needed if the name of the file does not end with one of these. |
| `overwrite` | true\|false | default false | Replace the file if it exists. Only if the person asked for it. |

| Result | Type | Notes | |
|---|---|---|---|
| `file` | text | required | The file that was written. |
| `format` | text | required | Its format. |
| `total` | integer | required | How many objects are in it. Groups count as one. |
| `notes` | object | required, can be repeated | The first 1024 kinds of things that the file holds in another way than the project: code, what, count and message. |
| `notes_total` | integer | required | How many kinds there are. |

### project.history

List the steps that undo and redo move over.

```
hobel project history <project.hbl>
```

| Result | Type | Notes | |
|---|---|---|---|
| `steps` | object | required, can be repeated | Oldest first: command and author. |
| `cursor` | integer | required | How many steps are applied. Those after it can be redone. |

### project.import

Put the content of a drawing file on a sheet: SVG, DXF, DWG, PDF, AI, EPS, CDR or WMF.

```
hobel project import <project.hbl>
```

The format is recognised by the content of the file. New layers come on top, in the order of the file, and have its colours and what is hidden and locked there. A layer that others are merged into stays as it is, so hidden objects can become visible. Objects on no layer come to one named after the file. Nothing is joined, closed or cleaned up: a filled shape that the file leaves open stays open. Only in EPS and PostScript files a contour is closed if it ends exactly where it begins, as many programs write closed ones like that, and also a filled one whose own path cannot be had, as on a page that is scaled by its device. Refused with unknown_units if neither the file nor units says how large it is; the data of the error then has min and max in units of the file. A point is 1/72 inch and a pixel 1/96. The lower left corner of a PDF page comes to 0,0. If the drawing on it is not at full size, use transform.scale afterwards. AI files of Illustrator 9 and later can be read if they were saved with PDF content, and are refused with no_pdf_content otherwise. Older ones are read too, and keep the coordinates of the file. EPS and PostScript files need Ghostscript: without it they are refused with missing_converter. They keep the coordinates of the file, and count as PDF files for page and layers_by. DWG files need LibreDWG in the same way. A note with the code not_converted says what it left out, and one with converter_errors that it could not read all of the file. CDR files of CorelDRAW need cdr2xhtml from libcdr, or Inkscape, which reads only the first page. These often lose the filling of a shape, so shapes with neither a line nor a filling are taken too, with a note with the code unpainted. WMF files have one layer for each colour. Many of them do not say how large they are and need units.

| Argument | Type | Notes | |
|---|---|---|---|
| `sheet` | id | required | The sheet it goes on. |
| `file` | file | required | The SVG, DXF, DWG, PDF, AI, EPS, PostScript, CDR or WMF file. |
| `units` | mm\|cm\|m\|inch\|foot\|point\|pixel |  | What one unit of the file is. Counts before what the file says, and is needed if the file does not say it. |
| `page` | integer | at least 1 | Which page of a PDF, PostScript or CDR file. Without it the first. |
| `layers_by` | file\|colour | default file | What makes the layers of a PDF or AI file: those of the file, or one for each colour of lines and fillings. Pages without layers are always sorted by colour. |
| `same_layers` | merge\|new | default merge | What to do with a layer whose name the sheet has already: merge its objects into that one, or make a new one. |
| `at` | x,y | mm | Where the lower left corner of the content goes. Without it the content keeps the coordinates of the file. |

| Result | Type | Notes | |
|---|---|---|---|
| `total` | integer | required | How many objects there are. |
| `ids` | id | required, can be repeated | The first 1024 of the new objects. |
| `layers` | object | required, can be repeated | The first 1024 layers of the file, bottom to top: id, name, new, and objects, the number of them. |
| `layers_total` | integer | required | How many layers there are. |
| `notes` | object | required, can be repeated | The first 1024 kinds of things that are not here as they were in the file: code, what, count and message. |
| `notes_total` | integer | required | How many kinds there are. |
| `min` | x,y | mm | Lower left corner, if there are any objects. |
| `max` | x,y | mm | Upper right corner, if there are any objects. |
| `pages` | integer |  | How many pages a PDF, PostScript or CDR file has. |
| `takes_layers_by` | true\|false | required | Whether layers_by makes a difference for this kind of file. |

Changes the document. One undo step.

### project.info

Show the project, its sheets and their layers.

```
hobel project info <project.hbl>
```

| Result | Type | Notes | |
|---|---|---|---|
| `name` | text | required | Project name. |
| `units` | mm\|in | required | Units for showing lengths. Stored lengths are always mm. |
| `size` | WxH | required, mm | Size of new sheets. |
| `sheets` | object | required, can be repeated | In tab order: id, name, size, active layer, and layers from bottom to top with id, name, colour, visible, locked and the number of objects. |

### project.new

Start a project with one sheet and one layer.

```
hobel project new <project.hbl>
```

The file is written by the first project.save.

| Argument | Type | Notes | |
|---|---|---|---|
| `size` | WxH | mm, above 0 and at most 1e+06, default 2500x1250 | Width and height of the sheet, and of sheets added later. |

### project.open

Open the project file.

```
hobel project open <project.hbl>
```

| Result | Type | Notes | |
|---|---|---|---|
| `notes` | object | required, can be repeated | What the person should know about the file: code, message, entry, the first objects it is about, their total, and whether it was repaired. |
| `read_only` | text |  | Why this project cannot be saved or changed. Absent if it can. |

### project.recover

Open a project with the changes that a crash left unsaved.

```
hobel project recover <project.hbl>
```

With its undo history. The file is not touched before project.save, which the command line does at once. Needed if project.open is refused with recovery_required. To give the changes up, close the project with discard. Refused with not_found if there is nothing to recover, where data.moved_to names the file if a project.save-as had just moved it there and data.also_moved_to lists older ones of which the same is true, and with damaged if what is there cannot be read. After that project.open works again.

| Result | Type | Notes | |
|---|---|---|---|
| `interrupted` | text |  | The command that was running when the program ended. It changed nothing. |
| `notes` | object | can be repeated | What the person should know: code and message. With save_unconfirmed the program ended during a project.save-as to path, and the project stays where it was. |

### project.redo

Redo the step undone last.

```
hobel project redo <project.hbl>
```

Counts as a change: the revision advances. Ids taken by an undone step are not given out again. Refused with no_history when there is nothing to move over.

| Result | Type | Notes | |
|---|---|---|---|
| `step` | text | required | The command that was redone. |

Changes the document. One undo step.

### project.save

Save the project to its file.

```
hobel project save <project.hbl>
```

Refused with file_changed if another program changed or removed the file since it was opened or saved, with already_exists if the first save finds a file there, with path_changed if the project has another path, and with no_path if it has none yet: then use project.save-as.

| Argument | Type | Notes | |
|---|---|---|---|
| `overwrite` | true\|false | default false | Replace a file that another program changed or made. Only if the person asked for it. |
| `path` | file |  | The path the project is believed to have. It is never renamed: with another path nothing is saved. |

| Result | Type | Notes | |
|---|---|---|---|
| `path` | text | required | The file that was written. |
| `notes` | object | can be repeated | What the person should know about the saved file: code and message. With rights_not_kept the system did not let it keep all the access rights of the file that it replaced. Absent if there is nothing. |

### project.save-as

Save the project to another file and go on with that one.

```
hobel project save-as <project.hbl>
```

The old file stays as it was last saved. Refused with already_exists if there is a file, and with busy if another program has that project open.

| Argument | Type | Notes | |
|---|---|---|---|
| `path` | file | required | The new file, as an absolute path. |
| `overwrite` | true\|false | default false | Replace a file that another program changed or made. Only if the person asked for it. |

| Result | Type | Notes | |
|---|---|---|---|
| `path` | text | required | The file that was written. |
| `notes` | object | can be repeated | What the person should know about the saved file: code and message. With rights_not_kept the system did not let it keep all the access rights of the file that it replaced. Absent if there is nothing. |

### project.undo

Undo the last step.

```
hobel project undo <project.hbl>
```

Counts as a change: the revision advances. Ids taken by an undone step are not given out again. Refused with no_history when there is nothing to move over.

| Result | Type | Notes | |
|---|---|---|---|
| `step` | text | required | The command that was undone. |

Changes the document. One undo step.

## query

### query.bounds

Give the box around the objects a selector names.

```
hobel query bounds <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |

| Result | Type | Notes | |
|---|---|---|---|
| `count` | integer | required | How many objects. |
| `min` | x,y | mm | Lower left corner, if there are any objects. |
| `max` | x,y | mm | Upper right corner, if there are any objects. |

### query.children

Give the ids of the objects directly inside a group.

```
hobel query children <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | The object, also one inside a group. |
| `offset` | integer | at least 0, default 0 | Where the page starts, counted from 0. |
| `limit` | integer | at least 1 and at most 1024, default 1024 | The most items on the page. |

| Result | Type | Notes | |
|---|---|---|---|
| `total` | integer | required | How many there are in all. |
| `offset` | integer | required | Where this page starts. |
| `ids` | id | required, can be repeated | In drawing order, from the bottom. |

### query.find

Give the ids of the objects a selector names.

```
hobel query find <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `offset` | integer | at least 0, default 0 | Where the page starts, counted from 0. |
| `limit` | integer | at least 1 and at most 1024, default 1024 | The most items on the page. |

| Result | Type | Notes | |
|---|---|---|---|
| `total` | integer | required | How many there are in all. |
| `offset` | integer | required | Where this page starts. |
| `ids` | id | required, can be repeated | In document order. |

### query.get

Describe one object without its coordinates.

```
hobel query get <project.hbl>
```

closed is true when every contour is closed. kind is the most specific one, so a circle is not called an ellipse. bounds has min and max corners in mm. shape holds the parameters as the .hbl format names them, with the matrix [a,b,c,d,e,f] from their local coordinates to the sheet. The curve of a curvetext is only described: closed, segments and its length before the matrix. An object of a kind that only a newer version knows is unknown: stored_kind names it, and it can be transformed, if its shape has a matrix, and made an ordinary path with arrange.convert-to-path. An object of a known kind has stored_kind too if its shape has something that only a newer version knows.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | The object, also one inside a group. |

| Result | Type | Notes | |
|---|---|---|---|
| `object` | object | required | id, sheet, layer, kind, closed, contours, segments and bounds; group if it is inside one; children for a group; shape for a live shape or text, with stored_kind if this version cannot edit it. |

### query.list

Describe the objects a selector names.

```
hobel query list <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `offset` | integer | at least 0, default 0 | Where the page starts, counted from 0. |
| `limit` | integer | at least 1 and at most 1024, default 1024 | The most items on the page. |

| Result | Type | Notes | |
|---|---|---|---|
| `total` | integer | required | How many there are in all. |
| `offset` | integer | required | Where this page starts. |
| `objects` | object | required, can be repeated | In document order, each as query.get describes it. |

### query.measure

Count and measure the contours of the objects a selector names.

```
hobel query measure <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |

| Result | Type | Notes | |
|---|---|---|---|
| `count` | integer | required | How many objects. |
| `contours` | integer | required | All contours. |
| `open` | integer | required | Open contours. |
| `closed` | integer | required | Closed contours. |
| `segments` | integer | required | All segments. |
| `length` | number | required, mm | Total length of the contours. |

### query.nodes

List the nodes of a path with their handles.

```
hobel query nodes <project.hbl>
```

Nodes and segments are counted from 0 through the whole path, contour by contour, and segments as query.segments lists them. A closed contour has as many nodes as segments, an open one has one more. A node is smooth if the path goes on in the same direction, and symmetric if both handles are equally long as well. For a group, name a path in it.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | A path. One in a group can be named too. |
| `offset` | integer | at least 0, default 0 | Where the page starts, counted from 0. |
| `limit` | integer | at least 1 and at most 1024, default 1024 | The most items on the page. |

| Result | Type | Notes | |
|---|---|---|---|
| `total` | integer | required | How many there are in all. |
| `offset` | integer | required | Where this page starts. |
| `nodes` | object | required, can be repeated | In order: node, contour, closed, at, type, which is end, corner, smooth or symmetric, segment for the one that starts there, and the handles in and out where that side is a curve. |

### query.segments

List the segments of an object with their coordinates.

```
hobel query segments <project.hbl>
```

For a group, the segments of every path in it, each naming its path. contour counts from 0 within the path. A bulge is the tangent of a quarter of the arc's angle, positive for counter-clockwise.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | The object, also one inside a group. |
| `offset` | integer | at least 0, default 0 | Where the page starts, counted from 0. |
| `limit` | integer | at least 1 and at most 1024, default 1024 | The most items on the page. |

| Result | Type | Notes | |
|---|---|---|---|
| `total` | integer | required | How many there are in all. |
| `offset` | integer | required | Where this page starts. |
| `segments` | object | required, can be repeated | In drawing order: object, contour, closed, kind, from, to, and bulge for an arc or controls for a cubic. |

## selection

### selection.get

List what is selected in the window.

```
hobel selection get <project.hbl>
```

Refused with no_gui if no window shows the project, and with selection_changed if the selection is no longer at the given generation.

| Argument | Type | Notes | |
|---|---|---|---|
| `generation` | integer | at least 0 | The generation of the first page, for the pages after it. |
| `offset` | integer | at least 0, default 0 | Where the page starts, counted from 0. |
| `limit` | integer | at least 1 and at most 1024, default 1024 | The most items on the page. |

| Result | Type | Notes | |
|---|---|---|---|
| `total` | integer | required | How many there are in all. |
| `offset` | integer | required | Where this page starts. |
| `ids` | id | required, can be repeated | The selected objects, sorted as text. |
| `generation` | integer | required | Grows whenever other objects are selected. |

### selection.set

Select other objects in the window.

```
hobel selection set <project.hbl>
```

Takes either ids or select. Ids that are gone or inside a group are ignored and reported; in select they are refused. Returns the first page, as selection.get does. Refused with no_gui if no window shows the project. Not an undo step.

| Argument | Type | Notes | |
|---|---|---|---|
| `ids` | id | can be repeated | The objects to select, none to clear. |
| `select` | selector |  | Which objects to select. |

| Result | Type | Notes | |
|---|---|---|---|
| `total` | integer | required | How many there are in all. |
| `offset` | integer | required | Where this page starts. |
| `ids` | id | required, can be repeated | The selected objects, sorted as text. |
| `generation` | integer | required | Grows whenever other objects are selected. |
| `ignored` | object |  | With ids: the total and the ids that were not selected. |

## shape

### shape.curvetext

Change a text along a curve, its font, its curve or its place on it.

```
hobel shape curvetext <project.hbl>
```

What is not given stays, and so does the matrix: the values are those that query.get shows, before the matrix turns or scales them. Without along it stays on the curve it has, which moved and turned with it. Sizes and distances are those before its matrix, as query.get gives them; a new curve is taken as it is on the sheet. A weight or italic without a style empties the style, which would decide alone. Refused like draw.curvetext.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | The shape, on a layer or in a group. |
| `text` | text |  | The text, without a line break. |
| `family` | text |  | An installed font family. Any name of the font will do, in any language. |
| `style` | text |  | A style of the family. Empty: weight and italic choose. |
| `weight` | integer | at least 1 and at most 1000 | From 1 to 1000: 400 is regular, 700 bold. |
| `italic` | true\|false |  | Italic or oblique letters. |
| `em` | number | mm, above 0 and at most 1e+09 | Height of the em square. |
| `align` | left\|center\|right |  | On an open curve the text begins at its start, sits in its middle or ends at its end. On a closed one that is all about its start point. |
| `letter_spacing` | number | at least -1 and at most 10 | Extra distance between neighbouring letters, as a multiple of em. |
| `along` | id |  | The path to stand on. The text keeps a copy of it. |
| `contour` | integer | at least 0 | Which contour of that path, from 0. Needed only if it has several. |
| `offset` | number | mm, at least -1e+09 and at most 1e+09 | How far the text moves on along the curve, in the direction it reads. |
| `side` | left\|right |  | The side of the curve, seen along its direction. On the right the text reads against that direction. |
| `distance` | number | mm, at least -1e+09 and at most 1e+09 | From the curve to the baseline. Below zero the baseline is across the curve. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The object. |

Changes the document. One undo step.

### shape.ellipse

Change the radii of a circle or an ellipse.

```
hobel shape ellipse <project.hbl>
```

What is not given stays, and so does the matrix: the values are those that query.get shows, before the matrix turns or scales them. The centre stays. A circle has two equal radii, so give both to keep it one.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | The shape, on a layer or in a group. |
| `rx` | number | mm, above 0 and at most 1e+09 | Radius along x. |
| `ry` | number | mm, above 0 and at most 1e+09 | Radius along y. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The object. |

Changes the document. One undo step.

### shape.polygon

Change the numbers of a regular polygon.

```
hobel shape polygon <project.hbl>
```

What is not given stays, and so does the matrix: the values are those that query.get shows, before the matrix turns or scales them. The centre stays.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | The shape, on a layer or in a group. |
| `radius` | number | mm, above 0 and at most 1e+09 | Distance from the centre to the vertices. |
| `vertices` | integer | at least 3 and at most 10000 | Number of vertices. |
| `angle` | number | degrees, at least -360 and at most 360 | Direction of the first vertex. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The object. |

Changes the document. One undo step.

### shape.rectangle

Change the size or the corners of a rectangle.

```
hobel shape rectangle <project.hbl>
```

What is not given stays, and so does the matrix: the values are those that query.get shows, before the matrix turns or scales them. The lower left corner stays.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | The shape, on a layer or in a group. |
| `width` | number | mm, above 0 and at most 1e+09 | Width. |
| `height` | number | mm, above 0 and at most 1e+09 | Height. |
| `radius` | number | mm, at least 0 and at most 1e+09 | Radius of the corners, at most half the shorter side. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The object. |

Changes the document. One undo step.

### shape.star

Change the numbers of a star.

```
hobel shape star <project.hbl>
```

What is not given stays, and so does the matrix: the values are those that query.get shows, before the matrix turns or scales them. The centre stays.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | The shape, on a layer or in a group. |
| `outer` | number | mm, above 0 and at most 1e+09 | Distance from the centre to the tips. |
| `inner` | number | mm, above 0 and at most 1e+09 | Distance to the valleys, below outer. |
| `tips` | integer | at least 3 and at most 10000 | Number of tips. |
| `angle` | number | degrees, at least -360 and at most 360 | Direction of the first tip. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The object. |

Changes the document. One undo step.

### shape.text

Change a text, its font or its numbers.

```
hobel shape text <project.hbl>
```

What is not given stays, and so does the matrix: the values are those that query.get shows, before the matrix turns or scales them. The anchor stays. A weight or italic without a style empties the style, which would decide alone. The letters are made again with the font that is installed now, so a text whose font is missing takes no change without another family. Refused like draw.text.

| Argument | Type | Notes | |
|---|---|---|---|
| `object` | id | required | The shape, on a layer or in a group. |
| `text` | text |  | The text, lines separated by LF. |
| `family` | text |  | An installed font family. Any name of the font will do, in any language. |
| `style` | text |  | A style of the family. Empty: weight and italic choose. |
| `weight` | integer | at least 1 and at most 1000 | From 1 to 1000: 400 is regular, 700 bold. |
| `italic` | true\|false |  | Italic or oblique letters. |
| `em` | number | mm, above 0 and at most 1e+09 | Height of the em square. |
| `align` | left\|center\|right |  | Which point of every line lies at x: its left end, its middle or its right end. |
| `letter_spacing` | number | at least -1 and at most 10 | Extra distance between neighbouring letters, as a multiple of em. |
| `line_spacing` | number | above 0 and at most 10 | From one baseline to the next, as a multiple of em. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The object. |

Changes the document. One undo step.

## sheet

### sheet.add

Add a sheet with one empty layer.

```
hobel sheet add <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `name` | text |  | Name. If none is given, "Sheet N" with the smallest N not taken. |
| `size` | WxH | mm, above 0 and at most 1e+06 | Width and height. If none is given, the project's size. |
| `position` | integer | at least 0 | Place in the tab order, from 0. If none is given, last. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The new sheet. |
| `layer` | id | required | Its layer, which is active. |

Changes the document. One undo step.

### sheet.duplicate

Copy a sheet with its layers and objects.

```
hobel sheet duplicate <project.hbl>
```

Everything in the copy gets a new id. Its active layer is the copy of the original's.

| Argument | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The sheet to copy. |
| `name` | text |  | Name. If none is given, the original's name with " copy N". |
| `position` | integer | at least 0 | Place in the tab order, from 0. If none is given, after the original. |

| Result | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The copy. |
| `layers` | id | required, can be repeated | The copy's layers, bottom to top. |

Changes the document. One undo step.

### sheet.remove

Remove a sheet with everything on it. The last one stays.

```
hobel sheet remove <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The sheet to remove. |

Changes the document. One undo step.

### sheet.rename

Rename a sheet.

```
hobel sheet rename <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The sheet. |
| `name` | text | required | The new name. |

Changes the document. One undo step.

### sheet.reorder

Move a sheet in the tab order.

```
hobel sheet reorder <project.hbl>
```

| Argument | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The sheet. |
| `position` | integer | required, at least 0 | Its new place, from 0 to the number of sheets less one. |

Changes the document. One undo step.

### sheet.resize

Change the size of a sheet.

```
hobel sheet resize <project.hbl>
```

Objects keep their coordinates, so some may end up off the sheet.

| Argument | Type | Notes | |
|---|---|---|---|
| `id` | id | required | The sheet. |
| `size` | WxH | required, mm, above 0 and at most 1e+06 | Width and height. |

Changes the document. One undo step.

## svg

### svg.copy

Give objects as SVG, for the clipboard.

```
hobel svg copy <project.hbl>
```

The SVG is that of a project file, with live shapes, texts and groups, in mm and with the coordinates of the sheet. It has the layers of the objects with their settings, and other programs show it too. All objects have to be on one sheet. Refused with not_found if the selector names none, with wrong_sheet if they are on several, and with limit if the SVG is too large for a message: then give a file.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `file` | file |  | A new file for the SVG instead of the result, for one that is too large for a message. |

| Result | Type | Notes | |
|---|---|---|---|
| `total` | integer | required | How many top-level objects were copied. |
| `svg` | text |  | The SVG, unless it went to a file. |

### svg.cut

Give objects as SVG, for the clipboard, and delete them.

```
hobel svg cut <project.hbl>
```

The SVG is that of a project file, with live shapes, texts and groups, in mm and with the coordinates of the sheet. It has the layers of the objects with their settings, and other programs show it too. All objects have to be on one sheet. Refused with not_found if the selector names none, with wrong_sheet if they are on several, and with limit if the SVG is too large for a message: then give a file. Refused with locked if one of them is on a locked layer. After a refusal nothing is deleted. A preview deletes nothing, but gives the SVG or writes the file.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `file` | file |  | A new file for the SVG instead of the result, for one that is too large for a message. |

| Result | Type | Notes | |
|---|---|---|---|
| `total` | integer | required | How many top-level objects were copied. |
| `svg` | text |  | The SVG, unless it went to a file. |

Changes the document. One undo step.

### svg.paste

Put SVG from the clipboard on a sheet.

```
hobel svg paste <project.hbl>
```

SVG of svg.copy keeps everything. A live shape or text that another program changed becomes an ordinary path as it looks there, with the note not_live. Any other SVG is read as by project.import, but a pixel is 1/96 inch if the size is in pixels. Refused with locked if one of the layers is, with empty if there is nothing to paste, with not_svg or damaged, and with limit or out_of_range if it is too much. After a refusal nothing is pasted.

| Argument | Type | Notes | |
|---|---|---|---|
| `on` | id | required | The layer that it goes on top of. |
| `svg` | text |  | The SVG, of svg.copy or of any program. |
| `file` | file |  | A file with the SVG instead, for one that is too large for a message. |
| `to_its_layers` | true\|false | default false | Put each object on the layer with the name it came from, on the sheet of the layer "on". That one gets only what the SVG has on no layer. A layer that the sheet lacks is made with its colour and settings, above the others. |
| `centre` | x,y | mm | Where the middle of everything goes. Without it nothing moves. |

| Result | Type | Notes | |
|---|---|---|---|
| `total` | integer | required | How many top-level objects were pasted. |
| `ids` | id | required, can be repeated | The first 1024 of them. |
| `layers` | object | required, can be repeated | The first 1024 layers that got something: id, name, new, visible, and objects, the number of them. |
| `layers_total` | integer | required | How many of these there are. |
| `notes` | object | required, can be repeated | The first 1024 kinds of things that are not as they were in the SVG: code, what, count and message. |
| `notes_total` | integer | required | How many kinds there are. |

Changes the document. One undo step.

## transform

### transform.align

Line up an edge or the centre of each object.

```
hobel transform align <project.hbl>
```

What moves goes by the box around its contours, and along one axis only, except with centre. Together is the box around the objects of all sheets. An object without contours stays where it is if it moves by itself. So does what is there already, to a millionth of a millimetre. Groups move with everything in them. A live shape or text keeps its parameters and the transform goes into its matrix. Refused with locked if an object is on a locked layer, with out_of_range if a coordinate would end beyond 1e9 mm, and with degenerate if a contour would shrink to a point.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `edge` | left\|centre-x\|right\|bottom\|centre-y\|top\|centre | required | Which edge or centre. centre is both ways at once. |
| `to` | together\|sheet | default together | With the box around all the objects, or with each one's sheet. |
| `as` | each\|group | default each | Each object by itself, or all those on one sheet as a group, which keeps their places in relation to each other. |

Changes the document. One undo step.

### transform.array

Make copies of objects in a grid or round a centre.

```
hobel transform array <project.hbl>
```

The original stays as the first item, and its copies go directly above it, in order: a grid row by row from the original, a circle in the direction of step. Copies get new ids at every depth, returned as ids. Refused with missing_argument without spacing for a grid larger than one, or without centre for a circle, and with out_of_range for more than 10000 copies in all, or if the project would then hold more than 1,000,000 objects or 4,000,000 segments, groups' contents included. Groups move with everything in them. A live shape or text keeps its parameters and the transform goes into its matrix. Refused with locked if an object is on a locked layer, with out_of_range if a coordinate would end beyond 1e9 mm, and with degenerate if a contour would shrink to a point.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `kind` | grid\|circle | required | A grid along x and y, or a circle. |
| `columns` | integer | at least 1 and at most 10001, default 1 | Grid: how many along x, the original included. |
| `rows` | integer | at least 1 and at most 10001, default 1 | Grid: how many along y, the original included. |
| `spacing` | x,y | mm | Grid: from one copy to the next along x and y. Negative goes left or down. |
| `count` | integer | at least 2 and at most 10001, default 2 | Circle: how many, the original included. |
| `centre` | x,y | mm | Circle: the point to turn about. |
| `step` | number | degrees, at least -360 and at most 360 | Circle: the angle from one copy to the next, counter-clockwise. Left out, a full turn shared out evenly. |
| `turn` | true\|false | default true | Circle: turn the copies with the circle, or keep them upright. |

| Result | Type | Notes | |
|---|---|---|---|
| `ids` | id | can be repeated | The copies, object by object, in order. |

Changes the document. One undo step.

### transform.distribute

Space objects evenly along x or y.

```
hobel transform distribute <project.hbl>
```

The objects are taken in the order of their centres along the axis. The first and the last stay where they are, so fewer than three change nothing. Gaps can come out negative when the objects are wider than the space between the first and the last. Groups move with everything in them. A live shape or text keeps its parameters and the transform goes into its matrix. Refused with locked if an object is on a locked layer, with out_of_range if a coordinate would end beyond 1e9 mm, and with degenerate if a contour would shrink to a point.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `axis` | x\|y | required | Along which axis. |
| `by` | centres\|gaps | default centres | Equal steps between the centres, or equal gaps between the boxes. |

Changes the document. One undo step.

### transform.mirror

Mirror objects in a line through a point.

```
hobel transform mirror <project.hbl>
```

Lines along the axes and the diagonals give exact results. Groups move with everything in them. A live shape or text keeps its parameters and the transform goes into its matrix. Refused with locked if an object is on a locked layer, with out_of_range if a coordinate would end beyond 1e9 mm, and with degenerate if a contour would shrink to a point.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `angle` | number | degrees, at least -360 and at most 360, default 90 | Direction of the line from +x. 90 swaps left and right, 0 top and bottom. |
| `about` | x,y | mm | The fixed point. Left out, the centre of the box around the objects. |

Changes the document. One undo step.

### transform.move

Move objects.

```
hobel transform move <project.hbl>
```

Groups move with everything in them. A live shape or text keeps its parameters and the transform goes into its matrix. Refused with locked if an object is on a locked layer, with out_of_range if a coordinate would end beyond 1e9 mm, and with degenerate if a contour would shrink to a point.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `by` | x,y | required, mm | How far, along x and y. |

Changes the document. One undo step.

### transform.rotate

Turn objects about a point.

```
hobel transform rotate <project.hbl>
```

Quarter and half turns are exact. Groups move with everything in them. A live shape or text keeps its parameters and the transform goes into its matrix. Refused with locked if an object is on a locked layer, with out_of_range if a coordinate would end beyond 1e9 mm, and with degenerate if a contour would shrink to a point.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `angle` | number | required, degrees, at least -360 and at most 360 | How far, counter-clockwise. |
| `about` | x,y | mm | The fixed point. Left out, the centre of the box around the objects. |

Changes the document. One undo step.

### transform.scale

Scale objects about a point.

```
hobel transform scale <project.hbl>
```

Arcs stay arcs when both factors are the same, and become cubic curves within 0.001 mm otherwise. transform.mirror mirrors. Groups move with everything in them. A live shape or text keeps its parameters and the transform goes into its matrix. Refused with locked if an object is on a locked layer, with out_of_range if a coordinate would end beyond 1e9 mm, and with degenerate if a contour would shrink to a point.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `x` | number | required, above 0 and at most 1e+06 | Factor along x. |
| `y` | number | above 0 and at most 1e+06 | Factor along y. Left out, the same as x. |
| `about` | x,y | mm | The fixed point. Left out, the centre of the box around the objects. |

Changes the document. One undo step.

### transform.skew

Slant objects about a point.

```
hobel transform skew <project.hbl>
```

Both at once: a point moves right by its height above the fixed point times tan(x), and up by its distance to the right of it times tan(y). Arcs become cubic curves within 0.001 mm. Refused with degenerate if the two angles flatten everything onto a line, as 45 and 45 do. Groups move with everything in them. A live shape or text keeps its parameters and the transform goes into its matrix. Refused with locked if an object is on a locked layer, with out_of_range if a coordinate would end beyond 1e9 mm, and with degenerate if a contour would shrink to a point.

| Argument | Type | Notes | |
|---|---|---|---|
| `objects` | selector | required | Which objects: ids, selected, or filters such as "layer=Cut closed size<10". |
| `x` | number | degrees, at least -85 and at most 85, default 0 | Angle by which vertical lines lean, positive to the right. |
| `y` | number | degrees, at least -85 and at most 85, default 0 | Angle by which horizontal lines lean, positive upwards. |
| `about` | x,y | mm | The fixed point. Left out, the centre of the box around the objects. |

Changes the document. One undo step.

## view

### view.render

Draw a sheet, or a part of it, as a PNG picture.

```
hobel view render <project.hbl>
```

Contours are lines in the colours of their layers, and hidden layers are left out. Objects smaller than a pixel are dots. Members of groups have no labels. For a closer look, show a smaller part. The project does not change.

| Argument | Type | Notes | |
|---|---|---|---|
| `sheet` | id | required | The sheet. |
| `around` | selector |  | Show only the part of the sheet where these objects are: ids, selected, or filters such as "layer=Cut". |
| `min` | x,y | mm | Show only a part of the sheet: its lower left corner. Needs max. |
| `max` | x,y | mm | The upper right corner of that part. |
| `pixels` | integer | at least 64 and at most 4096, default 1024 | The longer side of the picture. |
| `labels` | true\|false | default false | Write the ids beside the objects. |
| `grid` | true\|false | default false | Draw a grid with coordinates in mm. |
| `file` | file |  | The .png file to write. Without it the picture is in the result. |
| `overwrite` | true\|false | default false | Replace the file if it exists. Only if the person asked for it. |

| Result | Type | Notes | |
|---|---|---|---|
| `file` | text |  | The file that was written. |
| `image` | text |  | The PNG file as Base64, if none was written. |
| `width` | integer | required | Of the picture, in pixels. |
| `height` | integer | required | Of the picture, in pixels. |
| `min` | x,y | required, mm | The place at the lower left corner of the picture. |
| `max` | x,y | required, mm | The place at its upper right corner. |
| `labels_left_out` | integer | required | How many ids had no room. |
