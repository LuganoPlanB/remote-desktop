# plan-b-remote for macOS

Use the arm64 ZIP for Apple silicon or x86_64 for Intel on macOS 15 or newer.
Check the ZIP with `shasum -a 256` against the release's `SHA256SUMS` before
extracting it. The executable is ad-hoc signed. It has no Developer ID signature
or Apple notarization. If your Mac requires notarized downloads, build from
source according to BUILD.md.

Open Terminal in the extracted directory. The client uses your OpenSSH
configuration and system SSH agent. Check login and the remote host key
first, replacing `user@host` with your SSH destination.

```sh
ssh user@host uname -sm
./plan-b-remote --version
./plan-b-remote start user@host -- foot
./plan-b-remote attach user@host
```

Only `attach` and `connect` open a viewer. You can also start or resume in
one step with `./plan-b-remote user@host`. Close the viewer or press
Control+Shift+D to detach. Control+Shift+Q or Control+C in the attached
terminal stops the remote desktop.

```sh
./plan-b-remote status user@host
./plan-b-remote --ssh-config "$HOME/.ssh/config" exec user@host -- foot
./plan-b-remote stop user@host
./plan-b-remote --payload-info
```

The embedded compositor runs on a Linux x86-64 SSH server with a POSIX
shell, GNU core utilities, `flock` and writable shared memory. If foot is
missing, the client uploads it with a font. First use needs GNU `tar` and `gzip`.
The embedded Linux host includes a static Xwayland fallback for X11 apps.
Install the applications themselves on the remote machine.
Use the same release and host digest when resuming from another machine.
Keep the source and notices with the executable when redistributing it.

Copyright (C) 2026-2027 Denis Roio, Plan-B foundation

GNU GPL version 3 or later (GPLv3+). See `LICENSE` for the full terms.
