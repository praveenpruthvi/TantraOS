# TantraOS apps

System apps in GTK 4 + libadwaita (decision D2, `docs/d2-toolkit-choice.md`), built by the `tantraos-apps` Buildroot package into `/usr/bin` and listed on the home screen through their `.desktop` files (installed to `/usr/share/applications`; the file name is the app id).

| App | App id | What it does |
|---|---|---|
| `settings.c` | `org.tantraos.apps.Settings` | Quick settings through `tantraos-settingsd` (system bus), Wi-Fi networks through iwd (list, join with a password, disconnect, forget; `--page=wifi` opens that page), VPNs (WireGuard configurations kept by `tantraos-settingsd`, turned on and off; `--page=vpn`), screen lock PIN through `tantraos-pin`, storage, memory, About phone |
| `clock.c` | `org.tantraos.apps.Clock` | Time and date, stopwatch with laps, countdown timer (urgent notification when done) |
| `files.c` | `org.tantraos.apps.Files` | Browses `/data/user`; opens text and pictures; new folder, rename, delete |
| `notes.c` | `org.tantraos.apps.Notes` | Plain-text notes in its own data (`notes/*.txt`), newest first; saves as you type, an emptied note is removed |
| `calendar.c` | `org.tantraos.apps.Calendar` | Month view, events of the chosen day; all-day or timed events in `events.ini` in its own data; no reminders yet |
| `gallery.c` | `org.tantraos.apps.Gallery` | Pictures in `/data/user/Pictures`, newest first, as a grid of cached thumbnails; a viewer with swipe (or arrow keys) to the next one, delete |
| `weather.c` | `org.tantraos.apps.Weather` | The weather now, hourly and for 7 days from Open-Meteo (no key); cities the user searches for are kept; the last forecast shows offline. Built when libsoup 3 and json-glib are in the image |
| `music.c` | `org.tantraos.apps.Music` | Songs in `/data/user/Music`, played with GStreamer through ALSA; a player bar to pause, skip and seek. Built when GStreamer is in the image (not on the M02 until its audio works) |
| `browser.c` | `org.tantraos.apps.Browser` | One page at a time on WebKitGTK (webkitgtk-6.0): back, forward, an address bar that also searches, reload; a mobile user agent, so sites send their phone pages; the web process is held to 384 MB. Built when WebKitGTK is in the image |

Calculator is GNOME Calculator 48.1, packaged in `buildroot/package/gnome-calculator/` (not in this directory).

Conventions:
- One C file per app, `AdwApplication` with a unique app id; the id is also the Wayland app id the shell uses to switch to a running app.
- Windows must fit the screen: in the full-screen shell a window whose minimum size is larger than the screen is a protocol error. Let rows wrap (`GtkFlowBox`) rather than grow wide.
- Icons come from GTK's and libadwaita's built-in symbolic sets; no icon theme is installed (an unknown name draws a broken-image icon).
- The image has no MIME database (shared-mime-info): tell pictures by file name, as Files and Gallery do.
- Work that can block (PIN hashing, D-Bus) is asynchronous. Timers only run while something on screen changes.
- Back: every app calls `tantraos_back_init()` (`tantraos-back.h`) on its window. The phone's Back reaches the app as `XF86Back`; libadwaita navigation views go back a page by themselves, and the handler then closes an open dialog, runs the app's own back (or NULL), or minimizes the window, which takes the phone home.
- `gtk-settings.ini` is installed as `/etc/gtk-4.0/settings.ini` (no window buttons, DejaVu Sans).

Build on a host with libadwaita-1 for a quick check: `make` (the apps need `tantraos-settingsd` and `tantraos-pin` for the parts that use them).
