# Testing and releases

Start with the [build instructions](../BUILD.md). To preview the images from
a test run, see [Screenshots](screenshots.md).

## Local tests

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

## Release checks

GitHub Actions runs `tools/check all` on a fresh Ubuntu 24.04 x86-64 runner
for pull requests, pushes to `main` and manual checks. Each build verifies its
Dyne musl v4.0.0 toolchain and pinned dependencies before compiling offline.
Parallel jobs cross-compile the ARM hard-float, AArch64 and RISC-V hosts and
run rendering and capture checks under QEMU. The read-only jobs retain logs
for seven days. Only the publish job on a qualifying push to `main` has write
access. It waits for all four Linux host builds and the native Windows and macOS
tests, then verifies the combined checksums before publishing the binaries,
source, screenshots and manifest.

The initial release uses `VERSION`. After that, ietf-tools/semver-action
compares the latest reachable release tag with the commit under test.
Use Conventional Commits such as `fix:` for patches and `feat:` for minor
releases. A push without a version bump still runs the tests. CI writes
the selected version into its checkout before building, so the matching
source in `delivery/` contains the exact release version. For a local
rebuild from a Git tag, write its version without the leading `v` into
`VERSION` before building.

## Earlier loopback measurements

One run on Linux x86-64 with real OpenSSH and foot 1.21.0, Pixman 1280×720,
software SDL/Xvfb and DejaVu Sans Mono at 16/32px covered 24 reconnections (12 clean detaches,
12 abrupt disconnects). The run used both 1280×720 and 1024×768 viewer windows and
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
Network latency will vary on a remote connection. Logs record
exact conditions and hashes; 88 PPMs cover before/after terminal/counter images.
Every isolated final cleanup recorded no live test daemons. Those tests use
PAM-disabled synthetic loopback accounts that retain processes after logout;
they do not establish survival on a host that reaps user processes.
