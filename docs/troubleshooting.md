# Troubleshooting

Start with the same account, host alias and SSH configuration you used to
connect. Run these commands on your own computer.

```sh
ssh user@host 'uname -sm'
plan-b-remote --version
plan-b-remote status user@host
```

If SSH itself fails, check the destination, credentials and host key before
trying again. If SSH works, the status line tells you what to do next.

| State | Next step |
| --- | --- |
| `absent` | Run `plan-b-remote user@host` to start a desktop. `attach` alone exits with code 3. |
| `starting` | Wait for the first application to open, then check again. |
| `detached` | Run `plan-b-remote attach user@host`. |
| `attached` | Detach the other viewer. After a dropped connection, allow time for SSH to notice. |
| `stopping` | Wait for the applications to exit before starting again. |

## SSH works but the desktop won’t start

If you see `SSH setup/confirmation failed`, check the error lines above it.
Run the following command locally to read the last host messages. The log
exists only if startup got far enough to create it.

```sh
ssh user@host 'tail -n 50 "/tmp/plan-b-remote-$(id -u)/owner.log"'
```

- **No log.** Check the [host requirements](operator.md). Automatic setup needs
  Linux x86-64, a writable and executable home directory, GNU tools and
  `flock`. Shell startup scripts that print to standard output during
  noninteractive SSH commands can disrupt setup.
- **The first app exits.** Check that the program and its libraries are
  installed on the server. Try the default terminal with no extra arguments.
  The client supplies Foot if it’s missing. A broken installed copy takes
  precedence. The bundled copy needs GNU tar and gzip on first use.
- **Version or digest mismatch.** Use the client that started the desktop to
  resume it and save your work. Then follow the [upgrade steps](getting-started.md#upgrading).
- **Permission error.** Inspect the specific directory mentioned in the
  error. Check [ownership and modes](operator.md) before changing anything.
  Leave the session lock in place.

## The viewer opens but there are no windows

Closing the last application leaves the desktop running. Open a terminal
from a second local shell.

```sh
plan-b-remote exec user@host -- foot
```

If a window won’t move, hold Alt and drag inside it with the left button.
If the local desktop intercepts that shortcut, try dragging the title bar.

## An X11 app says “cannot open display”

Check that you launched it inside the remote desktop. A separate SSH login
doesn’t inherit that desktop’s display. In the remote Foot window, run
`echo "$DISPLAY"`. If the result is empty, check the
[Xwayland setting and log](operator.md#x11-applications). Avoid setting
`DISPLAY=:0` yourself. That display may belong to another session.

## The session disappears after logout

Check that the server keeps user processes and `/tmp/plan-b-remote-UID` after
the last SSH connection closes. If it clears either, ask the administrator
about a persistent user service. A new desktop can’t restore unsaved work
from processes that have already exited.

## What to include in a bug report

Include your client OS and CPU, `--version` output, the remote `uname -sm`
result, the action you took, status and exit code. Review log excerpts before
sharing them. Remove account names, hostnames, file paths and private window
titles. Keep SSH keys and credentials private.

[Exit codes and logs](operator.md#commands-input-and-recovery) · [Documentation](README.md)
