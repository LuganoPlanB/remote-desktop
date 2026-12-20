# SIXEL+ v1 desktop profile

The host sends frames to the viewer over the SSH connection. The viewer
sends input, acknowledgments and session commands back on the same channel.

## Starting the stream

After the relay's bounded `PLAN-B-REMOTE/1 attached` readiness line, stdout contains
only SIXEL+ bytes. Diagnostics use stderr. The client sends lease-bound upstream
records from [session.md](session.md); `VT_REPLY` (type 9) carries exact terminal
reply bytes. Input and lifecycle records are distinct from terminal replies.
The private owner-to-relay transport uses type 10 `GRAPHICS` chunks; the relay
validates their generation and lease and removes the envelope. Ordinary control
replies are consumed internally, including confirmed QUIT cleanup. Closing stdin
after a complete QUIT still waits for the owner's matching cleanup outcome.

The production relay activates profile 1 using a four-byte network-order value
in NEGOTIATE. Empty NEGOTIATE remains available for control-only test peers; it
does not deliver graphics. Capability negotiation has one shared second:

1. Server sends `ESC [ = 1 s`, then DA1 `ESC [ c`.
2. Client replies `ESC [ = 1 ; offer ; dpi s`, then DA1 with SIXEL option 4.
   Offer must include bits 1 and 4; unknown offered bits are ignored. Mask and
   DPI each have one to five decimal digits, DPI 48–768. A VT100 `?1;4c`
   bitmask is not a SIXEL option list. Duplicate or reordered offers fail.
3. The server selects `ESC [ = 1 ; mask s` and announces fixed geometry
   `ESC [ = 1 ; 1280 ; 720 ; 160 ; 45 t`. The mask contains RGB and frame
   acknowledgments (5), plus the offered scroll (2) and local cursor (8) bits.
   Current peers select 15. A peer selecting 5 retains the original stream.
4. With scroll selected, the server enables it with `ESC [ = 1 w`. With local
   cursor selected it sends `ESC P = 1 ; 0 ; 0 ; 1 ; 0 p ESC \` once to select
   the native default pointer. No position echoes are sent. There is no live
   output resize or ordinary SIXEL fallback.

The first rectangle is the complete canvas at the origin. A normal update contains
one enclosing rectangle of changed pixels and a frame marker.

```
ESC P = 1 ; x ; y ; width ; height ; compressedBytes r BASE64 ESC \
ESC [ = frameId n
```

The rectangle is packed top-down RGB, compressed as one wrapped zlib stream with
its checksum. Base64 uses the standard alphabet with no padding or whitespace;
unused final bits are zero. Positive axes are at most 4096; every rectangle fits
the announced canvas. Checked size bounds precede allocation and decompression:
compressed bytes are at most `raw + floor(raw / 4) + 128`, where
`raw = width * height * 3`. Exactly the declared compressed bytes must produce
exactly the declared raw bytes, with no trailing bytes or second zlib stream.

The receiver buffers a bounded packet through ST before allowing the VT to
consume it. CAN and SUB discard that packet. The profile guard requires the
exact negotiated geometry, a first full frame, and sequential IDs 1–999999 with
wrap to 1. It rejects duplicate IDs and invalid packets without ACK. Valid frames
are acknowledged only after decoding with `ESC [ = frameId n`. Fragmentation
may occur at any byte.

## Lossless vertical scrolling

A scroll frame begins with the following copy instruction.

```
ESC [ = 1 ; referenceId ; x ; y ; width ; height ; first ; rows ; source v
```

Within the indicated rectangle, copy `rows` rows from `source` to `first`
using the last acknowledged canvas. Row offsets are relative to the rectangle.
One or two RGB rectangles supply all remaining rows, top band first. A single
frame marker commits the copy and both bands together. The receiver checks the
bounds, reference, exact band geometry and frame sequence. If its reference
is missing, it keeps the last displayed image and replies `ESC [ = frameId x`.
The sender discards that baseline and sends a full image under the next ID.

The encoder skips identical scanlines. For substantial changes it uses row
checksums to find a contiguous vertical shift spanning at least half the
changed height, then compares every candidate byte before emitting a copy.
Small patches, unrelated updates and unmatched rows use ordinary RGB.

The owner copies current RGB into an immutable encoding job. A worker thread
compares it with the acknowledged baseline and compresses the needed rows.
An eventfd brings its result back to dispatch. The job carries a lease token,
and completion checks the current viewer before publishing bytes. Detached
desktops never start jobs. Application environment and PATH candidates are
prepared before fork; child setup uses async-safe operations and `execve`, so
concurrent encoding cannot leave a child in an inherited allocator lock.

## Backpressure and attachment history

Exactly one numbered frame may await acknowledgment. A frame's immutable packet
is retained across partial writes; it is never replaced with newer pixels.
An ACK or a negotiated scroll rejection can release the slot only after the
last byte was written and only for the outstanding ID. Foreign IDs and
premature ACKs have no effect. New snapshots remain available while the
slot is held. The next job compares the newest full
snapshot against the last acknowledged image to include all surviving changes.

The frame has a three-second deadline from encoding completion, covering both
transmission and decoding. PING and input do not extend it. Expiry ends that
lease with timeout result 7 when transport permits; malformed decode feedback
ends only the lease as a protocol error. Neither condition shuts down the
desktop. Each new attachment resets negotiation, parser, packet, ACK, baseline
and ID state, beginning with a full origin frame numbered 1. IDs wrap after
999999. Worker completions are published only for their original current lease.

| Storage | Bound |
| --- | ---: |
| Current snapshot | 2,764,800 bytes |
| Viewer comparison baseline, transferred to the active job | 2,764,800 bytes |
| One job's current and previous RGB | 5,529,600 bytes |
| One serialized packet | 4,608,330 bytes |
| Owner record output per peer | 4,096 bytes |
| Owner input per peer, at most 32 peers | 65,584 bytes |
| Each relay transport/parser buffer, four total | 65,584 bytes |

Compression additionally uses a raw rectangle of at most 2,764,800 bytes and
`compressBound(raw)` temporary bytes; zlib's internal workspace and compositor
render/SHM buffers are separate. A graphics chunk reserves half the owner output
queue for control replies. Closing controls discard pending image pixels in the
relay and drain owner records internally, allowing DETACH, QUIT and terminal
SIGINT to finish with unread stdout. QUIT still requires the generation's
cleanup outcome; DETACH requires the lease-release response.

`tools/check pacing` uses high-entropy continuous SHM drawing and a one-page
stdout pipe to establish actual pressure. It observes stalled pending offsets,
queue peaks, callbacks, input delivery, status latency, ACK expiry despite PING,
ID wrap, death mid-DCS, detached drawing, idle full refresh and late worker
isolation. Both decoded pixels and independent RGB expectations are retained.
Fixture-only telemetry, a bounded worker gate and frame-ID seeding require
`PLAN_B_REMOTE_TESTING=1` in an isolated test owner. These controls are rejected
by ordinary owners and do not appear in the client interface.

`client/vendor/ssh-desktop/` contains the unmodified decoder subset pinned to
`9596a9e753f3ac4c03c934a79891bb77c9fcc463` from
`https://github.com/dyne/sixel-desktop.git`. Its per-file hashes and origins are
in `provenance.json`. These components and the client guard are GPL-3.0-or-later;
the corresponding imported source and full GPL text accompany this repository.
The host wire implementation independently follows XLibre's
`hw/xsixel/SIXEL-PLUS.md` at `6df6e91a494b561a144e29b0623753ee1eb1a9b4`.

`tools/check wire` feeds the pinned VT directly as an independent receiver,
cross-decodes actual relay full and partial streams, compares every pixel with
fixture expectations, and retains streams, replies, actual images and oracles.
It also checks the worked 3×4 payload, bytewise fragmented ST, cancellation,
invalid data and negotiation, duplicate frames, idle attach and confirmed quit.
Detailed slow-link, queue and worker stress checks belong to `tools/check pacing`.

Input remains outside the SIXEL+ byte stream. Each `WR_INPUT` body has exactly
three big-endian u32 words `(kind, first, second)`:

| Kind | First | Second |
|---|---|---|
| 1 key | Linux evdev code, 0–767 | 1 press / 0 release |
| 2 motion | Desktop x, 0–1279 | Desktop y, 0–719 |
| 3 button | Linux BTN_LEFT through BTN_TASK, 272–279 | 1 press / 0 release |
| 4 wheel | 0 vertical / 1 horizontal | Signed two's-complement 1/120 detents, ±12000 maximum |
| 5 reset | 0 | 0 |

The lease and generation in the envelope authorize input. Duplicate edges do
not produce repeated application events. At most 32 distinct keys may be held;
overflow and malformed fields reject the lease. Reset releases held state and
cancels drags; lease loss performs the same cleanup. Wheel delivery includes
Wayland axis-source/frame events. The viewer replaces only consecutive complete,
unsent pointer motions. Older viewers without the cursor bit receive the
software cursor in RGB. On a switch to local mode, any remaining cursor image
is removed before the first full snapshot.
