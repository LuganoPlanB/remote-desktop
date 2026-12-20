# Operator guide

Use this guide to prepare a server or diagnose a deployment. For day-to-day
commands, see [Using the desktop](using.md). For a failed connection, start
with [Troubleshooting](troubleshooting.md).

## Supported systems

For automatic deployment use a Linux x86-64 host with a Linux x86-64,
[Windows](windows.md) or [macOS](macos.md) client. See also the [standalone builds](delivery.md).
The local Linux client requires system OpenSSH,
an X11 display (including Xwayland supplied by your local desktop), and native zlib and X11
libraries. The Linux client includes SDL3. `ldd plan-b-remote` lists its native dependencies. The embedded host
is static and needs neither graphics hardware nor system XKB/cursor assets.

## Remote account requirements

The SSH host needs a POSIX shell, writable `/dev/shm`, access to its own processes in `/proc`,
GNU coreutils (`uname`, `id`, `stat`, `sha256sum`, `wc`, `dd` supporting
`iflag=count_bytes,fullblock`, `timeout`, `mktemp`, `base64`, `chmod`, `mv`,
`rm`, `mkdir`), util-linux `flock`, and a writable executable home filesystem.
The default app is `foot`. If it is missing from the SSH command PATH,
the client supplies static foot, a private configuration and DejaVu Sans Mono.
First use needs GNU `tar` and `gzip`. This also applies to `-- foot` with no
arguments, including `exec`. Paths, programs with arguments and other apps
use the host's installations and dependencies. Use a UTF-8 login locale. No PTY, remote build or forwarded Wayland socket is used.

Keep the home owned by the login account and unwritable by other users.
`~/.local` and `~/.local/lib` may be 0700, 0750 or 0755; the installation
directory `~/.local/lib/plan-b-remote` and cached executables must be 0700.
Symlinked installation directories are refused. Do not repair permissions by
changing unrelated directories. An executable home is required; a noexec home
fails staging before an app is launched.

Distribute `build/client/viewer/plan-b-remote` together with its matching
`delivery/` directory, including corresponding source, dependency inputs and
notices. See [BUILD.md](../BUILD.md) and [delivery.md](delivery.md). The client
inventory is available without a display:

```sh
plan-b-remote --version
plan-b-remote --payload-info
plan-b-remote --help
```

## What keeps the desktop running

```text
CLI + SDL3 viewer <-- SIXEL+ v1 -- OpenSSH exec -- relay -- Unix control socket
       | input / replies / lifecycle                         |
       +-----------------------------------------------------+
                                                    persistent static host
                                                    wlroots + Pixman + seat
                                                             |
                                                 private Wayland socket
                                                    foot and other apps
```

Only the persistent owner holds the lifetime lock, applications and framebuffer.
The short-lived relay and SSH connection may exit independently. The account's
private runtime is `/tmp/plan-b-remote-UID`, mode 0700, containing separate
`control` and `plan-b-remote-0` sockets, stable `owner.lock`, private `owner.log`,
state and cleanup outcomes. Never delete the lock while an owner can be alive.
Runtime files and processes must survive the final SSH channel closing. PAM
logout cleanup, user-process reaping, reboot, runtime cleanup and SIGKILL can
end that guarantee. An administrator-provided persistent user service or
equivalent retained login environment is required on restrictive hosts.

## Commands, input and recovery

Put the command before the destination. To select a specific port or identity,
supply an SSH configuration file before the command.

```sh
plan-b-remote --ssh-config ./ssh-config start user@host -- foot
plan-b-remote --ssh-config ./ssh-config attach user@host
```

Only one viewer can connect at a time. If you see `BUSY`, check the desktop
state. Close the other viewer or wait for startup to finish. If the connection
dropped, wait for the host to release it before trying `attach` again.

The client requests OpenSSH compression with `-C`. The viewer draws the
pointer locally. Moving it over a static area sends input to the server
without sending pixels back. When you scroll, the host reuses matching rows
from the last acknowledged frame and sends the newly exposed area.

SIGINT and SIGTERM tell the host to shut down and reap managed applications.
SIGKILL ends the session immediately. The next start checks for a dead owner,
removes stale sockets under the lock and creates a new session. It cannot
restore the old applications.

On an incompatible live host, keep it running and use the matching older client
to attach or stop it before upgrading. Failed digest checks, host-key changes,
login denial, missing apps and unsafe permissions are errors, never permission
to bypass verification. For uncertain stop (exit 8), check status before retrying.
For startup failure inspect stderr and the account's private `owner.log` without
sharing secrets. For SSH failures check the same target/config with normal SSH.
Exit codes are 0 success, 1 error, 2 usage, 3 absent, 4 busy, 5 stale, 6 protocol,
7 timeout and 8 uncertain stop.

After confirmed stop and while no client or staging command is running, the
account may remove its own `~/.local/lib/plan-b-remote` cache. Keep the stable
runtime lock in place. Every subsequent remote CLI invocation, even `status`,
can repopulate the cache. To remain uninstalled, issue no further CLI commands.

## X11 applications

X11 support is enabled by default. All clients deploy a host containing
[Dyne Xwayland](https://github.com/dyne/xwayland/releases/tag/v0.1.0).
If no installed executable is found, the host unpacks this static XLibre
build into a sealed Linux memory file. This requires access to `/proc/self/fd`
and permission to execute a memfd. No additional SSH transfer or persistent
installation is needed. The fallback uses software rendering and built-in
bitmap fonts. Its keyboard map defaults to US if system XKB tools are missing.
Install the X11 applications you want to use on the remote machine.

Each desktop reserves its own display and starts Xwayland lazily on the first
X11 connection. Apps receive that display alongside the private Wayland socket;
inherited DISPLAY, XAUTHORITY and WAYLAND_SOCKET values are cleared.

The host looks for `Xwayland` on the SSH login PATH first, then in
`~/.local/bin` and common system directories. An explicit `WLR_XWAYLAND` overrides
discovery and disables the fallback even if the path is invalid. The host
sets `DISPLAY` without SSH X11 forwarding. To check it, run these commands
inside Foot.

```sh
printf 'Wayland=%s X11=%s\n' "$WAYLAND_DISPLAY" "$DISPLAY"
grep '^XWAYLAND ' "$XDG_RUNTIME_DIR/owner.log"
xeyes
```

The log shows `XWAYLAND embedded version=...` when using the fallback.
An empty `DISPLAY` means the shell has no X11 destination. Check the log for
disabled support, a missing executable or a failed display reservation.
If the log shows a display but the shell has a different or empty value,
check shell startup scripts for overrides. Never hard-code `:0`, which may
belong to another desktop. If the values match but the app cannot connect,
check the same log for Xwayland startup and keyboard errors. After installing
Xwayland or changing its settings, save your work, stop the old desktop
with `plan-b-remote stop user@host` and reconnect. Reattaching alone preserves
the old environment.

`plan-b-remote exec user@host -- xterm` opens an independent X11
window beside native Wayland apps. Click to focus or use Alt+F1 to cycle managed
windows. X11 applications can request a move or resize. Menus and tooltips use X11
override-redirect surfaces. Detaching preserves both kinds of applications and
their display; stop closes the server and reaps owned applications. X11 clients
on the same desktop share the usual X11 trust model.

To disable X11 for new desktops, run this in the remote account:

```sh
mkdir -p "$HOME/.config/plan-b-remote"
printf '0\n' > "$HOME/.config/plan-b-remote/xwayland"
```

This works with normal SSH deployment without forwarding environment variables.
Use `1` or remove the file to restore the default. `PLAN_B_REMOTE_XWAYLAND=0` or
`1` in the host process environment overrides the file. Changes apply when a new
desktop is created; stop an existing desktop first. `WLR_XWAYLAND` can select an
alternate executable path. Unavailable or disabled Xwayland leaves DISPLAY unset
and native Wayland apps working. An installed server that fails to start is
reported in the owner log and cannot provide X11 apps; the Wayland desktop
continues running. The compositor uses SHM software rendering and needs no GPU.
