# Get started

You run the client on the computer in front of you. Your applications run on
the Linux machine you log in to. The first connection copies the host program
to your account. You don’t need root access to install it.

## Choose a download

Get the archive for your **local computer** and `SHA256SUMS` from the
[release page](https://github.com/LuganoPlanB/remote-desktop/releases/latest).
The filenames include the release version in place of `VERSION`.

| Local computer | Archive ending |
| --- | --- |
| Linux, Intel or AMD 64-bit | `linux-x86_64.tar.gz` |
| [macOS 15 or later](macos.md), Apple silicon | `macos-arm64.zip` |
| macOS 15 or later, Intel | `macos-x86_64.zip` |
| [Windows](windows.md), Intel or AMD 64-bit | `windows-x86_64.zip` |
| Windows on Arm | `windows-arm64.zip` |

Files beginning with `plan-b-remote-host-` are [standalone servers](delivery.md#standalone-hosts)
for manual deployment. All five clients automatically deploy to Linux x86-64.

On Linux, open a terminal in the download directory. Replace `VERSION` in
both commands below. Check that the archive reports `OK` before extracting it.

```sh
sha256sum --ignore-missing -c SHA256SUMS
tar -xzf plan-b-remote-vVERSION-linux-x86_64.tar.gz
cd plan-b-remote-vVERSION-linux-x86_64
./plan-b-remote --version
export PATH="$PWD:$PATH"
```

The last line makes the command available in this terminal. You can also use
`./plan-b-remote` from the extracted directory. The Linux viewer needs a local
X11 display or Xwayland and the [runtime libraries](operator.md).

## Check your SSH connection

Replace `user@host` with the server name and login you usually give to SSH.
A host alias from your SSH configuration also works.

```sh
ssh user@host 'uname -sm'
```

Check the server’s host key as you normally would. Look for `Linux x86_64`.
The [server requirements](operator.md) include a writable home directory
that allows executables, a UTF-8 locale and standard Linux command-line tools.

## Open your desktop

```sh
plan-b-remote user@host
```

The first connection can take longer while the client uploads the host and,
if needed, a terminal and font. A Foot terminal should appear in the viewer.
Run `cd` there to work in your home directory. Applications start in `/`.

![Foot displaying a guide to the viewer shortcuts](images/plan-b-remote-terminal.png)

The screenshot shows a demo shell with a shortcut guide. Your own shell prompt will appear instead.

Press **Ctrl+Shift+D** to leave the desktop running. To reconnect from another
computer, use the same release, SSH server and login. Run the same command
again. Use `attach` if you want to check for an existing session without
creating a new one.

[Learn the controls](using.md) or [troubleshoot a failed connection](troubleshooting.md).

## Upgrading

Save your work first. Use the previous client to stop its desktop before
switching versions. A running desktop needs a client with the matching host
binary. Compare the host SHA-256 values from `--payload-info` if in doubt.

If you used `ssh-wayremote`, run `ssh-wayremote stop user@host` with the old
client. The new name has its own cache, runtime directory and settings.
The new client can report `absent` while the old desktop is still running.
It leaves the old files alone.

If you disabled X11, [set the preference](operator.md#x11-applications) in
`~/.config/plan-b-remote/xwayland` **before** your first connection. X11 is
enabled by default. Update any scripts that parse status lines to expect
`PLAN-B-REMOTE/1` and use the new command name.
