# Working with an AI agent

`hobel mcp --root <directory>` is an MCP server. An agent such as Claude Code or Codex starts it and
then works on projects as a person does in the window: it opens and imports files, draws, moves,
checks sizes, saves and exports. Everything it does is one of the commands in
[commands.md](commands.md), so a person can see and undo it. A program built with
`-DHOBEL_MCP=OFF` has no such server.

## Setting it up

Claude Code, in the directory with the projects:

```
claude mcp add hobelcam -- /path/to/hobel mcp --root "$PWD"
```

Codex:

```
codex mcp add hobelcam -- /path/to/hobel mcp --root "$PWD"
```

Other programs need the same command and arguments in their list of stdio servers. Then ask, for
example: "Open sign.dxf in a new project, tell me what is wrong with it, and export the
layer Cut."

## What it may touch

- Only files in the directories given with `--root` and below them. Give the option several times
  for several directories. There is no default.
- This holds for every file an agent names, in each step of a batch too, and for the place where a
  save goes. Links are followed first: a link inside that leads outside is refused with
  `outside_roots`.
- A relative path starts from the first directory.
- If somebody saves the project outside these directories while the agent works on it, the agent
  loses its handle and is told why.
- An existing file is only replaced by an export, a picture or a save elsewhere if the agent asks for it with
  `overwrite`.

This keeps a mistaken agent within its bounds. It is no wall against another program on the same
computer that works against you: such a program could exchange a directory for a link between the
check and the use, and a hard link looks like any other file. An agent that can also run programs
by itself is not bound by this server at all.

## Projects and handles

- `project_open` and `project_new` give a handle, and every other tool takes it as `project`. An
  agent can have 32 of them.
- If a window has the project open, the agent works in that window's project. The person sees each
  step at once, and `get_selection` tells the agent what they have selected: "turn these by
  90 degrees" works. `project_close` then only ends the agent's part, and the project stays open.
- If nobody has it open, the server opens it. A person can open it in a window meanwhile, and it
  belongs to that window from then on.
- Nothing is written to the file before `project_save`. `project_close` refuses to lose unsaved
  changes unless `discard` is given.
- If the agent's program ends without closing, what was not saved is not in the file. It is in the
  recovery record, and the next one who opens the project is asked about it.
- A handle that was closed, or whose project ended, is refused with `unknown_project` and the reason.

## Tools

An agent gets 26 tools, which cover the usual work. `describe_commands` lists all other commands or
explains some of them, and `run_command` runs any. Both have the names and arguments of commands.md.

- A result is a JSON object, the same in `structuredContent` and as text. For a command that changes
  the project it has `revision`, `created`, `changed` and `deleted`.
- Lists are short: 50 entries unless the agent asks for more with `limit`. `total` says how many
  there are, and `offset` gives the next ones. If the lists of changed ids are cut, there is
  `truncated` with the `counts`, and `get_changed_ids` gives the rest until the next command. Other
  lists of ids in a result or in a step of a batch are cut as well, and `ids_total` says how many
  `ids` there were. In a batch `$0.ids` still means all of them.
- A refused command is a result with `isError` and
  `{"error":{"code":...,"message":...,"hint":...,"field":...,"step":...}}`. The document is as it was.
- `dry_run` shows what a command would do. `if_revision` refuses it if anybody changed the project
  since. An agent that shares a project with others should use it, also if the others are agents
  behind the same server: for a project they are one.
- `view_sheet` shows a sheet, or a part of it, as a picture: an image block beside the text, which
  says which place is at which corner. With `labels` the ids stand beside the objects, and with
  `grid` there are coordinates.
- `run_batch` makes one undo step of many commands, all or nothing.

## For those who write clients

- Both revisions 2026-07-28 and 2025-11-25 are served by the same process. A request with
  `io.modelcontextprotocol/protocolVersion` in `_meta` is of the first and needs nothing before it.
  `initialize` begins the second.
- One message is one line, at most 8 MiB. Lists of messages are refused.
- Calls for one project run in the order in which they came. Those for different projects do not
  wait for each other, so answers can come in another order than the requests.
- `notifications/cancelled` takes back a call that waits or runs. There is no answer to it then. If
  it was already done, it stays done.
- With a `progressToken` a long command reports how far it is, at most ten times a second.
- At most 1024 requests can be on their way.
- The end of the input ends the server, and what is still on its way gets no answer. Wait for the
  answers before closing it.
- Read what the server writes. While its output is not read, it does nothing else either.
- Only tools are offered: no resources, no prompts, no HTTP.
- Exit code 0 is a normal end, 2 a wrong command line.
