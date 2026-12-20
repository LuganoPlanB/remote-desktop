# Capturing the remote desktop

The host keeps a copy of the latest desktop so a returning viewer can see
the entire screen even when every application is idle.

The host reads the output buffer after the compositor commits each frame,
including a software output cursor only for legacy viewers and diagnostics.
Current viewers use the local pointer, so motion alone never damages the output.
The host reads the buffer with paired read-only
wlroots data access and copies it into owner storage as top-down packed RGB.
XRGB8888, ARGB8888, XBGR8888 and ABGR8888 are supported. Output dimensions must
match the fixed 1280×720 canvas; row padding is excluded and invalid strides,
formats and unavailable data are rejected. No buffer pointer survives dispatch.

Every readable commit copies the whole canvas, independently of buffer age.
The dirty region accumulates an enclosing clipped box. The first capture, a
missing damage hint and recovery after a failed read mark the full output dirty.
A commit without a buffer leaves the snapshot and generation unchanged.

`desktop_snapshot` exposes the current owner storage for synchronous use only.
A consumer must copy it before the next dispatch. This permits an idle attach
without requesting an application repaint. Capture runs while detached; it
does not encode any wire output.

A failed read preserves the prior successful bytes, marks them unavailable to
new consumers and schedules a full scene repaint after 50 ms. Three retries
bound this recovery. Persistent startup failure withholds readiness and shuts
down cleanly. After readiness, exhausted retries leave dispatch running and
the snapshot unavailable until a later readable commit recovers it.

`tools/check capture` runs a buffer access test and four isolated compositor
tests. They retain actual and independently generated 1280×720 PPM images,
including original bitmap glyphs at 1× and 2×, overlapping synchronized
subsurfaces, offscreen updates, clipped windows, software cursor movement,
unchanged idle snapshot generations and failed-read recovery without app paint.
The foreground diagnostic control exposes `snapshot`, `cursor` and `read-fail`
for these checks; these are separate from the session protocol.
