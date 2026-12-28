# TantraOS SDK

What TantraOS apps are built against. The `tantraos-sdk` Buildroot package puts this folder's files into the system build's staging area and makes sure the platform libraries and the app build tools are built; the build output's `host/` folder is then the SDK that `make apps` uses (`apps/README.md`).

| In the SDK | Where |
|---|---|
| Cross compiler, `pkg-config` for the system's libraries | `host/bin/<tuple>-gcc`, `host/bin/pkg-config` |
| meson (with `host/etc/meson/cross-compilation.conf`), ninja, valac, glib-compile-schemas | `host/bin/` |
| The system's headers and libraries | `host/<tuple>/sysroot/usr` |
| `<tantraos/back.h>`: the phone's Back in GTK apps | `include/tantraos/back.h` here |
| `<tantraos/clock.h>`: does the user want a 12-hour or a 24-hour clock | `include/tantraos/clock.h` here |
| Vala bindings for libadwaita and GtkSourceView | `vapi/` here (from Ubuntu's dev packages of the same versions, unchanged: the system builds no GObject Introspection data to generate them) |

## Platform level 1

An app's manifest names the platform level it needs (`Platform=`); the installer refuses an app that needs a newer level than the phone has. Level 1 is what every TantraOS phone has:

- GLib 2, GTK 4.22, libadwaita 1.9, GtkSourceView 5, cairo, Pango
- libsoup 3, json-glib, libxml2, libgee 0.8, mpfr, mpc, zlib, nettle
- WebKitGTK 6.0 (2.52) and GStreamer 1, when the image has them (`pkg-config --exists` tells)
- `<tantraos/back.h>`, `<tantraos/clock.h>`

A library joins the platform when several apps need it; until then an app carries its own in its package's `lib/`. Removing a library or changing its major version raises the level.
