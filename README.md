# plan-b-remote

Run graphical Linux applications over SSH. Close the viewer on your laptop,
open it on another computer and pick up where you left off. Even a command
you’ve only half typed stays in the terminal.

[Download a release](https://github.com/LuganoPlanB/remote-desktop/releases/latest) ·
[Get started](docs/getting-started.md) · [Documentation](docs/README.md)

![Xeyes and a Foot terminal on the same remote desktop](docs/images/plan-b-remote-x11.png)

## Try it

Choose the client for Linux, [macOS](docs/macos.md) or
[Windows](docs/windows.md). You need SSH access to a Linux x86-64 machine
that keeps your processes running after logout. You can use a server without
a screen, a GPU or a desktop environment.

Once the client is on your PATH, use the same destination you use with SSH.

```sh
plan-b-remote user@host
```

The first connection uploads a Wayland compositor and opens Foot.
If the server lacks Foot or Xwayland, plan-b-remote supplies them. Other
applications run from their usual installation on the server.

Type `echo half` **without pressing Enter**. Close the viewer or press
**Ctrl+Shift+D**. Back in your local terminal, check that the desktop is
detached, then reconnect.

```sh
plan-b-remote status user@host
plan-b-remote attach user@host
```

Type `way` and press Enter. The shell prints `halfway`.

## Open another window

From a second local terminal, open another Foot window or run an installed
X11 application such as xeyes.

```sh
plan-b-remote exec user@host -- foot
plan-b-remote exec user@host -- xeyes
```

Click a window to focus it. Hold Alt and drag with the left mouse button
to move it or the right button to resize it. Alt+Space opens the window menu.
See the [controls and commands](docs/using.md) for more shortcuts.

**To end the session**, save your work and press Ctrl+Shift+Q in the viewer
or run the following command locally. This closes the remote applications.

```sh
plan-b-remote stop user@host
```

## How it works

The remote desktop belongs to your login account. One viewer at a time
can connect to it. OpenSSH handles authentication and host keys. The viewer
draws the pointer locally and receives screen updates over the SSH connection.
The desktop stays at 1280 × 720 when you resize the viewer. Keyboard input
uses US key positions. Audio and clipboard sharing are unavailable.

See [server setup](docs/operator.md), [troubleshooting](docs/troubleshooting.md)
or the [build instructions](BUILD.md). If you used an earlier release under
the old name, read [upgrading](docs/getting-started.md#upgrading) first.

## License

Copyright (C) 2026-2027 Denis Roio, Plan-B foundation

You may use, share and modify plan-b-remote under the
[GNU General Public License, version 3 or later](LICENSE) (GPLv3+).
It comes without warranty. Bundled components retain their
[own licenses](notices/README.md).
