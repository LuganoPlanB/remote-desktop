# How the host manages a session

These commands run directly on the Linux host. To control a session from
your computer over SSH, see [Commands and controls](using.md).

## Starting and stopping the desktop

`plan-b-remote-host start -- PROGRAM ARG...` starts a detached desktop or
reports the running desktop. Without an explicit program, the initial app is
`foot`. No arguments, or `connect [-- PROGRAM ARG...]`, atomically starts if
absent and attaches. `attach` requires a running desktop. `status` reports
`absent`, `starting`, `detached`, `attached`, or `stopping`. `exec -- PROGRAM
ARG...` opens another app on the current desktop; `stop` explicitly stops it.
Status, attach, exec and stop never create a desktop or runtime directory.
Repeated start reports the existing owner, including while attached. Repeated
stop on an absent or stopping desktop succeeds. Stop during startup returns
BUSY, allowing the caller to retry after readiness; it does not claim shutdown.
After an accepted stop, the client waits up to 2.5 seconds for the original
lifetime lock to release or a different owner generation to appear. It never
reissues that request against a replacement generation. Disappearing endpoints
during cleanup are retried; unsafe paths and an exhausted deadline remain
errors. Immediate sequential stop invocations therefore remain harmless.
Successful completion of an accepted STOP or viewer QUIT also requires the
matching generation's clean cleanup record. Forced owner death during a
pending shutdown returns interrupted (8), rather than treating lock loss as
proof of clean shutdown.

On Linux the canonical per-account directory is `/tmp/plan-b-remote-UID`, mode
0700. It is the same directory whether `XDG_RUNTIME_DIR` is present or absent,
so changing login environments cannot create independent desktops. A supplied
runtime directory must itself be safe. All path components are opened without
following symlinks, with ownership and write permissions checked. The selected
filesystem must survive supported logins. Hosts that remove user processes or
runtime files at logout require a persistent user service or equivalent
administrator-provided environment. The application does not change policy.

`owner.lock` is a private regular file whose inode is retained across owner
lifetimes. Only its exclusive advisory lock holder can remove stale control
and Wayland endpoints. `control` and `plan-b-remote-0` are distinct Unix sockets.
The lock is never removed during ordinary cleanup. Unsafe files, links,
permissions, owners and oversized paths cause an error. Peer credentials must
match the login UID. A stale PID file is never used for authority.

The daemon creates its own process session, has no controlling terminal and
closes inherited SSH descriptors. Standard input becomes `/dev/null`; output
and diagnostics go to the private `owner.log`. App children close daemon
descriptors before executing the supplied argument vector. There is no shell
expansion. An initial exec failure prevents readiness and tears down the owner.

Startup has a five-second readiness limit. A private socket pair links the
launcher to the owner until a usable frame and successful initial exec. The
launcher acknowledges the readiness offer; premature launcher EOF aborts
unpublished startup. Discovery only publishes a random instance ID after that
acknowledgement. Status requests run without blocking compositor dispatch.
Unsafe or unresponsive endpoints produce an error, while a held lock without
a listening endpoint reports startup. Concurrent starts retry transient lock
holders under one monotonic deadline.

For focused local testing run `tools/check owner`. Its private PID namespace,
private `/tmp`, read-only source tree and writable build evidence directory
contain every daemon and app, including after a runner timeout. Direct test
invocation outside that fixture is rejected. The diagnostic option
`start --test-start-delay-ms MILLISECONDS -- PROGRAM ARG...` delays the
readiness offer using an event-loop timer to exercise startup cancellation.

## Control and viewer wire, version 1

Each accepted, same-UID local Unix connection receives one ASCII discovery
line, at most 159 bytes including newline:

```
PLAN-B-REMOTE/1 STATE instance=32_LOWERCASE_HEX_DIGITS pid=DECIMAL_PID\n
```

Starting owners use `instance=pending`. Reading this greeting and closing is
the status operation. Every subsequent request and response is a binary
record. All integers use network byte order; IDs are opaque byte arrays.

| Offset | Bytes | Field |
|---|---:|---|
| 0 | 4 | Magic/version `WR01` |
| 4 | 2 | Type |
| 6 | 2 | Flags, zero |
| 8 | 4 | Body length, at most 65536 |
| 12 | 4 | Reserved, zero |
| 16 | 16 | Current owner instance |
| 32 | 16 | Viewer lease, or zero for independent controls |

Responses use request type OR 0x8000, with a 12-byte body: result, state and
detail, each unsigned 32-bit. State numbers are starting=1, detached=2,
attached=3, stopping=4. Detail is the child PID for successful exec, errno for
failed exec, and zero otherwise. Responses carry the current generation and
the connection's lease. Unknown magic, flags, oversized bodies and malformed
records fail closed. No record is interpreted through a shell.

| Type | Request | Body and effect |
|---:|---|---|
| 1 | HELLO | Empty; reserve the sole viewer, return a random lease, or BUSY |
| 2 | NEGOTIATE | Empty for control-only fixtures, or u32 profile=1 for the graphics viewer; activate the reserved lease |
| 3 | PING | Empty; renew the active viewer's heartbeat |
| 4 | EXEC | argc:u32, then length:u32 + bytes per argument, at most 64 args; no NUL bytes, argv[0] nonempty |
| 5 | STOP | Empty; independent explicit stop bound to the discovered owner generation |
| 6 | DETACH | Empty; release the viewer without stopping apps |
| 7 | INPUT | kind:u32, first:u32, second:u32 |
| 8 | QUIT | Empty; stop only through the current negotiated viewer connection and lease |
| 9 | VT_REPLY | Exact terminal replies, only for the graphics profile |

Input kind 1 is Linux key code (0..767) and pressed state (0 or 1). Kind 2 is
absolute output x (0..1279), y (0..719). Kind 3 is Linux pointer button
(272..279) and pressed state. Every viewer record must match both generation
and lease and arrive on the reserved connection. Copying a lease onto another
connection grants no input authority. Dropping a viewer releases its held
keys and buttons. A reserved viewer counts as attached during negotiation,
so another viewer cannot race in. Short independent controls remain usable.

The owner caps peers at 32, input at one maximum-sized record per peer, output
at 4096 bytes per peer, and work at 16 reads per dispatch. Greeting, initial
request, negotiation, incomplete record, pending exec and blocked response
have one-second limits. Valid active viewer records renew a three-second
heartbeat. Partial-record progress does not extend its deadline. EOF, EPIPE,
invalid input, queue exhaustion or expiry release the lease without stopping
the desktop. The event loop never waits for a peer or a child exec result.

The local relay negotiates the lease and emits a bounded readiness line:

```
PLAN-B-REMOTE/1 attached instance=32_HEX_DIGITS lease=32_HEX_DIGITS\n
```

After readiness it forwards only the clean [SIXEL+ stream](wire.md) to stdout,
consuming private owner envelopes and control replies internally. Upstream must send valid input or PING records
while idle; the relay does not manufacture viewer liveness. It buffers only
complete upstream records, so partial writes cannot interleave with controls.
Its two transport queues each hold at most one maximum-sized record. Closing
stdin, losing transport or killing the relay detaches. SIGINT requests QUIT on
the existing generation and lease; an old delayed relay cannot stop a later
owner. A blocked downstream has a three-second drain deadline.

Closing DETACH and QUIT requests stop presentation and discard pending image
bytes, so an unread stdout does not delay their owner response. DETACH confirms
lease release. QUIT and terminal SIGINT wait for confirmed cleanup even after
stdin EOF. Numbered-frame ACK deadlines are independent of heartbeat traffic;
see [wire.md](wire.md) for graphics storage bounds and pacing.

Exit codes are stable: 0 success, 1 operational or exec error, 2 usage error,
3 absent, 4 BUSY, 5 stale generation/lease, 6 malformed protocol, 7 timeout,
8 interrupted shutdown. A startup owner cannot accept a generation-bound stop
until it publishes readiness.

## Shutdown and forced death

STOP, viewer QUIT, host SIGINT and host SIGTERM converge on event-loop
shutdown. Viewer terminal SIGINT requests QUIT on its existing lease. Physical
Ctrl+C input remains a keyboard event delivered to the focused Wayland app.
Closing or killing only the relay releases the viewer and preserves the
desktop and its applications.

Shutdown first records `stopping`, stops control admission and disconnects
viewers, then closes Wayland clients. Managed children receive TERM, with a
one-second grace period, followed by up to one second of KILL/reap escalation.
No blocking waitpid follows escalation. An unkillable child or incomplete
ownership tracking prevents a clean completion record. Endpoints are removed
and the lifetime lock is released last. Status uses the private, atomically
published `state` record while the listener is shut down, so child escalation
reports stopping rather than starting. A free lock always reports absence.

The persistent owner is a Linux child subreaper. Its kernel-owned
`/proc/self/task/PID/children` list discovers descendants adopted after an
application parent exits, including children that create new process sessions.
The owner requires that list before readiness. Foreground diagnostic desktop
runs retain direct-child cleanup when proc is unavailable. Child enumeration
reads through EOF under a fixed byte bound; read failure, overflow or lost
child authority makes cleanup incomplete. Only unreaped, kernel-listed direct
children authorize signals, and no PID is signaled after reaping. Persisted
PIDs and arbitrary stale metadata never authorize a signal.

After cleanup, an atomic private `outcomes` record retains at most 16 recent
owner generations and their completion results. Its `WRE1` format is a u32
count after the four-byte magic, followed by 16-byte instance/u32 result
entries, newest first. A clean record proves cleanup completed; missing,
failed or expired generation evidence makes an accepted shutdown interrupted.
An absent repeated STOP remains harmless. These records are result evidence,
not process or signal authority.

SIGKILL immediately ends its target and cannot write a clean completion
record. Existing Wayland clients see transport loss; other child processes
may survive and become somebody else's responsibility. No later discovery
signals them from stale metadata. Status recognizes the free lock without
removing endpoints. Only a later start, holding the same stable lock inode,
reclaims stale endpoints and creates a fresh desktop generation. A dead
desktop is never recovered.
