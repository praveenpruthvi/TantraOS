# TantraOS system app

Settings, the one app that is part of the system, in GTK 4 + libadwaita (decision D2, `docs/d2-toolkit-choice.md`). The `tantraos-apps` Buildroot package installs it into `/usr/bin`, with its `.desktop` file in `/usr/share/applications` (the file name is the app id). Every other app is a package built and installed apart from the system: see `apps/README.md`.

| App | App id | What it does |
|---|---|---|
| `settings.c` | `org.tantraos.apps.Settings` | Quick settings through `tantraos-settingsd` (system bus), Wi-Fi networks through iwd (list, join with a password, disconnect, forget; IP address and other details of the connected one, from systemd-networkd; `--page=wifi` opens that page), VPNs (WireGuard configurations kept by `tantraos-settingsd`, turned on and off; `--page=vpn`), app permissions, screen lock PIN through `tantraos-pin`, storage, memory, About phone |

`memhog.c` is not an app: `tantraos-memhog` is the memory-pressure helper the memory tests run.

Conventions:
- One C file per app, `AdwApplication` with a unique app id; the id is also the Wayland app id the shell uses to switch to a running app.
- Windows must fit the screen: in the full-screen shell a window whose minimum size is larger than the screen is a protocol error. Let rows wrap (`GtkFlowBox`) rather than grow wide.
- Icons come from GTK's and libadwaita's built-in symbolic sets; no icon theme is installed (an unknown name draws a broken-image icon).
- The image has no MIME database (shared-mime-info): tell pictures by file name, as Files and Gallery do.
- Work that can block (PIN hashing, D-Bus) is asynchronous. Timers only run while something on screen changes.
- Back: every app calls `tantraos_back_init()` (`<tantraos/back.h>`, from the SDK: `sdk/include`) on its window. The phone's Back reaches the app as `XF86Back`; libadwaita navigation views go back a page by themselves, and the handler then closes an open dialog, runs the app's own back (or NULL), or minimizes the window, which takes the phone home.
- `gtk-settings.ini` is installed as `/etc/gtk-4.0/settings.ini` (no window buttons, DejaVu Sans).

Build on a host with libadwaita-1 for a quick check: `make CFLAGS=-I../../sdk/include` (Settings needs `tantraos-settingsd` and `tantraos-pin` for the parts that use them).
