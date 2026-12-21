# Local project protocol 1.0

Proposal for M0-02, pending track A review and owner approval. This is the
private connection from a shell tab, CLI or MCP adapter to one project host.
MCP stdio and shell launch forwarding are separate protocols.

## Finding a host

All three clients use the same per-user directory. Use
`QStandardPaths::RuntimeLocation` plus `/hobelcam`, falling back if empty
to `QStandardPaths::GenericDataLocation` plus `/hobelcam/run`. Never use
the current directory. Require private, user-owned directories (0700)
and files (0600), or equivalent current-user ACLs. Reject symlinks in
the registry, foreign ownership and unsafe permissions. Fail closed if
the directory, lock or private transport cannot be established.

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
   in hello. On Unix use the absolute socket path inside the private
   directory, on Windows use the socket name as a local named pipe.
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
{"jsonrpc":"2.0","id":1,"result":{"major":1,"minor":0,"instance":"0123456789abcdef0123456789abcdef","revision":7,"state":"ready","owner":false}}
```

Send hello first within 5 s, wait for its response within 5 s. Roles
are gui, cli and mcp. Optional starter string as above. State is empty
(revision 0, starter must load) or ready. Owner means responsibility for
session lifetime. The first GUI attachment to an MCP-owned host takes
ownership and the previous owner receives `session.detached` with {} to
relinquish ownership only. Allow one GUI per project. Reject a second.
Major must match, choose the lower minor. New minor versions may add
optional response fields and notifications that old clients ignore.
No new layout or required fields without a new major. On handshake error
reply with error then close. Role is for attribution, not authentication.
MCP must enforce its own directory restrictions on all file arguments.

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
  and params.dry_run. Reject controls inside args to avoid two sources of
  truth. For edits the host supplies those controls to registry validation
  under their registry names. For reads check if_revision at dispatch and
  reject dry_run true. In replies value contains only command-specific
  fields. Merge the four common fields back into the registry result when
  exposing a modifying command to the CLI or MCP.
  Serialize commands FIFO across clients
  by receipt of complete frames, one outstanding command per connection.
  Service control traffic independently. Record the role from hello.
  A modifying commit advances revision once, including undo and redo.
  Initial load establishes revision 0 or the recovered revision.
  Reads, saves, no-ops, failures and previews keep it. Return current
  revision, disjoint arrays of ids in ASCII order and registry value
  ({} if empty). Preview reports prospective changes with temporary ids
  valid only in that response. Do not consume ids or publish updates.
  `project.batch` takes args.steps, 1–1024 objects with name and args.
  One transaction, one net diff, one undo step. Reject nesting and
  lifecycle, history or filesystem output steps. Tag failures with
  zero-based data.step. Check reply size before committing. For oversized
  results return limit with a hint to page or narrow the request.
- `ping` takes {} and returns {"revision":8} with current committed
  revision. Send every 2 s even during loading, view transfer and commands.
  Use a monotonic timer per connection, starting with the first ping.
  Reset only on a matching outstanding id newer than the last reply.
  Retire all older pings then. Stop timers on disconnect. If 10 s elapse,
  show Wait / Stop this project. Wait extends by 10 s. CLI reports timeout
  and disconnects. No absolute command deadline while responsive.
- `cancel` takes {"id":2} for one's own command and returns
  {"accepted":true} if queued or cancellable before commit, false otherwise.
  Accepted guarantees a cancelled error on the original id and rollback.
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
-32005 stale_instance, -32006 closing and -32010 for registry failures
(including no_history, already_exists and recovery_required). Never parse
message text to branch. Reject unknown request fields in 1.0.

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
  If metadata or geometry exceeds limits report `view.error` with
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
project.close, with args.discard boolean. Refuse unsaved changes unless
explicitly discarded. Reply before normal shutdown and notify all peers
via `session.closing` with {"reason":"closed"} or reason "owner_lost".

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
A stopped tab offers Reopen and Close. Stop kills only the identified host
using a verified process handle, never a PID from a stale record. Other
tabs and their heartbeat timers continue independently.
