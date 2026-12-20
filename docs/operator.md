# Operator guide

## Supported environment and distribution

For automatic deployment use a Linux x86-64 host with a Linux x86-64,
[Windows](windows.md) or [macOS](macos.md) client. See also the [standalone builds](delivery.md).
The local Linux client requires system OpenSSH,
an X11 display (including Xwayland supplied by your local desktop), native
zlib/X11 runtime libraries and the SDL3 libraries linked into the distributed
client. `ldd ssh-wayremote` lists its native dependencies. The embedded host
is static and needs neither graphics hardware nor system XKB/cursor assets.

The SSH host needs a POSIX shell, readable `/proc` for its own processes,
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
directory `~/.local/lib/ssh-wayremote` and cached executables must be 0700.
Symlinked installation directories are refused. Do not repair permissions by
changing unrelated directories. An executable home is required; a noexec home
fails staging before an app is launched.

Distribute `build/client/viewer/ssh-wayremote` together with its matching
`delivery/` directory, including corresponding source, dependency inputs and
notices. See [BUILD.md](../BUILD.md) and [delivery.md](delivery.md). The client
inventory is available without a display:

```sh
ssh-wayremote --version
ssh-wayremote --payload-info
ssh-wayremote --help
```

## Architecture and lifetime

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
private runtime is `/tmp/ssh-wayremote-UID`, mode 0700, containing separate
`control` and `wayremote-0` sockets, stable `owner.lock`, private `owner.log`,
state and cleanup outcomes. Never delete the lock while an owner can be alive.
Runtime files and processes must survive the final SSH channel closing. PAM
logout cleanup, user-process reaping, reboot, runtime cleanup and SIGKILL can
end that guarantee. An administrator-provided persistent user service or
equivalent retained login environment is required on restrictive hosts.

## Commands, input and recovery

The [README](../README.md) is the walkthrough. Verbs precede the target, and
`--ssh-config FILE` precedes the verb for SSH port/identity/host settings:

```sh
ssh-wayremote --ssh-config ./ssh-config start user@host -- foot
ssh-wayremote --ssh-config ./ssh-config attach user@host
```

The default connect atomically starts if absent, or joins an idle desktop.
`attach` requires one; `status` reports absent/starting/detached/attached/stopping.
`start` never creates a second owner; `exec` opens another app. Repeated stop
is harmless. Management commands work without video. A BUSY result means an
exclusive viewer or startup transition holds admission: close that viewer or
wait for startup; there is no takeover. A broken transport eventually releases
its lease; check status and attach again.

The client requests OpenSSH compression with `-C`. Current peers use a native
local pointer and lossless vertical scroll copies. Motion still reaches
applications, and hover effects and drags stream the resulting pixel changes.
Older peers can continue to use host-drawn pointers and ordinary RGB patches.

Input uses US physical key positions with both press/release edges, modifiers,
navigation and function keys; IME text is not forwarded. Alt+F1 changes app
focus. Drag a titlebar or border when the application provides one. Alt+left
drag moves any managed window and Alt+right drag resizes from its bottom right.
Alt+Space opens Move, Resize and Close for the focused window at the pointer.
Apps such as foot can also request this menu on a titlebar right-click.
Choose Move or Resize, move the pointer, then click to finish. Escape dismisses
the menu or ends placement. The pointer uses aspect-preserving
nearest-neighbor coordinates; border clicks are ignored. Focus loss and detach
release held keys/buttons. The output stays 1280×720 at scale 1 regardless of
window size or display scale; apps choose their own font size.

Close/Ctrl+Shift+D detach. Ctrl+Shift+Q, explicit stop and terminal SIGINT
request confirmed shutdown. SIGINT/SIGTERM to the host stop cleanly and reap
managed apps. SIGKILL cannot clean up immediately. Later discovery/start
recognizes the dead owner and reclaims stale endpoints under the lifetime lock,
creating a fresh identity. It never restores a dead application's state or
signals an unrelated PID from stale metadata.

On an incompatible live host, keep it running and use the matching older client
to attach or stop it before upgrading. Failed digest checks, host-key changes,
login denial, missing apps and unsafe permissions are errors, never permission
to bypass verification. For uncertain stop (exit 8), check status before retrying.
For startup failure inspect stderr and the account's private `owner.log` without
sharing secrets. For SSH failures check the same target/config with normal SSH.
Exit codes are 0 success, 1 error, 2 usage, 3 absent, 4 busy, 5 stale, 6 protocol,
7 timeout and 8 uncertain stop.

After confirmed stop and while no client or staging command is running, the
account may remove its own `~/.local/lib/ssh-wayremote` cache. Keep the stable
runtime lock in place. Every subsequent remote CLI invocation, even `status`,
can repopulate the cache. To remain uninstalled, issue no further CLI commands.

## Verification, CI and measured conditions

Runtime tests require working bubblewrap unprivileged user/PID/network/mount
namespaces, `/usr/sbin/sshd`, `ssh`, `ssh-keygen`, Xvfb, libX11, libXtst,
Fontconfig, DejaVu Sans Mono, Python, readelf/nm, and the build prerequisites
in BUILD.md, including ccache (also exercised by payload tests). Test foot must
be available as `/usr/bin/foot` inside the isolated PATH. On a Debian-compatible
amd64 runtime, the optional private fallback verifies pinned Debian trixie
foot 1.21.0-2, libfcft and libutf8proc packages with SHA256 before extraction;
it relies on the system's remaining compatible runtime libraries and fonts.
It is a test dependency, never installed into the host system or shipped as
the desktop app. Prepare its cache without creating a managed build tree:

```sh
python3 tools/prepare-foot.py --download --cache-only
```

Without `--download` it verifies an existing cache offline. Explicit extraction
also supports a previously nonexistent nested destination:

```sh
python3 tools/prepare-foot.py --build-dir build/test-runtime
```

Keep that test-runtime separate from a future host build directory, whose
admission requires unused output. Populate the native dependency/SDL source
cache using the build commands in BUILD.md before offline tests. Normal groups:

```sh
tools/check docs
tools/check reconnect
tools/check all
python3 tools/check-clean.py --work-dir /absolute/workspace/tmp/clean-check --source-cache /absolute/archive-cache
```

The clean command requires an unused destination outside `/tmp` (the runtime
namespace masks `/tmp`). It copies only explicit release sources and archive
bytes, builds from scratch, runs `tools/check all` offline and retains
`check-all.log`, `result.json`, source SHA256 manifest and build/evidence files.
No sibling checkout or prior build output is copied. Its one-hour timeout
records exit 124 and interrupts the check runner so it settles its owned
build/test sessions before returning; failed checks preserve their
original status. Result metadata includes platform, tool versions, binary hashes
and test summaries. Missing prerequisites fail instead of skipping.

GitHub Actions runs `tools/check all` on a fresh Ubuntu 24.04 x86-64 runner
for pull requests, pushes to `main` and manual checks. Each build verifies its
Dyne musl v4.0.0 toolchain and pinned dependencies before compiling offline.
Parallel jobs cross-compile the ARM hard-float, AArch64 and RISC-V hosts and
run rendering and capture checks under QEMU. The read-only jobs retain logs
for seven days. Only the publish job on a qualifying push to `main` has write
access. It requires all four builds and verifies the combined checksums.

The initial release uses `VERSION`. After that, ietf-tools/semver-action
compares the latest reachable release tag with the commit under test.
Use Conventional Commits such as `fix:` for patches and `feat:` for minor
releases. A push without a version bump still runs the tests. CI writes
the selected version into its checkout before building, so the matching
source in `delivery/` contains the exact release version. For a local
rebuild from a Git tag, write its version without the leading `v` into
`VERSION` before building.

Measured on Linux x86-64 with real OpenSSH and foot 1.21.0, Pixman 1280×720,
software SDL/Xvfb and DejaVu Sans Mono at 16/32px: 24 continuations (12 detach,
12 abrupt transport kills) used both 1280×720 and 1024×768 viewer windows and
1×/2× display scales. Each first reconnect frame decoded as one full origin
rectangle with ID1, before deltas. The 24 non-slow first-frame streams were
21,975–69,755 bytes; two high-entropy third-Wayland-fixture samples were
3,337,560 and 3,337,615 bytes. Queue peak
was 3,339,635 bytes, within advertised packet plus control caps. The slow-reader
case used a 4096-byte pipe, 450ms unread interval and 1ms pause per read; the
counter and frame callbacks advanced during that interval.

Observed CLI-launch-to-visible-capture time for the 24 post-disconnect resumes
was 0.5157–0.5208 seconds (median 0.5181), including
a deliberate 0.4-second harness sampling delay plus resize/focus overhead.
This is a local observation bound, not an Internet latency claim. Logs record
exact conditions and hashes; 88 PPMs cover before/after terminal/counter images.
Every isolated final cleanup recorded no live test daemons. Those tests use
PAM-disabled synthetic loopback accounts that retain processes after logout;
they do not establish survival on a host that reaps user processes.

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
`~/.local/bin` and common system directories. An explicit `WLR_XWAYLAND`
overrides discovery and suppresses the fallback even when invalid. Neither a shell startup file nor SSH X11 forwarding
is needed. Inside Foot, check the session with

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
with `ssh-wayremote stop user@host` and reconnect. Reattaching alone preserves
the old environment.

For example, `ssh-wayremote exec user@host -- xterm` opens an independent X11
window beside native Wayland apps. Click to focus or use Alt+F1 to cycle managed
windows. Application requests move/resize windows; menus and tooltips use X11
override-redirect surfaces. Detaching preserves both kinds of applications and
their display; stop closes the server and reaps owned applications. X11 clients
on the same desktop share the usual X11 trust model.

To disable X11 for new desktops, run this in the remote account:

```sh
mkdir -p "$HOME/.config/ssh-wayremote"
printf '0\n' > "$HOME/.config/ssh-wayremote/xwayland"
```

This works with normal SSH deployment without forwarding environment variables.
Use `1` or remove the file to restore the default. `SSH_WAYREMOTE_XWAYLAND=0` or
`1` in the host process environment overrides the file. Changes apply when a new
desktop is created; stop an existing desktop first. `WLR_XWAYLAND` can select an
alternate executable path. Unavailable or disabled Xwayland leaves DISPLAY unset
and native Wayland apps working. An installed server that fails to start is
reported in the owner log and cannot provide X11 apps; the Wayland desktop
continues running. The compositor uses SHM software rendering and needs no GPU.
