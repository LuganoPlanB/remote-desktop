# plan-b-remote for Windows

Choose the x86_64 ZIP for Intel or AMD and arm64 for Windows on Arm.
In PowerShell, run `Get-FileHash .\plan-b-remote-*.zip -Algorithm SHA256`
and compare the hash for your download with its entry in `SHA256SUMS`.
Extract the ZIP and open PowerShell in its directory. You need the Windows
OpenSSH client (`ssh.exe` on PATH). SDL and zlib are linked into the executable.
There is no installer or separate launcher.

The remote system must be Linux x86-64 with OpenSSH, a POSIX shell, GNU core
utilities, `flock` and writable shared memory. If foot is missing, the client
uploads it with a font. First use needs GNU `tar` and `gzip`.
The embedded Linux host includes a static Xwayland fallback for X11 apps.
Install the applications themselves on the remote machine.
The client uploads its embedded host automatically. Use the same release
and host digest to resume an existing desktop.

Check SSH login and the server's host key with your regular OpenSSH client.
Replace `user@host` with that destination or a host alias from your SSH config.

```powershell
ssh.exe user@host "uname -sm"
.\plan-b-remote.exe --version
.\plan-b-remote.exe status user@host
.\plan-b-remote.exe start user@host -- foot
.\plan-b-remote.exe attach user@host
```

The last command opens the desktop in a resizable window. Close it or press
Ctrl+Shift+D to detach. Run the attach command again to resume. Ctrl+Shift+Q
or Ctrl+C in the attached console stops the remote desktop. To start or
resume in one command, run `.\plan-b-remote.exe user@host`.

Management commands work without opening a window. An optional SSH config
file goes before the verb. Use double quotes around paths containing spaces.

```powershell
.\plan-b-remote.exe --ssh-config "$HOME\.ssh\config" exec user@host -- foot
.\plan-b-remote.exe stop user@host
.\plan-b-remote.exe --payload-info
```

The bundled corresponding source and notices accompany this build. Keep
them with the executable when redistributing it.

Copyright (C) 2026-2027 Denis Roio, Plan-B foundation

GNU GPL version 3 or later (GPLv3+). See `LICENSE` for the full terms.
