# TantraOS apps

Apps are built and installed on their own, like apps on any Linux or mobile system. The system image holds only the OS: the shell, the home screen, the services, Settings (the one system app, in `userspace/apps/`) and the libraries apps use. Each folder here is an app project that builds one **app package** (`.tapp`) against the TantraOS SDK, without rebuilding the system.

| Folder | App id | What it does |
|---|---|---|
| `clock/` | `org.tantraos.apps.Clock` | Time and date, stopwatch with laps, countdown timer (urgent notification when done) |
| `files/` | `org.tantraos.apps.Files` | Browses `/data/user`; opens text and pictures; new folder, rename, delete |
| `notes/` | `org.tantraos.apps.Notes` | Plain-text notes in its own data (`notes/*.txt`), newest first; saves as you type, an emptied note is removed |
| `calendar/` | `org.tantraos.apps.Calendar` | Month view, events of the chosen day; all-day or timed events in `events.ini` in its own data; no reminders yet |
| `gallery/` | `org.tantraos.apps.Gallery` | Pictures in `/data/user/Pictures`, newest first, as a grid of cached thumbnails; a viewer with swipe (or arrow keys) to the next one, delete |
| `calculator/` | `org.gnome.Calculator` | GNOME Calculator 48.1, built with its own meson and Vala build from the release tarball |
| `weather/` | `org.tantraos.apps.Weather` | The weather now, hourly and for 7 days from Open-Meteo (no key); cities the user searches for are kept; the last forecast shows offline |
| `music/` | `org.tantraos.apps.Music` | Songs in `/data/user/Music`, played with GStreamer through ALSA; a player bar to pause, skip and seek. Skipped for a system without GStreamer (the M02 until its audio works) |
| `browser/` | `org.tantraos.apps.Browser` | One page at a time on WebKitGTK: back, forward, an address bar that also searches, reload; a mobile user agent, so sites send their phone pages; the web process is held to 384 MB |

## Building

The SDK is the output folder of a system build (`make build`): its `host/` has the cross compiler, the system's libraries and headers, and the tools (meson, ninja, valac). See `sdk/README.md`.

```sh
make apps                          # every app, for QEMU: out/apps/*.tapp
make app APP=notes                 # one app
make apps APPS_SDK=out-m02phone    # for the Galaxy M02 (32-bit ARM)
```

These run in the build container with a small cap (4 GB, 4 CPUs); a C app builds in seconds, Calculator in about a minute. Inside an app folder, `make SDK=<build output>` does the same without the container.

`make build` builds the system, then the apps, then repacks the image with them. After changing only an app, `make app APP=<folder>` and install the package on the phone; nothing else is rebuilt. To put a new app package into the image, `make image` (repacks, compiles nothing).

## Installing

On the phone, as root (the developer console, or a script):

```sh
tantraos-app install org.example.App-1.0-aarch64.tapp   # installs, or updates
tantraos-app list                                       # id, version, origin
tantraos-app remove org.example.App                     # also deletes its data
tantraos-app remove --keep-data org.example.App
tantraos-app info some.tapp                             # manifest and signature
```

From the PC, to a phone with a development image on USB: `make app-install APP=notes APPS_SDK=out-m02phone` builds the app and installs it over the phone's USB console (`tools/tapp-install.py`).

The apps listed in the image's `BR2_PACKAGE_TANTRAOS_APPINSTALL_PREINSTALL` come with the system: their packages are in `/usr/share/tantraos/preinstall`, and `tantraos-app-preinstall.service` installs them at the first boot, and installs newer copies a system update brings. A preinstalled app that the user removes stays removed. Preinstalled apps get the permissions they ask for until the user revokes them, as system apps do; an app the user installs asks the first time it starts.

On /data:

| Path | What |
|---|---|
| `/data/apps/<id>/` | the app's files, owned by root; its sandbox sees them read-only at `/app` |
| `/data/apps/share/applications/<id>.desktop` | its desktop file; the home screen shows it as soon as it appears |
| `/data/apps/db/<id>` | what is installed: the manifest, `Origin=user` or `preinstall` |
| `/data/appdata/<id>/` | its data and `$HOME` (encrypted with the user's storage key) |

In its sandbox (`tantraos-app-run`), an app's `bin/` is first in `PATH`, its `share/` first in `XDG_DATA_DIRS` (settings schemas, translations), and its `lib/` in `LD_LIBRARY_PATH`.

## The package format

A `.tapp` file is a plain tar archive with exactly three files: `manifest`, `payload.tar.gz` and `signature`. `tools/tapp.py` describes it fully, makes packages (`pack`), checks them (`info`) and makes developer keys (`genkey`).

- **Manifest**: `Format`, `Id`, `Name`, `Version` (numbers and dots), `Arch` (`aarch64` or `arm`), `Platform` (the TantraOS platform level the app needs, see `sdk/README.md`), `Key` (the developer's Ed25519 public key).
- **Payload**: the app's files as they appear under `/app`: `bin/`, `share/applications/<id>.desktop` (required), `share/...`, `lib/`. Only files, folders and links that stay inside the app; the installer unpacks it itself and refuses anything else.
- **Signature**: Ed25519, by the key in the manifest, over the manifest's and the payload's SHA-256.

Signatures work as on Android: any developer key may sign a new app, but an update must be signed by the same key as the installed app, and must not have a lower version. The id of a system app cannot be taken. `apps/keys/dev.key.pem` is the development key that signs this tree's apps; a release signs with its own key, kept out of the repository (`make apps KEY=...` in an app folder, or `KEY=` to `make -C apps`).

## Writing an app

1. Make a folder with the app's C sources, `<id>.desktop` and a Makefile that sets `APP_ID`, `APP_NAME`, `APP_VERSION`, `BIN`, `SRCS`, `PKGS` and includes `../app.mk` (copy `notes/Makefile`). An app with its own build system sets `STAGE_RULE` instead and fills `$(ROOT)` (see `calculator/Makefile`).
2. Add the folder to `APPS` in `Makefile`, and its id to the image's preinstall list if it should come with the system.
3. Raise `APP_VERSION` for each release; the installer refuses a lower one.

Conventions:
- GTK 4 + libadwaita (decision D2, `docs/d2-toolkit-choice.md`), `AdwApplication` with the app id; it is also the Wayland app id the shell uses to switch to a running app.
- Windows must fit the screen: in the full-screen shell a window whose minimum size is larger than the screen is a protocol error. Let rows wrap (`GtkFlowBox`) rather than grow wide.
- Back: call `tantraos_back_init()` (`#include <tantraos/back.h>`) on the window. The phone's Back reaches the app as `XF86Back`; libadwaita navigation views go back a page by themselves, and the handler then closes an open dialog, runs the app's own back (or NULL), or minimizes the window, which takes the phone home.
- Permissions the app needs go in its desktop file: `X-TantraOS-Permissions=network;user-files;...` (see `userspace/sandbox/tantraos-app-run`). `X-TantraOS-Access` and `X-TantraOS-Sandbox` are for system apps only; the installer drops them.
- Icons come from GTK's and libadwaita's built-in symbolic sets; no icon theme is installed. The home screen draws `X-TantraOS-Colors` and `X-TantraOS-Glyph`.
- The system has no MIME database (shared-mime-info) and no dconf: tell files by name, and keep settings in a file (`GSETTINGS_BACKEND=keyfile`, as Calculator does).
- Work that can block (D-Bus, the network) is asynchronous. Timers only run while something on screen changes.
