# Source origins and notices

Copyright (C) 2026-2027 Denis Roio, Plan-B foundation

plan-b-remote is free software. You can redistribute it and modify it under
the GNU General Public License, version 3 or any later version
(`GPL-3.0-or-later`). It comes without warranty. See `GPL-3` for the full text.

Third-party components retain their own licenses. The desktop scene and
listener structure adapts TinyWL from wlroots 0.20.3, commit
`4748d7d6088bf598e8f0858f128b9d2c99f3f6e0`, `tinywl/tinywl.c` (CC0;
see `tinywl-LICENSE`). Dependency sources are
unmodified and pinned by URL and SHA-256 in `tools/sources.json` and `tools/foot-sources.json`; the same
archives populate the offline source cache. Redistributors should retain this
directory and make the matching source archives available with their build.

| Component | Use | Terms / local notice |
| --- | --- | --- |
| wlroots 0.20.3 | static target | MIT, wlroots-LICENSE |
| Wayland 1.24.0 | static client/server and native scanner | MIT, wayland-COPYING |
| wayland-protocols 1.47 | XML protocol source | MIT, wayland-protocols-COPYING |
| libdrm 2.4.129 | static target / DRM definitions | per-file permissive notices, libdrm-file-notices.txt |
| libxkbcommon 1.8.1 | static target | MIT and component terms, libxkbcommon-LICENSE |
| Pixman 0.46.4 | static target | MIT and component terms, pixman-COPYING |
| libffi 3.4.6 | static Wayland dependency | MIT, libffi-LICENSE; build tooling libffi-LICENSE-BUILDTOOLS |
| zlib 1.3.1 | static target | zlib license, zlib-LICENSE and zlib-README |
| Xau 1.0.12, XCB 1.17.0, xcb-util-wm 0.4.2 | static X11 window manager dependencies | permissive licenses, xau-COPYING, xcb-COPYING, xcb-util-wm-COPYING |
| xorgproto 2024.1, xcb-proto 1.17.0 | build protocol definitions | component permissive terms, xorgproto-COPYING, xcb-proto-COPYING |
| foot 1.21.0, fcft 3.3.1, tllist 1.1.0 | bundled terminal | MIT, foot-LICENSE, fcft-LICENSE, tllist-LICENSE |
| FreeType 2.13.3 | font rendering | FreeType License, freetype-FTL.TXT. Portions of this software are copyright © 2024 The FreeType Project (www.freetype.org). All rights reserved. |
| Fontconfig 2.15.0, Expat 2.7.1 | font selection and configuration | fontconfig-COPYING, expat-COPYING |
| DejaVu Sans Mono 2.37 | bundled terminal font | fonts-dejavu-mono-copyright |
| GNU gperf 3.1 | native build tool only | GPL v3+, GPL-3 |
| Bison 3.8.2 | native build tool only | GPL v3+, bison-COPYING; generated parsers carry upstream skeleton exception notices |
| musl 1.2.5 | toolchain target runtime | MIT and component terms, musl-COPYRIGHT |
| GCC 15.1.0 libgcc | toolchain target runtime | GPL v3 with Runtime Library Exception, GPL-3 and GCC-COPYING.RUNTIME |
| sixel-desktop VT and SIXEL decoder | client decoder, pinned unmodified subset | GPL-3.0-or-later, ssh-desktop-GPL-3.0; client/vendor/ssh-desktop/provenance.json |
| xkeyboard-config 2.44 | source of compiled-in US keymap | component terms, xkeyboard-config-COPYING; source/output hashes in tools/keymap-source.json |

libdrm has no root COPYING file. `libdrm-file-notices.txt` preserves its unique
leading C/header notices, with paths, including header definitions for optional
components. Complete per-file terms and parser exceptions remain in the pinned
source archives. Build-native tools are not shipped inside the target executable.

The expanded keymap preserves xkeyboard-config semantics without runtime
includes. `host/cursor.h` is an original geometric arrow drawn for this project,
with no external image or theme source.

Additional runtime notice sources:

- musl: https://musl.libc.org/releases/musl-1.2.5.tar.gz,
  SHA-256 `a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4`,
  `musl-1.2.5/COPYRIGHT` (full source available from this archive).
- GCC: https://gcc.gnu.org/pub/gcc/releases/gcc-15.1.0/gcc-15.1.0.tar.xz;
  notice copied from
  https://raw.githubusercontent.com/gcc-mirror/gcc/releases/gcc-15.1.0/COPYING.RUNTIME,
  SHA-256 `9d6b43ce4d8de0c878bf16b54d8e7a10d9bd42b75178153e3af6a815bdc90f74`.

The private native scanner also links the build machine's Expat; its binary is
a build tool, outside the distributed static host. Preserve the build machine
package's notice if separately distributing that tool.

The imported decoder source is from https://github.com/dyne/sixel-desktop.git,
commit `9596a9e753f3ac4c03c934a79891bb77c9fcc463`. The seven source/header
files retain their original Dyne.org copyright and SPDX notices and are shipped
under `client/vendor/ssh-desktop/` with their exact hashes and source paths.
No SDL, SSH launcher or X11 server source is imported. The host wire code is an
independent implementation of the cited XLibre SIXEL+ v1 specification.

The SDL viewer links SDL3 3.4.18 under the zlib license (SDL3-LICENSE).
Its complete source is available at
https://github.com/libsdl-org/SDL/releases/download/release-3.4.18/SDL3-3.4.18.tar.gz,
SHA256 `9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3`.
New client code is GPL-3.0-or-later; its viewport implementation is informed by
the attributed ssh-desktop frontend. The client links native system zlib and
SDL's X11 dependencies; the static host dependency contract is unchanged.

Each Linux host embeds [Dyne Xwayland](https://github.com/dyne/xwayland/releases/tag/v0.1.0).
The release page links to the source. `tools/xwayland.json` lists the binary checksums. If the remote
system provides Xwayland, the host uses that installation first.
