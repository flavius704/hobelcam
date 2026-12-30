# The command line

```
hobel project new job.hbl --size 2500x1250
hobel draw circle job.hbl --on l1 --centre 50,50 --radius 5
hobel draw text job.hbl --on l1 --at 10,10 --em 20 --family "Noto Sans" --text "Oak"
hobel import job.hbl sign.dxf --sheet s1
hobel check job.hbl
hobel export job.hbl cut.dxf --sheet s1 --objects "layer=Cut"
hobel render job.hbl cut.png --sheet s1 --labels --grid
hobel query bounds job.hbl --objects "layer=l1" --json
hobel batch job.hbl < steps.jsonl
```

`hobel <group> <action> <project.hbl> [options]` runs one command. [commands.md](commands.md) lists
them all; `hobel <group> <action> --help` explains one. The names there are those of the protocol:
`layer.rename` becomes `layer rename`, and `corner_radius` becomes `--corner-radius`.

`hobel mcp --root <directory>` is something else: a server through which an AI agent works on
projects. See [mcp.md](mcp.md). A program built without it does not know the word.

## What is typed

- Options and the project can stand in any order. `--option value` and `--option=value` mean the same.
- An option that is true or false can stand alone and means true then: `--dry-run`. For false
  write `--visible false`.
- Give an option several times for a list. For an empty list write `--option=`. In a list of
  texts that is one empty text.
- Numbers have a decimal point, whatever the language of the computer: `--by 10.5,-3`,
  `--size 2500x1250`.
- After `--` nothing is an option any more, for a project whose name starts with a dash.
- Files are looked for from the current directory.
- Names and texts have to be UTF-8. A file whose name is not, as some old disks have them, needs
  another name first. `hobel` refuses such a command line with exit code 2. If the current folder or
  the target of a link has such a name, it refuses with `invalid_path`. So it does on Windows with a
  path that leads through a folder whose name ends with a dot or blank, which only other systems
  make: Windows would take another folder.
- `hobel import <project.hbl> <file>` is short for `hobel project import <project.hbl> --file <file>`,
  and `export` for `project export` in the same way. `hobel check <project.hbl>` is short for
  `hobel project check <project.hbl>`. That it found something is no failure: the exit code is 0, and
  `total` says how much there is.
- `hobel render <project.hbl> <file.png>` is short for
  `hobel view render <project.hbl> --file <file.png>`. Without a file the picture is in the result,
  which only `--json` prints.
- Fonts are those of the computer. No display is needed. A font that is not installed, or that
  lacks a letter, is refused; another one is never taken instead.

## Converters

Some files are read with programs of their own, which have to be installed:

- EPS and PostScript with [Ghostscript](https://ghostscript.com)
  (not those of Illustrator up to version 8, which `hobel` reads itself)
- DWG with `dwg2dxf` of [LibreDWG](https://www.gnu.org/software/libredwg/)
- CDR of CorelDRAW with `cdr2xhtml` of [libcdr](https://wiki.documentfoundation.org/DLP/Libraries/libcdr),
  or with [Inkscape](https://inkscape.org), which reads only the first page

`hobel` looks for them in the folders that the environment variable
`HOBEL_CONVERTERS` lists (separated as in `PATH`), then in `PATH`, then where installers usually put
them. If the program is missing, nothing is imported and the exit code is 3. If the project is open
in a window, the environment of the window counts.

What an EPS or PostScript file draws more than 1.4 km from its 0, 0 is missing.

## After a crash

`hobel unsaved` lists the projects with changes that were not saved because the computer or a part
of the program stopped, the latest first. `hobel project recover <project.hbl>` brings them back and
saves them. A project that never had a file (`untitled=true`) is recovered in the window. Projects
that are open are not listed. With `--json` the list is `projects`. `state` is one of these:

| `state` | |
|---|---|
| `unsaved` | They can be recovered. |
| `damaged` | Recovering puts the changes aside and says why. |
| `other_version` | Only the version of the program that wrote them can recover them. |
| `no_folder` | The folder of the project is not there, such as that of a disk that is not in. They can be recovered when it is back. |
| `other_file` | The project's file cannot be used as it is: a link or something else is in its place, it has a second name, or its folder cannot be entered. They can be recovered when that is put right. |
| `unreadable` | What was written down cannot be read, not even for which project it was: `path` is empty. |

For the last four, `record` is the file with the changes. The program never removes it by itself.

If they cannot be saved, for example because somebody has replaced or deleted the file, they stay in
this list. Then, and also instead of `recover`, three commands say what becomes of them:

- `hobel project save job.hbl --overwrite` writes them over the file that is there now.
- `hobel project save-as job.hbl --path other.hbl` writes the project with them to another file.
- `hobel project close job.hbl --discard` gives them up. The file stays as it is.

If the project was saved under another name just before the crash, `hobel` says so with the note
`saved_elsewhere`, whose `path` is that file. The changes belong to it, and are saved there:
`--overwrite` then does not hold, as it was meant for `job.hbl`, and `--discard` is refused with the
code `saved_elsewhere` if anything is unsaved. Name the other file to give them up.
If that file was changed since, nothing shows that the project was saved there, and if another
program has it open, or it has unsaved changes of its own, the project cannot go on there. The
changes are then those of `job.hbl`, also for `--discard`. The note `save_unconfirmed` says so, and
its `path` is the other file.

Every other command is refused with `recovery_required` and leaves them alone.

## When it is saved

- If no other program has the project open, `hobel` opens the file, runs the command and saves
  what changed. If anything fails, the file stays as it was. A command that only reads, or that
  has `--dry-run`, never writes.
- If another program has it open, the command runs there. The window shows it at once and can
  undo it. It is **not** saved then, and `hobel` says so. `hobel project save job.hbl` saves it.
- A file that another program changed meanwhile is not overwritten.

## What is printed

The result goes to stdout, everything else to stderr. Without `--json` it is text for people, and
its form may change. With `--json`:

- stdout has one line with a JSON object: the results that commands.md lists. For a command that
  changes the document also `revision`, `created`, `changed` and `deleted`, always complete.
- stderr has a JSON object on each line: `{"note":{"code":...,"message":...}}` for what one should
  know, and `{"error":{"code":...,"message":...}}` if it failed. An error can also have `hint`,
  `field` (the argument), `step` (of a batch, counted from 0) and `line` (of its input, counted from 1).
- `project open` and `project recover` give their notes as `notes` of the result instead, as long as
  they do not fail.
- If the command failed, stdout is empty.

If something is to be printed and stdout is closed or full, that is an error with the code
`cannot_write` and exit code 4. What the command changes is done all the same.

## Exit codes

| Code | Meaning |
| --- | --- |
| 0 | Done. |
| 1 | Refused: by the document, the file or a program that has it open. |
| 2 | The command line, or the input of `hobel batch`, is wrong. Nothing was opened. |
| 3 | A converter that the command needs is missing. |
| 4 | Internal error, or the project's process ended or did not answer. The command may have been carried out: look at the project first. |

## Many commands at once

`hobel batch <project.hbl>` reads one step from each line of its input, at most 8 MiB:

```
{"name":"layer.add","args":{"sheet":"s1","name":"Holes"}}
{"name":"draw.circle","args":{"on":"$0.id","centre":[20,20],"radius":3}}
{"name":"transform.array","args":{"objects":"$1.id","kind":"grid","columns":4,"rows":1,"spacing":[10,10]}}
```

Names and arguments are those of the protocol. Empty lines are skipped. `$0.id` is the result `id` of
the first step ([protocol.md](protocol.md), "References between batch steps"). Either all steps are done
or none, and they are undone together.

A batch also takes less memory than the same steps one by one. Undo has no limit. Each step keeps 16 bytes
for every object of the layers it changed, and the new or changed objects themselves, until the project is
closed: 2000 steps on a layer of 10,000 objects take about 300 MB, 10,000 objects drawn one by one about
800 MB. A batch counts as one step.
