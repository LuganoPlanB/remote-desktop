# ssh-wayremote

A persistent headless Wayland desktop over OpenSSH and SIXEL+. Leave a partial
command in foot, close the viewer, and finish it from a new client connection.
The Linux, macOS and Windows console clients open an SDL3 viewer and automatically
upload the embedded static host to Linux x86-64 machines.

Choose a [release download](https://github.com/dyne/ssh-wayremote/releases/latest)
and its `SHA256SUMS`. Run `sha256sum --ignore-missing -c SHA256SUMS` in the
download directory and check that each file you downloaded reports `OK`.

- On macOS 15 or newer, extract `ssh-wayremote-vVERSION-macos-ARCH.zip` and run
  `./ssh-wayremote user@host` in Terminal. Choose `arm64` for Apple silicon or
  `x86_64` for Intel. See the [macOS guide](docs/macos.md).
- On Windows, extract `ssh-wayremote-vVERSION-windows-ARCH.zip` for `x86_64`
  (Intel or AMD) or `arm64` (Windows on Arm) and run
  `.\ssh-wayremote.exe user@host` in PowerShell. See the [Windows guide](docs/windows.md).
- For the Linux viewer, extract `ssh-wayremote-vVERSION-linux-x86_64.tar.gz` and put
  `ssh-wayremote` on your PATH.
- For the standalone Wayland compositor, download `ssh-wayremote-host-vVERSION-linux-TARGET`.
  Choose `x86_64`, `arm_hf` (32-bit ARM hard float), `arm_64` (AArch64) or
  `riscv_64` (64-bit RISC-V). Make it executable with `chmod +x` and run it
  with `--self-test`. See [manual deployment](docs/delivery.md).

Keep the matching source and notices from `ssh-wayremote-vVERSION-source.tar.gz`
or the viewer's `delivery/` directory when redistributing the binaries.
See [BUILD.md](BUILD.md) to build from source.

The host needs OpenSSH, GNU utilities, `flock` and a UTF-8 login locale.
The client prefers the remote `foot`. If it is missing, the client uploads
a static copy with DejaVu Sans Mono on first use. Unpacking needs GNU `tar`
and `gzip`. No remote build, GPU or existing desktop is needed. Every host includes
[Dyne Xwayland](https://github.com/dyne/xwayland) for X11 applications.
An installed Xwayland takes precedence. Run an installed app such as `xeyes`
from Foot and it inherits the desktop's private `DISPLAY`. See “X11 applications” in the
[operator guide](docs/operator.md).

Your host must retain user processes and `/tmp/ssh-wayremote-UID` after the last
SSH logout. Hosts that reap them need an administrator-provided persistent user
service or equivalent environment. Starting a new process session cannot change
that policy. This program never changes host login policy.

These commands use your normal SSH authentication and host-key verification:
Put the built viewer on PATH first, or use its absolute path:

```sh
export PATH="$PWD/build/client/viewer:$PATH"
```

Run the examples one at a time. While a viewer is attached, use a separate local
terminal for management commands, or detach before running the next command.

```sh
ssh-wayremote user@host
ssh-wayremote status user@host
ssh-wayremote attach user@host
ssh-wayremote exec user@host -- foot
ssh-wayremote stop user@host
```

In the first foot window type `cd` and Enter to enter your home, then type
`echo half` **without Enter**. Close the viewer or press Ctrl+Shift+D. After
`status` reports detached, run `attach` from another client, type `way` and
Enter. The same shell prints `halfway`. The owner initially runs apps with cwd
`/`; use `cd` or absolute writable paths for files. Reattach never launches a
replacement application.

To start detached or choose the initial app:

```sh
ssh-wayremote start user@host -- foot
ssh-wayremote start user@host -- /usr/bin/foot --config=/dev/null
```

`start` reports the existing owner if one already exists; it does not replace
its initial app. Closing the final app leaves an empty usable desktop; `exec`
opens a new app. A second viewer gets BUSY without evicting the first.

Ctrl+Shift+Q, `stop`, or Ctrl+C in the **client's launching terminal** quits the
desktop. Ctrl+C inside the desktop goes to the focused app. Losing SSH or an
unexpected viewer exit detaches. SIGINT/SIGTERM to the host cleanly stop it;
SIGKILL destroys the session and no program can recover its state.

The fixed desktop is 1280×720, scale 1, with US physical-key input, mouse
buttons and wheel. The viewer draws the native pointer locally, so moving over
unchanged content sends no desktop pixels back. When scrolling, the host reuses
matching rows from the last acknowledged image and sends the exposed bands.
The viewer preserves aspect ratio at different window sizes and display
scales. X11 apps use installed or embedded Xwayland.

| Action | Control inside the viewer |
| --- | --- |
| Focus a window | Click it or cycle with Alt+F1 |
| Move | Drag the titlebar, or hold Alt and drag anywhere with the left button |
| Resize | Drag a border, or hold Alt and drag with the right button |
| Window menu | Right-click the foot titlebar or press Alt+Space |
| Finish a menu move or resize | Move the pointer and click to finish, or press Escape to end the operation |

The window menu offers Move, Resize and Close. Right-clicks inside an app go
to that app. If your local desktop intercepts an Alt shortcut, use the
titlebar or change the local binding.

No audio,
clipboard, live output resize, named sessions, takeover or ordinary SIXEL fallback.

Run `tools/check all` with a populated source cache to build and execute every
delivered group. `tools/check reconnect` proves real foot continuation through
24 detach/drop cycles in isolated loopback OpenSSH, and `tools/check docs`
walks this README from an empty supported home. Checks fail on missing
prerequisites. Clean-source/CI instructions and measured limits are in
[operator.md](docs/operator.md).
