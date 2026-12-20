# Screenshots for the website

Each Linux x86-64 CI run captures the real viewer at 1280 × 720. A temporary
SSH account runs the bundled Foot terminal and the embedded Xwayland server.
The terminal shows a short keyboard guide and the display names from that
session. The test opens the menu, moves and resizes the terminal, then runs
xeyes. It waits for the viewer to draw each scene before saving it.

| Image | What it shows |
| --- | --- |
| `plan-b-remote-terminal.png` | The terminal and keyboard shortcuts |
| `plan-b-remote-menu.png` | The window menu, opened from the title bar |
| `plan-b-remote-x11.png` | An X11 application beside a Wayland terminal |

## Preview a pull request

Open the workflow run in GitHub Actions and download the `screenshots`
artifact. It contains the three PNG files and `screenshots.json`. The manifest
lists the release version, filenames, alt text, dimensions and SHA-256 digests.

## Use a release on the website

Download `screenshots.json` and the images from the same
[release](https://github.com/LuganoPlanB/remote-desktop/releases/latest).
Use the filenames in `images[].file` and the descriptions in `images[].alt`.
Pin the release tag when publishing a page about a particular version.
The release’s `SHA256SUMS` covers the images and manifest as well as the binaries.

## Reproduce the images locally

Follow the [build instructions](../BUILD.md) and run `tools/check all`.
To refresh the captures in an existing test build, run `tools/check docs`.
Then run `python3 tools/screenshots.py`. The PNGs and manifest appear in
`build/release/`. The exporter reads only the three named frames. Keep the
rest of the test directory private.
