# plan-b-remote documentation

## Using the desktop

- [Get started](getting-started.md) covers downloads, SSH login, the first connection and upgrades.
- [Windows](windows.md) and [macOS](macos.md) explain how to choose and run the right client.
- [Commands and controls](using.md) covers working with several applications, detaching and moving between computers.
- [Troubleshooting](troubleshooting.md) explains what to check when login works but the desktop won’t open, an app can’t find its display or a session disappears.

## Running a server

- [Operator guide](operator.md) lists host requirements, permissions, session files and Xwayland settings.
- [Deployment](delivery.md) covers automatic uploads, manual installation on other CPUs and payload verification.

## Building and maintaining plan-b-remote

- [Build and test](../BUILD.md) from source.
- [Testing and releases](testing.md) covers the test environment, CI and version numbers.
- [Screenshots](screenshots.md) explains how to preview and publish the images from CI.
- [Sessions](session.md) describes the host process, control socket and shutdown sequence.
- [Viewer](viewer.md) covers the SDL client, keyboard, mouse and local relay.
- [Capture](capture.md) and [wire format](wire.md) describe how the host sends desktop changes to the viewer.

[Project overview](../README.md) · [License](../LICENSE) · [Component notices](../notices/README.md)
