# How the viewer works

For commands and keyboard shortcuts, see [Using the desktop](using.md).
The examples below run the viewer and host on the same Linux machine.

## Build and run locally

`python3 tools/build-client` builds `build/client/viewer/plan-b-remote` using
pinned SDL3 3.4.18, a native compiler and zlib. SDL is built statically, with
X11 support; the viewer uses system X11 libraries. Nothing is installed.
The source archive is verified against SHA256
`9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3`.
Use `--offline` after populating `source-cache/SDL3-3.4.18.tar.gz`.

Normal use goes through OpenSSH; see [the operator guide](operator.md).
The local injectable relay is also available for diagnostics. For example:

```
build/client/viewer/plan-b-remote --relay /absolute/plan-b-remote-host start local -- foot
build/client/viewer/plan-b-remote --relay /absolute/plan-b-remote-host local
build/client/viewer/plan-b-remote --relay /absolute/plan-b-remote-host attach local
build/client/viewer/plan-b-remote --relay /absolute/plan-b-remote-host exec local -- foot
build/client/viewer/plan-b-remote --relay /absolute/plan-b-remote-host status local
build/client/viewer/plan-b-remote --relay /absolute/plan-b-remote-host stop local
```

The injected local relay above is `plan-b-remote-host`. `connect` is the default
verb. `start`, `status`, `exec` and `stop` do not initialize SDL video. Arguments
after `--` are passed literally as argv. Help and version are headless.
Only `local` is accepted when injecting a relay. Normal targets use OpenSSH.

## Display and session controls

One window presents the fixed RGB desktop with nearest-neighbor,
aspect-preserving scaling and black borders. Display scaling changes the
presentation, never the desktop geometry. The viewer negotiates the native pointer once.
The operating system moves it immediately, even while a frame is in flight.
Older hosts draw a software cursor in the image. For those hosts the viewer
hides its local pointer only inside the viewport.
Close or Ctrl+Shift+D detaches. Ctrl+Shift+Q and terminal SIGINT request stop.
Window keyboard Ctrl+C is reserved for remote input. On broken transport,
the viewer reports failure and the persistent desktop remains discoverable.

Relay executables receive `VERB [-- PROGRAM ARG...]`, no shell text. Their
stdout is either management text or the validated attached readiness line
followed by pure SIXEL+. Viewer replies and lifecycle commands use WR01
records. The client sets `PLAN_B_REMOTE_CONFIRM_EXIT=1` in the viewer relay:
exit 9 then means QUIT was acknowledged and owner cleanup was verified.
Normal relay success remains 0 without this opt-in. Exit 0 or EOF alone
never confirms a viewer stop. The client reports uncertain stop as exit 8;
management commands otherwise preserve the relay's stable exit codes.
Transport adapters must preserve the confirmation exit code.

`tools/check viewer` builds offline and runs native Xvfb tests in private PID
and runtime namespaces. Eight render comparisons cover two window sizes,
two observed display scales and two fixture bitmap font scales, including
the software pointer, every canvas pixel and the letterbox. Native shortcuts,
window close, minimized/restored presentation, idle real leases, SIGINT,
partial EOF, stalled close and confirmed/uncertain shutdown are exercised.

## Keyboard and pointer input

The viewer sends physical US keyboard input, including both key edges and
left/right modifiers. Letters, digits, punctuation, navigation, F1–F12,
keypad and standard modifier scancodes have explicit Linux evdev mappings;
unlisted keys are ignored. Native Wayland clients implement key repeat from
the advertised repeat settings. Remote Ctrl+C reaches the application;
Alt+F1 cycles windows. SDL text/IME events are not forwarded.

Pointer motion, five standard buttons and both wheel axes use the displayed
viewport. Hit coordinates select the same source pixel as nearest-neighbor
rendering, including fractional scaling. Border presses are ignored; a held
button's release is always delivered. Ordinary drags retain surface focus
until the final held button is released, including across popups and empty
background. Applications can request interactive move and resize from their
main surface or a decoration subsurface. Alt+left drag moves and Alt+right
drag resizes managed windows even without decorations. Alt+Space opens
the window menu. Adjacent unsent motions share one position update.
Keys, buttons, wheel events and partially written records preserve ordering.
Mouse events alone do not trigger a texture upload or a new presentation.
Focus loss, minimize and lease termination release all held keys/buttons and
cancel grabs. Surface unmap/destruction cancels its pointer drag.

`tools/check input` verifies the native X11 SDL-to-Wayland path with real
application logs and pixel comparisons at both window sizes, display scales
and bitmap font scales. It covers text/modifiers, wheel, popup hits, border misses,
scaled edge pixels, multi-button drags, move/resize, focus loss, surface death,
abrupt viewer loss and clean reattachment.
