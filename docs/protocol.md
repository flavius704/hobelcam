# Local project protocol 1.0

Proposal for M0-02, revised after the owner's review of 2026-12-22 and pending
the owner's approval. This is the private connection from a shell tab, CLI or
MCP adapter to one project host. MCP stdio and shell launch forwarding are
separate protocols.

## Finding a host

All three clients use the same per-user directory. Use
`QStandardPaths::RuntimeLocation` plus `/hobelcam`, falling back if empty
to `QStandardPaths::GenericDataLocation` plus `/hobelcam/run`. Never use
the current directory. Require private, user-owned directories (0700)
and files (0600), or equivalent current-user ACLs. Reject symlinks in
the registry, foreign ownership and unsafe permissions. Fail closed if
the directory, lock or private transport cannot be established.

On Unix, before listen, connect or stale cleanup, encode the **entire**
absolute socket pathname in filesystem bytes. Allow at most 106 bytes on
Linux and 100 on other Unix systems including macOS, excluding the final
NUL. These conservative protocol limits include the directory, slash and
35-byte socket name. See the [Linux trial](../tasks/M0-06-exp-two-hosts.md)
and [Unix socket address rules](https://man7.org/linux/man-pages/man7/unix.7.html).
If too long, both peers use `/tmp/hc-<uid>` (decimal effective uid) for
the socket alone. Keep locks and records in the original registry. Create
the short directory atomically with mode 0700 or verify its ownership,
type and mode without following symlinks. Check the new length too.
Fail with local diagnostic `socket_path_too_long` (actual and allowed bytes)
or `unsafe_runtime_dir` for an unsafe fallback. Never truncate a name.

Use the absolute canonical path of the existing regular file, resolving
links and using the on-disk spelling of components. For creation use the
canonical existing parent plus the single proposed basename. Use Qt "/"
separators, no trailing slash, and case-fold on case-insensitive volumes.
Recheck after taking the lock. Refuse multiply linked files and ambiguous
aliases. This is coordination within one account on one machine.
Concurrent external renames, different machines and other accounts are
outside this guarantee. Untitled tabs use `untitled:<32 random hex digits>`
as their path. Random ids here use 16 system random bytes as lowercase hex.

For path P, K is the lowercase hex SHA-256 of UTF-8 P. Use K.lock and
K.json in the registry. A record is one UTF-8 JSON object (max 64 KiB).

```json
{"path":"/work/job.hbl","socket":"hc-0123456789abcdef0123456789abcdef","instance":"0123456789abcdef0123456789abcdef","pid":2071,"major":1}
```

1. Read the record atomically. Check P and the socket name (always
   `hc-` plus instance). Connect via QLocalSocket and verify the instance
   in hello. On Unix use the absolute path in the chosen socket directory.
   On Windows use the socket name as a local named pipe.
   Use [QLocalServer UserAccessOption](https://doc.qt.io/qt-6/qlocalserver.html#SocketOption-enum)
   before listening. Require the directory protection even where socket
   modes are ignored. On Windows require the current user as pipe owner,
   deny remote clients and reject an existing pipe. No TCP or abstract sockets.
2. On missing record or failed connection start the sibling `hobel` by
   absolute executable path with separate arguments
   `host --path P --mode open|new|recover --starter T`, where T is a fresh
   random id. Keep a process handle. The host first takes an exclusive,
   non-inherited OS lock on byte zero of K.lock (Unix whole-file flock or
   Windows LockFileEx, nonblocking). Never unlink lock files. A loser exits
   2 without opening the project. Only a lock holder can remove an old
   registration and its validated socket. Never evict on age, PID or timeout.
3. Under lock the winner validates the path, creates a fresh instance,
   listens and publishes K.json by atomic replacement. On startup failure
   exit 1 and explain on stderr. Retry discovery every 100 ms for up to
   10 s total, including at most 1 s per connect. Start at most one candidate
   per attempt. A busy lock with no usable host means report busy and offer
   retry. Incompatible versions are errors, never grounds for takeover.
4. The starter sends T in hello. Only a matching starter may attach first.
   Other clients get busy until it attaches. Exit after 10 s without the
   starter. A one-shot CLI starter owns an exclusive temporary session
   through save and close. A racing client retries discovery after it exits.
   Persistent sessions accept additional clients. A racing new must report
   already_exists if the path exists or another session owns it.
5. The starter issues the registered project.open, project.new or
   project.recover matching mode, with path fixed by the launch and other
   arguments from the command registry. Until success only the starter may
   run this call or close. On failure close and release. Attachments to an
   already loaded project skip this step. Save-as takes the destination lock
   before writing, publishes the new registration with the same instance,
   then retires the old record and lock. On failure retain the original
   ownership. Recheck path in hello to reject racing stale readers.
   At shutdown stop accepting calls, finish recovery writes, close sockets,
   remove owned records and release locks last.

## Stream and handshake

All integers and binary64 values in binary fields are little-endian.
Each frame starts with **uint32 payload byte count**, then **uint8 kind**,
then exactly that many bytes. Neither header field counts toward length.
Kind 1 is one UTF-8 JSON object without BOM or terminator (1 to 8,388,608
bytes). Kind 2 is a host-to-subscriber view chunk (1 to 1,048,576 bytes).
For example `02 00 00 00 01 7b 7d` frames an empty object, an invalid request.
Buffer fragments and drain coalesced frames. Validate length before allocating.
Close on unknown kind, wrong direction, impossible length, partial frame
at EOF or 10 s without progress on a partial frame. Cap unsent bytes at
16 MiB per peer including socket buffers in the application. Pace views,
disconnect stalled consumers on overflow. Allow at most 32 connections.

Use this profile of [JSON-RPC 2.0](https://www.jsonrpc.org/specification).
One call per frame, named object params (default {}), no RPC arrays.
Require jsonrpc "2.0", method string, and positive integer id increasing
per connection starting at 1 for requests. Echo id exactly, reply once
with result or error, in any order. Only explicitly listed notifications
omit id and get no response. Never execute a command notification.
Reject duplicate keys, invalid Unicode, nesting beyond 64 containers,
nonfinite numbers and integers outside ±(2^53−1). Use ASCII decimal point,
binary64 round-trip numbers and mm. Counters start at zero and must never
wrap. Reconnect before exhausting ids. Examples show separate kind 1 payloads.

```json
{"jsonrpc":"2.0","id":1,"method":"hello","params":{"major":1,"minor":0,"role":"gui","instance":"0123456789abcdef0123456789abcdef","path":"/work/job.hbl"}}
{"jsonrpc":"2.0","id":1,"result":{"major":1,"minor":0,"instance":"0123456789abcdef0123456789abcdef","revision":7,"state":"ready","owner":true}}
```

Send hello first within 5 s, wait for its response within 5 s. Roles
are gui, cli and mcp. Optional starter string as above. State is empty
(revision 0, starter must load) or ready. Owner means responsibility for
session lifetime. The first GUI attachment to an MCP-owned host takes
ownership and the previous owner receives `session.detached` with {} to
relinquish ownership only. Allow one GUI per project. Reject a second
with busy. A GUI then gets `session.clients` and, if another client's command
is running, its `activity.started` (see "Other clients' activity").
Major must match, choose the lower minor. New minor versions may add
optional response fields and notifications that old clients ignore.
No new layout or required fields without a new major. On handshake error
reply with error then close. Role is for attribution, not authentication.
MCP must enforce its own directory restrictions on all file arguments,
including defaulted paths and those in every validated batch step.

## Calls after hello

```json
{"jsonrpc":"2.0","id":2,"method":"command","params":{"name":"layer.rename","args":{"id":"l1","name":"Oak"},"if_revision":7,"dry_run":false}}
{"jsonrpc":"2.0","id":2,"result":{"revision":8,"created":[],"changed":["l1"],"deleted":[],"value":{}}}
{"jsonrpc":"2.0","id":3,"method":"command","params":{"name":"project.info","args":{},"if_revision":7}}
{"jsonrpc":"2.0","id":3,"error":{"code":-32001,"message":"Project changed","data":{"code":"revision_conflict","revision":8,"hint":"Read project.info and reconsider the edit."}}}
```

- `command` takes required name and args from the registry. Optional
  if_revision compares against the current revision **at execution**.
  Optional dry_run defaults false. Reserve if_revision and dry_run as common
  registry controls. Clients move them out of args to params.if_revision
  and params.dry_run. The same holds for if_unchanged, described below, on
  modifying commands. Reject controls inside args to avoid two sources of
  truth. For edits the host supplies those controls to registry validation
  under their registry names. For reads check if_revision at dispatch and
  reject dry_run true and if_unchanged. In replies value contains only command-specific
  fields. When exposing a modifying command to CLI or MCP merge the
  common fields and any paging metadata back into the registry result.
  Serialize commands FIFO across clients
  by receipt of complete frames, one outstanding command per connection.
  Service control traffic independently. Record the role from hello.
  A modifying commit advances revision once, including undo and redo.
  Initial load establishes revision 0 or the recovered revision.
  Reads, saves, no-ops, failures and previews keep it. Return current
  revision, disjoint arrays of ids in ASCII order and registry value
  ({} if empty). Preview reports prospective changes with temporary ids
  valid only for this result and its pages. Do not consume ids or publish updates.
  `project.batch` takes args.steps, 1–1024 objects with required name and
  optional object args (default {}). Validate each call through the registry.
  Controls dry_run, if_revision and if_unchanged belong only to the whole batch.
  A step can use ids from earlier steps, see "References between batch steps".
  One transaction, one net diff, one undo step. Reject nesting and
  lifecycle, selection, history or filesystem output steps. Tag failures
  of decoded calls with zero-based data.step. Invalid list lengths or
  malformed call envelopes are errors on the steps argument itself.
  Use the paging rules below before checking the final reply size.
- `ping` takes {} and returns {"revision":8} with current committed
  revision. Send every 2 s even during loading, view transfer and commands.
  Use a monotonic timer per connection, starting with the first ping.
  Reset only on a matching outstanding id newer than the last reply.
  Retire all older pings then. Stop timers on disconnect. If 10 s elapse,
  show Wait / Stop this project. Wait extends by 10 s. CLI reports timeout
  and disconnects. No absolute command deadline while responsive.
- `cancel` takes exactly one of {"id":2}, a request of the same connection,
  and {"activity":17}, any client's running command. Only the GUI may use
  activity, others get -32008 not_allowed. It returns {"accepted":true} if the
  command is queued or cancellable before commit, false otherwise, including
  for one that has ended or never existed.
  Accepted guarantees a cancelled error on the original id and rollback.
  The error's data.by is the role that cancelled, so that an agent can tell
  that the person at the window stopped it.
  For operations exceeding 1 s send `progress` notifications at least
  once per second to the caller with {"id":2,"fraction":0.5,"message":"Reading"}.
  Fraction is 0 through 1 or null if unknown. Stop before the terminal reply.
- `view.subscribe` takes {} and returns {"revision":8}. Queue a full view
  at that revision then ordered updates. Calling again resets the stream
  after the reply, discarding any incomplete transfer. There is one
  subscription per socket. Disconnect ends it.

Use -32700 parse_error, -32600 invalid_request, -32601 method_not_found,
-32602 invalid_params and -32603 internal_error. Use null id if unreadable.
Close after parse or envelope failure. Application errors carry data.code
as a stable string, revision (null before attachment), optional hint and
optional field path. Use -32000 version (include supported major and minor),
-32001 revision_conflict, -32002 busy, -32003 cancelled, -32004 limit,
-32005 stale_instance, -32006 closing, -32007 items_changed, -32008
not_allowed and -32010 for registry failures (including no_history,
already_exists, recovery_required, file_changed, unsaved_changes,
clients_attached, invalid_reference and empty_reference). Never parse
message text to branch. Reject unknown request fields in 1.0.

## Preconditions for edits

if_revision fails on any change to the project. It is for clients that have
reasoned about the whole document. An edit that depends only on certain
objects or layers uses if_unchanged instead, so that an unrelated edit by
another client does not refuse it. Both are optional. If both are given, both
must hold.

```json
{"jsonrpc":"2.0","id":4,"method":"command","params":{"name":"transform.move","args":{"objects":"v5 v6","by":[10,0]},"if_unchanged":{"since":7,"ids":["v5","v6"]}}}
{"jsonrpc":"2.0","id":4,"error":{"code":-32007,"message":"v6 changed after revision 7","data":{"code":"items_changed","revision":9,"ids":["v6"],"total":1,"hint":"Read the listed items again and reconsider the edit."}}}
```

- since is a revision the client has seen. ids lists 1–1024 distinct ids of
  objects or layers. selection is a selection generation and stands
  for all objects selected at that generation, for edits of more than 1024.
  At least one of ids and selection is required.
- The host checks it at execution, before the command runs, also for dry runs.
  It fails if a listed item changed in a revision after since, no longer
  exists or never did. With selection it also fails if the current generation
  is another one, or if there is no GUI (-32010 no_gui).
- An item changed in a revision if that revision's complete created, changed
  or deleted list has its id. An object also changed if anything inside it
  did, so editing one member of a group counts for the group. A layer changed
  if its properties or its list of objects did, not if only the shape of an
  object on it did. Undo and redo count like any other edit.
- Everything counts as changed in the revision the host loaded or recovered.
  A since above the current revision is -32602 invalid_params.
- The error lists the first 1024 failing ids in ASCII order and their total.
  If only the generation differs, ids is empty and total is 0.

The GUI sends if_unchanged with every edit that ends a gesture on existing
objects, with since the revision it displayed **when the gesture began**. It
lists the objects edited, or gives the selection generation above 1024. It lists
a layer only if the edit depends on that layer's own state, such as reordering
layers. Drawing onto a layer needs no precondition, since the command itself
refuses a missing or locked layer. On items_changed the GUI drops its preview,
shows the current state and says which objects changed. It never repeats
the edit by itself.

Undo and redo from the GUI always carry if_revision with the displayed revision,
so that nobody undoes a step they have not seen. On revision_conflict the GUI
waits until its view has reached the revision in the error, says that the project
changed meanwhile, and leaves it to the person to press again. It never
retries automatically.

## References between batch steps

In the args of a batch step, a value of registry type Id, or an id inside
a Selector, may be a reference to a result of an earlier step:

| Reference | Meaning |
| --- | --- |
| `$0.id` | the id in result field `id` of step 0 |
| `$0.ids` | all ids in list field `ids` of step 0, in its order |
| `$0.ids.2` | the third id of that list |

The first number is the zero-based step, as in data.step. Numbers are decimal
without sign or leading zeros. The field name is as the registry declares it.

```json
{"jsonrpc":"2.0","id":5,"method":"command","params":{"name":"project.batch","args":{"steps":[{"name":"layer.add","args":{"sheet":"s1","name":"Holes"}},{"name":"draw.circle","args":{"on":"$0.id","centre":[20,20],"radius":3}},{"name":"transform.array","args":{"objects":"$1.id","kind":"grid","columns":4,"rows":1,"spacing":[10,10]}},{"name":"arrange.group","args":{"objects":"$1.id $2.ids"}}]}}}
```

- In a Selector a reference stands where an id term could, or as the bare value
  of `sheet=` or `layer=`. Quoted values stay names. Text, names, paths
  and every other type are never searched for references, so `$0.id` in a text
  to draw is that text. Outside a batch a reference is invalid_format.
- A whole list may stand in a Selector's id terms, or as an item of a list of
  Ids, where it expands in place. Elsewhere one id is needed. It always means
  the complete list, even where a reply shows only a part.
- Before any step runs, refuse with invalid_reference a malformed reference, a
  step that is not earlier, a field its command does not declare as Id, a list where
  one id is needed, and an index on a field that is no list.
- Only running the steps can show that a list is empty, too short for the index, or
  that an optional field is absent. Refuse that with empty_reference.
- Both errors carry the referring step in data.step and the argument in
  data.field, and change nothing, like any failed step. After replacing references,
  check the arguments as usual, including list lengths. An id of the wrong kind
  or of an item a step has deleted gets the command's own refusal.
- Dry runs do the same with their temporary ids, which the results show.

## Other clients' activity

The host tells the attached GUI about the commands of every other connection,
reads included. The GUI's own commands use only `progress`.

```json
{"jsonrpc":"2.0","method":"activity.started","params":{"activity":17,"role":"mcp","command":"import.svg","dry_run":false}}
{"jsonrpc":"2.0","method":"activity.progress","params":{"activity":17,"fraction":0.5,"message":"Reading"}}
{"jsonrpc":"2.0","method":"activity.ended","params":{"activity":17,"outcome":"done","revision":8}}
{"jsonrpc":"2.0","method":"session.clients","params":{"clients":[{"role":"mcp","count":1}]}}
```

- Send started when execution begins, not when the command is queued. activity
  is a positive integer that the host never reuses. Command is the registry
  name, project.batch for a batch.
- Send progress whenever the caller gets a `progress` notification. A slow GUI
  may get only the latest one.
- Send ended exactly once per started, after queueing the caller's reply, also if the
  caller has disconnected. outcome is done, failed or cancelled. revision is the
  current one.
- Send `session.clients` after a GUI's hello and whenever another client
  attaches or leaves: the roles of all other connections with their count, in
  the order cli, mcp, without roles that have none.

The GUI offers to cancel the running command by its activity. A command
already past its commit is not cancelled, and the person can undo it.

## Saving

project.save and project.save-as take args.overwrite, a boolean, default false.

The host keeps the SHA-256 of the project file's bytes as it last read or wrote
them, and in the recovery checkpoint, so that a recovered project still
knows it. Before replacing the file, project.save reads and hashes it
again. If it differs, is missing or cannot be read, refuse with -32010
file_changed, with data.reason changed, missing or unreadable, unless overwrite is
true. Timestamps and sizes do not decide: a file that was only touched or copied back
with the same bytes is unchanged, and an edit too quick for the timestamp is found.
Check after the new archive is staged, right before the replacement. A program
that ignores our locks can still write in the short moment between the two.

project.save-as refuses an existing destination with already_exists unless
overwrite is true. A refused save changes neither file, and the project stays
open with its unsaved changes. After a successful save or save-as the new bytes
are the ones to compare with.

On file_changed the GUI offers Save As, Overwrite and Cancel. The CLI prints
the error, saves nothing and exits with a failure. A client may set overwrite only when
its user asked for it, never as an automatic answer to file_changed.

## Large results

Keep the three change lists in the result. For each list return its first
1024 ids or all if shorter. When any list is incomplete, also return
`"truncated":true` and `"counts":{"created":0,"changed":1000000,"deleted":0}`
with the actual total for each list. Omitted truncated means false and
all three lists are complete. Never reject a transaction because the
complete id lists exceed a frame. Reserve these common field names in
command-specific results. A GUI uses the view stream for complete changes.

To retrieve the remaining ids, call `result.ids` on the same connection
with {"request":2,"list":"changed","offset":1024,"limit":1024}. Request
is the original command request id. List is created, changed or deleted.
Offset is zero-based, from zero through the total inclusive. Limit is
1–1024. Return {"revision":8,"total":1025,"offset":1024,"ids":["v99"]}
for a one-id final page. Advance by the returned length, stopping at total.
Retain one immutable result per connection until the next `command` on
that connection or disconnect. Pings, page reads and other clients' edits
do not invalidate it. Reject an expired request with -32010 result_expired
and invalid ranges with -32602. Finish paging before closing a temporary
session. No revision or history change for a page read.

Keep the serialized command-specific value within 7 MiB. Commands returning
large data must offer bounded pages or a compact summary for modifying
calls. Check the compact reply before commit. Return limit with a paging
hint if the value or final frame still exceeds its budget.

## GUI selection

The host owns the selection for the attached GUI's lifetime. It starts
empty with generation 0. GUI, CLI and MCP all use these registered calls
through `command`. Neither changes document revision, undo history, dirty
state or the journal. Both require a ready GUI session. Without one return
-32010 no_gui, also for a `selected` selector. MCP get_selection maps to
selection.get. An attached GUI with no selection returns an empty list.

- `selection.set` replaces membership with args.ids (a list of distinct
  object ids, [] clears) or args.select (one registry selector),
  exactly one. Use selectors for large sets. Resolve at execution.
  Select those of args.ids that are top-level drawables now and ignore the
  others: objects deleted or grouped meanwhile must not make a selection fail. A
  malformed id is still an error, and so is an unknown id in args.select.
  The GUI sends this command on completing a selection gesture, without
  if_revision. Local feedback while dragging is provisional. Return the first
  page in value as for get, and with args.ids also
  "ignored":{"total":1,"ids":["v9"]} with the first 1024 ignored ids in ASCII
  order. A no-op keeps the generation.
- `selection.get` takes optional offset (default 0), limit (default 1024,
  range 1–1024), and generation. Return value in ASCII id order as
  {"generation":3,"total":2,"offset":0,"ids":["v1","v5"]}. Use the same
  offset rules as result.ids. Send the first page's generation for
  subsequent pages. On mismatch return -32010 selection_changed and
  restart at zero. Resolve `selected` in other commands against current
  membership at execution, once at batch start for a batch.
- Remove vanished drawables at each commit. Increment generation once per
  membership change. Notify the GUI, including for edits from other clients,
  via `selection.changed` with {"generation":3,"revision":8,"total":2}.
  On receipt the GUI reads the new generation when its outstanding command
  finishes, discards superseded pages and applies the complete selection
  once its view reaches that revision. Do not echo this update as a gesture.

## View stream

Each committed revision produces one transfer per subscriber, even for an
empty diff. Full snapshots may replace queued diffs. Send a `view.begin`
notification followed by exactly chunks kind 2 frames, then `view.end`.
Control JSON may interleave. Never interleave transfers.

```json
{"jsonrpc":"2.0","method":"view.begin","params":{"revision":8,"base":7,"chunks":1,"sheets":[{"id":"s1","name":"Sign","width":300,"height":200,"active":"l1","layers":[{"id":"l1","name":"Oak","colour":"#704020","visible":true,"locked":false}]}],"remove":[]}}
{"jsonrpc":"2.0","method":"view.end","params":{"revision":8}}
```

Base null means replace everything, otherwise require the current cached
revision. Sheets and their layers always replace all metadata, in drawing
order, bottom first. Remove is a list of removed drawable ids. Discard
objects of removed layers. Send changed and new drawables including hidden
ones, and every affected order change. One drawable per top-level object,
groups flattened into contours for display. Colours are sRGB #RRGGBB.
Apply atomically at end. On a gap discard pending data and resubscribe,
ignoring the old stream until the reply. On malformed data close.

- Each chunk starts with u64 revision and u32 zero-based consecutive index.
  Concatenate remaining bytes before interpreting, allowing records to span
  chunks. Total at most 256 MiB and 512 chunks, zero chunks for no records.
  If a diff exceeds the chunk or byte budget or its view.begin would
  exceed the JSON frame limit (including remove), send a full snapshot
  with base null and remove [] instead. Measure before emitting view.begin.
  Only if the full snapshot also exceeds limits report `view.error` with
  {"code":"limit","revision":8} and end subscription.
- Read records to exhaustion. Each is object id, layer id (each u8 byte
  length 1–64 then ASCII id), u32 zero-based order within layer, u32
  contour count, then that many contours. Ids unique across records, no
  overlap with remove. At end orders must be contiguous and unique.
- Each contour is u8 closed (0 or 1), start point, u32 segment count,
  then segments. A point is two finite binary64 values x then y, in sheet
  mm, Y up. Segment is u8 tag then fields. 1 = line end point, 2 = signed
  binary64 bulge then end point (positive CCW), 3 = control 1, control 2,
  end point. Closed contours explicitly end at the start. Validate counts
  against remaining bytes before allocation and reject trailing fragments.

## Disconnects and durability

An attached CLI never implicitly saves. A temporary CLI issues project.save
after a successful edit (except preview), checks its reply then closes.
An MCP owner holds a connection for the handle. Only the owner may run
project.close, with args.discard and args.disconnect, booleans, default false.

1. Check on receipt, ahead of queued commands. Refuse with -32010
   clients_attached if other clients are connected and disconnect is not true.
   Otherwise refuse with -32010 unsaved_changes if there are any and discard is
   not true. Both errors carry data.unsaved, a boolean, and data.clients, a list of
   {"role":"mcp","command":"import.svg"} for each other connection, with command
   null if none is running or queued. A refused close cancels nothing.
2. Then accept no new commands, cancel the queued and running ones of
   other clients, and wait for one that is past cancelling. If it committed a
   change and discard is not true, refuse with unsaved_changes and accept commands
   again.
3. Reply, notify all peers via `session.closing` with {"reason":"closed"} or
   reason "owner_lost", and shut down.

Closing a tab, or the window with its tabs, while another client is connected
warns first. The warning names each client's role and its running command, from
`session.clients` and `activity.started` or from the clients_attached error, and
the GUI sends disconnect only after the person has confirmed. So a client that
attaches while the GUI believes it is alone still leads to the warning.

Do not pass open connection handles to sibling processes. Even an idle
duplicate can prevent the peer from observing EOF. A suspended host can
react only after resumption. Stop may need to terminate it forcibly.

Loss of a guest cancels its pending work before commit where possible.
On owner EOF, including shell death, stop accepting edits, cancel unfinished
work, preserve committed changes and finish the recovery journal before exit.
Never silently save an unsaved GUI edit. On a crash reopen only committed
changes after the last valid history checkpoint (decision 002). Record
resolved changes, never rerun imports or other commands. Finish writing
the commit record to the OS before acknowledging success. Flush at least
once per second under normal conditions. Power loss may lose recent writes.
Offer recovery before replacing an outstanding journal. An unanswered edit
may have committed. Inspect the recovered revision and history before retrying.
A stopped tab offers Reopen and Close. Other tabs and their heartbeat
timers continue independently.

### Identifying the process for Stop

The GUI keeps its own launched child handle only when **that child** won
the lock and completed the starter handshake. For attachment, acquire a
stable reference while connected, **before sending hello**, as follows.

- On Linux read SO_PEERCRED on the connected socket, check the uid and
  open a [pidfd](https://man7.org/linux/man-pages/man2/pidfd_open.2.html)
  for that peer. Use [pidfd_send_signal](https://man7.org/linux/man-pages/man2/pidfd_send_signal.2.html)
  for forced termination.
- On Windows obtain the [server process id from the pipe](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-getnamedpipeserverprocessid)
  and retain an [OpenProcess handle](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-openprocess)
  with query, synchronize and terminate rights. Verify user ownership.

Check the peer against the registration and require a successful hello for
the same path and instance **after** acquiring the reference. This prevents
a dead peer's reused PID from authorizing Stop. Discard the reference on
any mismatch, failed handshake, EOF or host exit. Never reacquire by PID at
timeout. Stop targets only the retained live handle for that tab. On macOS
attachment or any platform without a verifiable termination handle, offer
Wait or Disconnect with an explicit warning that the host may still be
running. Never force-kill by numeric PID. Retry only through normal locked
discovery. The owner accepts this limit on macOS for now. Task M3-01 stays
open for a verified way to stop such hosts there.

## Acceptance tests

The tasks that build the host and its clients include these tests, against a real
host process over the real socket:

1. An MCP client edits objects without pause while a GUI client selects and
   moves other objects. No selection and no move is refused, and all edits of
   both are in the final document.
2. A GUI client cancels a running import of an MCP client. The MCP client gets
   cancelled with by gui, the document and its revision are as before, and the
   GUI gets activity.ended with outcome cancelled.
3. A GUI edit of an object that an MCP client changed or deleted after the
   gesture began is refused with items_changed. The same for a member of a
   selected group.
4. Undo from the GUI after an unseen edit is refused with revision_conflict, sent
   once and not repeated.
5. A batch creates a layer, draws on it and groups the result by references, in a dry
   run and for real. Each kind of bad reference is refused and changes nothing.
6. A save after another program changed, removed or replaced the file is refused,
   leaves that file as it is, and succeeds with overwrite. The same after a crash
   and recovery. A file that was only touched is saved without a question.
7. A GUI that closes while an MCP client is attached gets clients_attached
   with its role and running command, and with disconnect the client gets
   session.closing.
