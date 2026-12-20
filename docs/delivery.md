# Deploying the host

For a first connection, see [Get started](getting-started.md). This guide covers
what the client uploads, how to verify it and when to use a standalone host.

## Inspect the embedded host

`python3 tools/build-client --offline --host-build-dir BUILD` rebuilds and tests the
static host, then embeds that exact binary as zlib data in the SDL client.
CMake checks host content on each build, so a changed host regenerates the
payload before linking even if timestamps are preserved or an older host is
selected. Missing or dynamic host binaries fail the build.

`plan-b-remote --payload-info` prints OS, CPU, protocol, version, original and
compressed sizes, SHA-256 digests for the host, terminal archive and embedded
Xwayland, and host dependency versions as JSON without opening
a window. `--extract-host NEW_PATH [OS CPU]` verifies decompression, size, SHA-256
and ELF identity before creating a private executable. Existing paths are never
overwritten. The embedded payload only supports `linux x86_64`. Other targets fail before any
file creation. Extraction is a local inspection tool.

The client contains all host payload bytes and can be relocated on a compatible
Linux client system without sibling trees or adjacent payload files. The SDL
client still uses its native system libraries. `build/client/viewer/delivery/`
contains the matching inventory, client digest, complete project source archive,
source file digests, pinned dependency download URLs/hashes and build inputs,
and third-party notices. Distribute this directory alongside the client to
keep the GPLv3+ source and third-party notices with the binaries.
Dependency sources can be reconstructed from the pinned source manifest with
`tools/build-host`; its offline mode requires a populated source cache.

## Standalone hosts

The release includes four statically linked Linux executables. Each contains
the matching Dyne Xwayland binary. The host prefers an installed Xwayland
and uses the embedded copy when missing. See [X11 applications](operator.md#x11-applications).
The `x86_64` file is identical to the one extracted by the viewer.
The `arm_hf`, `arm_64` and `riscv_64` files are for manual deployment.
Linux, Windows and macOS clients automatically deploy to Linux x86-64 hosts.

After checking the release checksum, install the matching file on the target
as `plan-b-remote-host` on your PATH with mode 0755. Run these commands on
that machine to test rendering, start an installed Wayland application in
a detached desktop, inspect the session and stop it.

```sh
plan-b-remote-host --self-test
plan-b-remote-host start -- foot
plan-b-remote-host status
plan-b-remote-host stop
```

The host needs writable shared memory in `/dev/shm` and access to its own
processes in `/proc`. Applications and optional Xwayland run on that machine.
The `attach` and `connect` commands speak the viewer protocol over standard
input and output. Use a matching viewer to display the session.

## Payload checks

Run `tools/check payload` to compare extracted bytes to the tested original,
inspect ELF metadata independently, run the relocated static self-test, and
exercise corrupted data, stale regeneration, unsupported targets and missing
payload inputs.

## Connect over OpenSSH

Run `plan-b-remote user@host`, or place a verb before the destination:

```sh
plan-b-remote start user@host -- foot
plan-b-remote attach user@host
plan-b-remote exec user@host -- foot
plan-b-remote status user@host
plan-b-remote stop user@host
```

OpenSSH handles the destination, authentication, agent, normal host verification
and SSH configuration. `--ssh-config FILE` before the verb selects an alternate
configuration file, including port and identity settings. No host trust is
enrolled or bypassed. The client requests no PTY and uses no remote build tools.
The host needs Linux x86-64, a POSIX shell, coreutils (`uname`, `stat`, `sha256sum`,
`wc`, `dd` with `iflag=count_bytes,fullblock`, `timeout`, `mktemp`, `base64`),
util-linux `flock`, and a readable `/proc` for its own processes. The bundled
terminal needs GNU `tar` and `gzip` on first use. Other applications, fonts and
their runtime dependencies must already be installed on the host.
Use a UTF-8 login locale for terminal applications.

The client probes the platform before transmitting any payload bytes. A fixed
bootstrap receives `PBRPAYLOAD/1 SHA256 SIZE`, reuses an exact verified executable,
or requests the raw verified embedded host. New files are staged with private
permissions under `~/.local/lib/plan-b-remote/.upload.*`, checked for exact size
and SHA-256, tested for executability, then renamed to
`host-VERSION-SHA256`. The final installation directory must have mode 0700 and
the files mode 0700. Symlinked installation directories are refused. Concurrent
uploads and owner creation are serialized by a deployment lock. No installed
executable is overwritten. Failed and interrupted transfers remove their own
temporary files; a hard-killed remote bootstrap can leave an inert temporary
file which may be removed manually when no staging command is running.

Verbs and application argv then use `PBRARGS/1 VERB COUNT`, followed by one
`BYTE_LENGTH BASE64` line per argument. The protocol is bounded to 64 arguments
and the host command size limit. Empty arguments, literal metacharacters and
embedded or trailing newlines survive without interpolation into shell text.
The bootstrap compares the live owner's executable digest through its validated
status and `/proc/PID/exe`. A different owner version is left running; use its
matching client to attach or stop it. A damaged cached executable fails closed
and requires explicit repair. There is no automatic desktop restart or takeover.

For a new default desktop or a bare `-- foot`, the bootstrap checks the remote
PATH first. When foot is absent it requests `PBRBOOT/1 foot`. The client sends
`PBRFOOT/1 SHA256 SIZE MANIFEST_SHA256` and only sends the archive if requested
with `PBRBOOT/1 foot-upload`. The bootstrap verifies size and SHA-256 before
extracting into a private staging directory. It verifies the manifest digest
and all listed files before publishing `foot-SHA256` and on reuse. A failed
verification stops the launch. The package includes a static Linux x86-64 foot,
a private font configuration, DejaVu Sans Mono and notices. It uses
`xterm-256color` and starts the remote user's shell. The standalone host and
local relay use host-installed apps.

After the setup marker, the same SSH channel carries the existing relay records
and SIXEL+ stream. Bounded startup chatter is routed to stderr; image data is
consumed by the SDL viewer. Management commands work without SDL video and leave
stdin untouched. Terminal SIGINT reaches the viewer, which sends explicit quit
and waits for the remote confirmation before reporting success. An interrupted
setup or failed confirmation reports uncertainty; check `status` before retrying
a command that could already have taken effect.

Detach and reconnect require a host policy which retains the user's processes
and private runtime after the last SSH logout. Restrictive systems need an
administrator-provided persistent user service or equivalent environment. The
client does not change host system policy.

`tools/check ssh` runs an unmodified loopback-only sshd in fresh PID, network and
filesystem namespaces. Its synthetic account, empty homes, generated keys and
pinned test host trust are isolated from real user homes and credentials. It
checks upload/cache/concurrency, interruption and verification failure, target
and login rejection, host-key changes, version mismatch, literal argv, stderr
separation and actual SDL attach/detach/quit over SSH.
