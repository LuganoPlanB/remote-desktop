# Build and test plan-b-remote

## Linux build

On Linux x86-64, build the static host and local client, then run the test suite.

```sh
tools/build-host --build-dir build/host-build
python3 tools/build-client --host-build-dir build/host-build
python3 tools/prepare-foot.py --download --cache-only
tools/check all
```

## Windows clients

To cross-compile the Windows x64 console client on Linux, first build the
native client above. Install the MinGW-w64 x86-64 GCC and G++ cross compilers,
windres and Ninja in your build environment. On Ubuntu the compiler package
is `g++-mingw-w64-x86-64-posix`. Then run the following commands.

```sh
python3 tools/build-client --offline --windows --host-build-dir build/host-build
tools/release-client windows x86_64
```

The executable is `build/windows/viewer/plan-b-remote.exe`. The portable ZIP
in `build/windows/package/` includes the source and notices. Set `MINGW_NOTICE`
to the MinGW-w64 copyright file if using a custom toolchain prefix.
For Windows on Arm, put the UCRT LLVM-MinGW toolchain's `bin` first on
PATH. Use the archive and SHA-256 pinned in `.github/workflows/check.yml`.
Set `LLVM_NOTICE` to its `LICENSE.TXT` and keep the MinGW-w64 notice above.

```sh
python3 tools/build-client --offline --windows-arm64 --host-build-dir build/host-build
tools/release-client windows arm64
```

## macOS clients

For [macOS](docs/macos.md), use a native Intel or Apple silicon Mac running
macOS 15 or newer with Xcode command line tools, Python 3.13, Ninja, CMake
and aria2 for downloading SDL.
Verify and extract the Linux x86-64 client tarball from the same commit and
release. Use its matching corresponding source tree, including VERSION.
The build checks the host against the Linux inventory before embedding it.
SDL is statically linked and zlib comes from macOS.

```sh
linux="../plan-b-remote-v$(cat VERSION)-linux-x86_64"
python3 tools/build-client --macos "$linux"
tools/release-client macos "$(uname -m)" --linux-release "$linux"
```

The new ZIPs are in `build/windows-arm64/package/` and
`build/macos-ARCH/package/`. CI checks each package with OpenSSH and a
loopback Paramiko test server on its native platform. Paramiko is a test
dependency only. See [Windows](docs/windows.md) for PowerShell examples.

## Dependencies and offline builds

Client builds on Linux use `dpkg-deb` to extract the pinned font. The build
uses the verified Dyne musl x86-64 compiler to link foot statically. Run
`python3 tools/build-client --fetch-only` to cache SDL and the terminal inputs
listed in `tools/foot-sources.json`. The Windows builds reuse the Linux build
tree. macOS consumes `delivery/foot.tar.gz` from the matching Linux release.
The standalone host builds do not need the terminal toolchain.

The Linux host and client builds may download pinned archives. `--offline` makes their
cache requirement explicit. The optional foot command only populates verified
test packages; no system install or managed host-build output is created.
See [Testing and releases](docs/testing.md) for runtime and CI prerequisites and
`python3 tools/check-clean.py --help` for a clean build. The clean build
starts with a fresh dependency tree, packages the client and tests the guide’s
examples over a local OpenSSH connection.
Build and runtime checks need CMake, zlib/X11 development libraries, Xvfb,
libXtst, Fontconfig, DejaVu Sans Mono, OpenSSH client/server and ccache in
addition to the tools below. On minimal Debian-compatible test systems the
pinned foot package fallback additionally uses dpkg-deb. Its transitive runtime
libraries must be available; extraction is not a general package manager.

The published source archive includes both the base
`packaging/source-files.txt` and the additive `tools/release-sources.txt` list.
`tools/package-client.py` and the clean-source checker use both explicit lists.
The archive needs no Git directory, sibling checkout, or previous build tree.

Build on Linux x86-64. Install build prerequisites
through your normal environment: Python >=3.12 (tar extraction data filters),
Meson >=1.3, Ninja, GNU Make, a native C compiler, pkg-config, m4 and native Expat
development files. Tests additionally use nm, readelf and bubblewrap with working
unprivileged Linux namespaces. Bash runs the two
entry points. ShellCheck is useful for their syntax/lint gate. No command installs
system packages or changes services. Online builds require `aria2c` (package
`aria2`). Downloads are staged privately and verified against the pinned
SHA-256 before entering the cache. Offline builds do not need aria2.

The release builds use [Dyne musl v4.0.0](https://github.com/dyne/musl/releases/tag/v4.0.0)
with GCC 16.2.0. `tools/toolchain.json` pins the archive, compiler and extracted
tree for each target. Extract each toolchain in a separate directory. Set
`DYNE_MUSL_ROOT` to its `dyne/gcc-musl` directory. When unset, the builder
looks in `/opt/dyne/gcc-musl` and also accepts the previously pinned x86-64
GCC 15.1.0 tree for local builds. Release staging requires the v4.0.0 pin.

For example, from a clean checkout with aria2, jq, xz and QEMU user-mode
emulators available, set `target` to one of `arm_64`, `arm_hf`, `riscv_64`
or `x86_64`. Use a fresh build directory per target.

```sh
set -eu
target=arm_64
tool_dir="$PWD/build/toolchains/$target"
mkdir -p "$tool_dir"
archive="dyne-gcc-musl-$target.tar.xz"
digest=$(jq -er --arg t "$target" '.targets[$t].archive_sha256' tools/toolchain.json)
python3 tools/download.py "https://github.com/dyne/musl/releases/download/v4.0.0/$archive" "$digest" "$tool_dir/$archive"
echo "$digest  $tool_dir/$archive" | sha256sum -c -
tar -xJf "$tool_dir/$archive" -C "$tool_dir"
export DYNE_MUSL_ROOT="$tool_dir/dyne/gcc-musl"
tools/build-host --target "$target" --build-dir "build/host-$target"
tools/release-host "$target" "build/host-$target"
```

The last step checks ELF architecture and static linkage, runs the headless
self-test and capture unit test, then writes the standalone binary and its
checksum to `build/release/`. Run the following full viewer checks with the
x86-64 toolchain in a fresh shell.

```sh
tools/build-host                 # populate source-cache, then build
tools/build-host --offline       # verify all cached archives and build
tools/check deps                 # fresh offline build and dependency checks
tools/check static               # last dependency build, six static/runtime checks
tools/check scene                # real wl_shm/xdg-shell clients, six integration checks
tools/check windows              # application lifecycle, three integration checks
tools/check xwayland             # real X11/Wayland, fallback and session lifecycle
tools/check all                  # fresh offline build and every delivered group
build/host/plan-b-remote-host --version  # prints compiled component versions
```

`--source-cache DIR` selects a previously populated archive cache. Every archive
has an exact URL, version and SHA-256 in `tools/sources.json`. wlroots 0.20.3 is
commit `4748d7d6088bf598e8f0858f128b9d2c99f3f6e0`. Pixman 0.46.4 satisfies the
renderer-specific >=0.46.0 floor in that tag (its root Meson file has a lower
floor). Bison 3.8.2 is a native build tool for xkbcommon; it is built privately
because a system parser generator is not assumed.

The default output is `build/`; use `--build-dir DIR` for another isolated
configuration. Each tree contains native Bison and Wayland scanner separately
from musl static target archives. Generated native/cross machine files record
the exact compiler arrays and pkg-config paths. Target resolution clears ambient
compiler and library search variables and uses only `target/{lib,share}/pkgconfig`,
with Meson fallbacks disabled. Native Expat is used only to build the scanner.
Native scanner invocations use its explicit private absolute path. ccache is
enabled when available; compile databases retain the actual invocation.

The wlroots configuration disables optional backends, renderers, allocators,
session, color management, xcb-errors, libliftoff and examples. Headless,
Pixman and SHM remain built in. Its Wayland backend is unconditional, so both
Wayland server and client target archives are built even without a parent display.
No libinput, GBM, Vulkan or GL libraries are needed. Xwayland support is enabled
with pinned static Xau, XCB and xcb-util-wm archives. The build uses XLibre's
mirrors of the X11 protocol headers (`xorgproto`) and libXau at pinned commits,
built with Meson. XCB uses the release archives with generated configure scripts.
The generated xwayland.pc describes the listenfd contract for wlroots.
Each host embeds the matching [Dyne Xwayland v0.1.0](https://github.com/dyne/xwayland/releases/tag/v0.1.0)
static executable from the XLibre port. `tools/xwayland.json` pins the exact
bytes for each target. The build downloads only the selected target with
aria2 and checks its SHA-256 before compressing it into the host. Populate
the offline cache with `tools/build-host --verify-sources --target TARGET
--build-dir build/verification-TARGET` for each desired target.
Release checks verify the compressed bytes and run the matching Xwayland
version probe natively or under QEMU.

The xwayland check uses the pinned executable as an installed fixture and
also tests a system with no executable or XKB tools. It requires libX11 development files,
Foot with a usable font and xeyes (Debian/Ubuntu package `x11-apps`).
For an extracted runtime, set PLAN_B_REMOTE_X11_RUNTIME to its usr directory.
It executes under a private PID namespace and private /tmp, including real
X11 input, mixed focus, move/resize, popups, reconnect and clean shutdown.

Source extraction is staged and renamed only after success, with an archive
identity and full file-tree digest. Incomplete or locally changed extractions
fail. Before reusing any outputs, the builder validates a versioned identity
containing the dependency manifest, full builder recipe, cross template,
toolchain lock and resolved build tools. An unmarked tree or legacy identity
is rejected without adding/replacing its marker. Each configured Make/Meson
subtree additionally requires a receipt of its exact configure command and
configuration-file hashes. Changed, incomplete or unreceipted configurations
fail before their outputs are reused. Receipt writes follow successful setup;
successful Meson regeneration during compilation refreshes its receipt.
Focused static/scene checks use the same guarded offline builder before running
tests, so application Meson regeneration also refreshes its validated receipt.

Recipe or dependency changes require a fresh directory. Recovery never removes
or resets existing output automatically: retain logs, then select an unused
`tools/build-host --offline --build-dir DIR`. To recover the default `build/`,
first stop any build processes you own, preserve/quarantine that entire directory
to an unused task-owned path, and run `tools/build-host --offline` again. Leave
the separate `source-cache/` in place. Do not copy identity/receipt files between
trees or manually stamp legacy output. A second unchanged invocation verifies
and reuses the admitted configurations. These guards prevent an old configured
tree from silently standing in for new inputs. They do not promise byte-identical binaries:
absolute build paths can appear in generated files.

`tools/check deps` retains its new `build/deps-*/build.log` and artifacts. It
rebuilds from the cached archives with deliberately poisoned ambient pkg-config
paths, then checks target isolation, bad digests, missing offline sources,
partial/changed extraction, foreign native libraries, disabled features,
native scanner/musl compiler provenance, unmarked/legacy build identities,
changed recipes/configurations, absent receipts and valid repeated reuse.
An application Meson regeneration regression checks subsequent receipt reuse.
Counts refer to these project checks;
upstream dependency test suites are not executed. Build commands and full Meson
logs, compile databases and generated feature header remain in each build tree.
Generated outputs and downloaded archives stay out of Git. Remove only build
directories you own after their evidence has been consumed.

`tools/check static --build-dir DIR` selects another existing dependency tree.
The host's `--self-test` creates a Wayland display, explicit headless backend,
Pixman renderer, SHM allocator and fixed 1280x720 output. It commits a #204080
scene with an embedded 8x12 pointer and maps the committed buffer, validating
every pixel and reporting the packed RGB CRC32. Output destruction and before/
after fd counts cover cleanup. The checker relocates only the binary into an
otherwise empty bubblewrap namespace: no /usr, /proc, /sys, display socket,
system keymap, theme, environment or device nodes. Private writable `/tmp` and
`/dev/shm` are scratch storage. POSIX SHM is required by the pinned wlroots
allocator; it supplies transient backing buffers, never runtime assets. A
separate check deliberately omits it and requires clean failure/cleanup.
Missing namespace capability fails the checks and is never counted as a skip.

Five isolated render cycles compare 4,608,000 mapped pixels to an independent
RGB oracle (CRC32 `07f949c8`). ELF headers must report x86-64 and contain no
INTERP or NEEDED entry. Help/errors, component versions and asset provenance
are checked separately. No dependency test suite is implied by these counts.

`host/us.xkb` is a fully expanded US keymap generated from xkeyboard-config
2.44 using the pinned libxkbcommon 1.8.1. `tools/keymap-source.json` records its
source URL, archive/output hashes and component selection. Runtime compilation
disables default include paths and environment names. `tools/embed-keymap.py`
turns the checked-in map into a C byte array during the host build; no XKB
installation or generator is required on the deployed host. To regenerate it,
verify/extract that source archive into a private directory, compile
`tools/keymap.c` with the pinned target xkbcommon library and run that helper
against the extracted root. Preserve the resulting output hash and notices.
The fallback pointer in `host/cursor.h` is an original geometric drawing for
this project, independent of cursor themes.

`plan-b-remote-host --desktop` runs the foreground compositor on the private
`plan-b-remote-0` socket under an existing owner-only `XDG_RUNTIME_DIR`. It uses one
1280x720 scale-1 headless output with Pixman, SHM, a #204080 background, xdg-shell,
subcompositor and a seat without physical input discovery. No parent display is
used. READY is published after the first successful composed buffer commit.
SIGINT and SIGTERM cleanly stop; SIGUSR1 is a diagnostic output unplug.
`--desktop --snapshots DIR` saves committed buffers as diagnostic RGB PPMs in
an existing directory. `--desktop --fail-init` exercises failed initialization.

`tools/check scene --build-dir DIR` builds and runs the scene checks against an
existing dependency tree. Tests use short private runtime paths and isolated
bubblewrap filesystems with private scratch SHM, without GPU/display/assets.
Two real wl_shm/xdg-shell connections draw three successive colors, acknowledge
configure and receive monotonic frame callbacks. Every committed image is
compared byte for byte with an independent 1280x720 RGB oracle in order.
The checks cover map/unmap/destroy, empty-scene reconnect, live output unplug,
failed init/first snapshot without readiness, private socket collision, and
socket/listener/fd teardown. Logs and committed PPMs are retained in each build's
`scene-evidence/`; focused command output names their exact paths. Dependency
and static checks remain part of `tools/check all`.

`--desktop -- PROGRAM ARG...` launches an initial app directly, without a shell.
The host sets its private `WAYLAND_DISPLAY` and `XDG_RUNTIME_DIR`, removes parent
display/socket overrides, redirects all app standard streams to `/dev/null`,
closes other inherited descriptors, and resets signal masks and dispositions.
The application and its fonts must exist on the host. Initial exec/setup failure
withholds READY and tears down the display. Subsequent launch failures are
reported without stopping the compositor. Exiting the final window leaves the
desktop ready for another launch. Managed direct children are reaped.

The seat uses the embedded US keymap. New windows receive focus; Alt+F1 cycles
mapped windows, close selects a remaining window, and Alt+Escape is delivered
to the app. Popups remain within their parent's scene subtree. Move/resize
requests require a valid pointer-grab serial for the clicked surface and its
owning toplevel. Alt+left and Alt+right drags support undecorated windows.
Alt+Space and application menu requests open the compositor window menu. The transport-independent owner
operations are declared in `host/desktop.h`; `host/apps.h` exposes asynchronous
exec outcome notification for the owner.

The foreground diagnostic options `--test-control PATH` (private FIFO) and
`--test-control-fd FD` consume bounded newline records with tab-separated fields:
`spawn` plus an argv, `motion X Y`, `button CODE STATE`, `key CODE STATE`, and
`close`. The [session protocol](docs/session.md) accepts the original argument list,
including empty strings and newlines.
Tests drive real Wayland keyboard/pointer events and genuine xdg requests, compare
eight named actual images at 1280x720 scale 1 with original 3x5 glyphs at font 1x,
and preserve logs and PPMs under `build/scene-evidence/`. They check literal argv,
stdio/fd/environment/signal isolation, initial and subsequent exec failure,
setup failure, focus fallback, reaping and launch after the final window closes.
