# Commands and controls

Use a local terminal for the commands in this guide. A command typed inside
Foot runs on the remote machine. To open another window while you’re attached,
use a second local terminal or launch the application directly from Foot.

## Choose a command

| What you want to do | Local command |
| --- | --- |
| Open your desktop or create one | `plan-b-remote user@host` |
| Start it in the background | `plan-b-remote start user@host` |
| Check whether it’s running | `plan-b-remote status user@host` |
| Join an existing desktop | `plan-b-remote attach user@host` |
| Open another window | `plan-b-remote exec user@host -- foot` |
| Close all applications and end the session | `plan-b-remote stop user@host` |

The default command is `connect`. Both `connect` and `start` accept an initial
application after `--`. If a desktop already exists, they leave its applications
alone. Only `connect` and `attach` open the viewer.

To start with a particular application, give its remote executable and arguments.
For example, if the server has a PDF viewer called Evince, you can open a document
from a path on that server.

```sh
plan-b-remote start user@host -- evince "/srv/shared/meeting notes.pdf"
plan-b-remote attach user@host
```

Your local shell handles the quotes. The client sends each argument separately.
Use absolute paths to remote files. To use a nonstandard SSH port or an identity
file, set it in your SSH config. To choose another config, put
`--ssh-config FILE` before the command.

## Work with windows

| Action | Control in the viewer |
| --- | --- |
| Focus a window | Click it or press Alt+F1 to cycle |
| Move a window | Drag its title bar or hold Alt and drag anywhere with the left button |
| Resize a window | Drag a border or hold Alt and drag with the right button |
| Open the window menu | Press Alt+Space or right-click the Foot title bar |
| Finish a move or resize chosen from the menu | Move the pointer, then click or press Escape |
| Dismiss the menu | Escape |

![Move, Resize and Close in the window menu above Foot](images/plan-b-remote-menu.png)

Right-click inside an application to open its own menu. If your local desktop
uses an Alt shortcut, try the title bar or change the local shortcut. Resizing
the viewer scales the whole desktop. To give an application more space,
resize its window inside the viewer.

Wayland and X11 applications share the desktop. To try an X11 app, run
`xeyes` from Foot if it’s installed on the server. You don’t need `ssh -X`
or a manual `DISPLAY` setting. [Check X11 support](operator.md#x11-applications)
if the app can’t open a display.

## Leave and come back

Close the **viewer** or press **Ctrl+Shift+D** to detach. Closing a window
inside the viewer closes that application. If you close every application,
the desktop stays open. Use `exec` to open a terminal again.

If the connection drops, wait for `status` to report `detached` and run
`attach`. A second viewer can’t displace the first one. To switch computers,
detach before you leave.

**Ctrl+Shift+Q ends the desktop.** So does Ctrl+C in the terminal that
launched the viewer. Ctrl+C inside the viewer goes to the focused application.
Save any work before stopping. A reboot or a server policy that kills processes
on logout can also end the session.

[Get started](getting-started.md) · [Troubleshooting](troubleshooting.md)
