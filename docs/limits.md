# What a limit means

Wherever HobelCAM compares a length or an angle with a number, the words say whether the number
itself is included. This holds for the window, the command line and agents alike.

| Words | The number itself | Example |
| --- | --- | --- |
| at most, up to, within, `<=` | included | Ends "up to 0.1 mm" apart: 0.1 mm is joined. |
| at least, `>=` | included | "At least 10 mm" from every part: 10 mm is far enough. |
| less than, below, smaller, shorter, flatter, nearer, `<` | not included | "Smaller than 6.35": a hole of 6.35 mm is not among them. |
| more than, above, larger, longer, `>` | not included | "Larger than 6.35": a hole of 6.35 mm is not among them either. |

So of `width<6.35`, `width<=6.35`, `width>=6.35` and `width>6.35` the two in the middle find a shape
that is 6.35 mm wide, wherever it lies on the sheet.

## When two numbers are the same

A computer works with about 16 digits. The width of a shape is the difference of two places, and
0.3 − 0.2 is 0.09999999999999998 there. Whether a gap of 0.1 mm were "up to 0.1 mm" would depend on
where it lies. So numbers that differ by less than any machine can notice count as the same:

| What is compared | Counts as the same up to |
| --- | --- |
| Lengths, distances and places | 0.000001 mm |
| Angles of corners | 0.0001 radians, about 0.006 degrees |

A gap of 0.1000005 mm is therefore still one of 0.1 mm, and a shape 6.3499995 mm wide is not smaller
than 6.35 mm. One of 6.3499 mm is.

Some questions are about shapes and not about a limit. They allow more:

| Question | Up to |
| --- | --- |
| Do two ends meet, where no gap is given? | 0.01 mm |
| Are two contours the same, is a line drawn twice? | 0.001 mm |
| How long may a stretch be that stays doubled? | 0.01 mm |

## Where which one applies

| Limit | Meaning |
| --- | --- |
| Largest gap when joining and closing, `gap` | Ends exactly that far apart are joined or closed. |
| Largest gap in Check Drawing, `gap` | Ends exactly that far apart are reported. |
| Smallest segment in Check Drawing, `smallest` | Only shorter ones are reported, not one of that length. |
| Largest angle for corners, `largest_angle` | A corner of exactly that angle is worked on, a flatter one is not. |
| Largest deviation from 90 degrees, `largest_deviation` | A corner exactly that far off is cut. |
| Safe distance of Chop Contour, `clearance` | A line may run exactly that far from a part, never nearer. |
| Safe distance of Cut Leftover, `distance` | The same. |
| Corner radius of a rectangle, `radius` | Half the shorter side is allowed, more is not. |
| How far to look from a point, `radius` | What lies exactly that far away is found. |
| Inner radius of a star, `inner` | Below the outer one: the same radius is refused. |
| Width, height and size in a selection | As written: `<`, `<=`, `>` or `>=`. |

The range of an argument in [commands.md](commands.md), such as "at least 0 and at most 100", is
compared exactly as typed, because nothing was worked out.

What is narrower than 0.000001 mm encloses nothing. When shapes are merged, the end of a very thin
drop is left out up to where its two sides are that far apart. Between two curves a part of its own
can be left out that is up to about 0.000003 mm wide. An offset that grows goes around that too,
one that shrinks keeps away from a gap as thin, and both leave out only what is no wider than
about 0.000002 mm.

## In the source

`src/geom/tolerance.h` has every tolerance once, with the reason for its size. `src/geom/compare.h`
is the only place that decides with them what is equal, "at most" or "less than". GCC, which Linux
and Windows build with, refuses `==` between decimal numbers in the program. No header but
`tolerance.h` may give a tolerance a name, and the source rules
(`tests/source_rules.cmake`) refuse a tolerance used in a comparison anywhere else, and in the code
that works on drawings also `<`, `<=`, `>` and `>=` beside a length or an angle. They know lengths
and angles by their names (`length`, `distance`, `radius`, `width`, `height`, `angle` and the like),
so a length under another name has to be noticed by a reader.

The last digit of what `sin`, `atan2` or `hypot` give differs from system to system. No result may
depend on it. So on Linux every test of a calculation also runs with a small library loaded before
the system's (`tests/support/last_digits.cpp`), which moves the last digit of such results and
changes how sums and products are rounded. A new test takes part by itself, unless it needs the
window, the host or the protocol. To see one of these runs by hand:

```
HOBEL_LAST_DIGITS=2 LD_PRELOAD=build/dev/liblast_digits.so build/dev/tests/tst_chop
```

Other numbers than 1 to 3 give other last digits. `-DHOBEL_LAST_DIGITS="1;2;3;4;5"` in the first
command of the build adds them to the tests.

These runs only tell what a test comes near to. A new function with a limit needs a test exactly at
that limit, at many places on the sheet and with a size like 0.1 or 6.35. One of 1.0 is no use:
computers store it exactly, and the last digit never matters. The same goes for a choice between two
equal things, such as the nearer of two places.
