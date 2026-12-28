# TantraOS

Mobile OS scaffold: stable Linux LTS (6.18) + Buildroot userspace + Wayland shell, tuned for **2 GB RAM and 64/128 GB storage**. First target is QEMU AArch64; real devices are added through `device/template`.

## Vision
TantraOS has two jobs on the same low-cost phone:

1. **An everyday phone OS for phones with 2 GB of RAM** (the main goal). It covers calls, messages, its own apps and Android apps (through Waydroid), safe updates and privacy. Someone who never opens a terminal can use it.
2. **A pocket Linux computer.** It is an ordinary Linux system that the owner controls. For anyone who wants to build, install or run a project on a portable computer, it should be an option worth considering. Developer mode gives root, a terminal, SSH, compilers and extra software. USB devices (serial adapters, sensors, keyboards, storage) work as they do on a PC. The phone can run services, scripts and projects.

   It is like a Raspberry Pi in being an open Linux computer to build things with, but not the same. A phone already has what a Pi lacks: a screen with touch, a battery, Wi-Fi, Bluetooth, a modem, cameras and sensors, all in a case, and often lying unused in a drawer. It has no GPIO header: hardware projects connect over USB (OTG) or Bluetooth.

Design rules that follow from this:

- Phone mode is the default and stays locked down. Developer mode is an explicit switch in Settings, never on by accident, and it can be switched off again.
- Developer mode must not break updates or rollback. Extra software and tools live in `/data`, not in the read-only system slots.
- Use standard Linux interfaces wherever possible: systemd, D-Bus, Wayland, NetworkManager and ModemManager, PipeWire. Software and knowledge from desktop Linux then carry over.
- The 2 GB memory budget holds in both modes.

## Quick start
```
make docker-build   # build environment (includes qemu-system-aarch64)
tools/get-fonts.sh  # fonts for India's scripts, from Ubuntu's packages (the script says which)
make build          # fetches Buildroot, builds kernel + rootfs + disk image into out/images,
                    # then the app packages (out/apps) and the image again with them
make app APP=notes  # one app package, without rebuilding the system (apps/README.md)
make run            # boots in QEMU: 2 GB RAM, 4 cores, 64 GB disk   (make run-128 for 128 GB)
make test           # headless boot + UI checks, results in out/test-results/ (see docs/ci.md)
make spike          # D2 toolkit comparison: GTK 4, Qt 6 Quick, LVGL (out-spike/, docs/d2-toolkit-choice.md)
```
Serial console login: `root` / `tantraos`. Inside the guest run `tools/mem-budget.sh` (copy it in or add to the overlay).

## Layout
| Path | Purpose |
|---|---|
| `kernel/config/*.fragment` | Device-independent kernel config (base, mobile, lowmem) |
| `buildroot/` | BR2_EXTERNAL tree: defconfig, board files, rootfs overlay, `tantraos-services` package |
| `userspace/` | Init units, service stubs, shell config |
| `update/` | A/B updates: `tantraos-slot` (slot state shared with U-Boot), RAUC config, `tantraos-updated`, dev signing keys ([docs/updates.md](docs/updates.md)) |
| `device/template` | Starting point for a real-device port |
| `userspace/apps/` | Settings, the system app, in GTK 4 + libadwaita; `tantraos-memhog` for the memory stress test |
| `apps/` | The other apps, each a project that builds a signed app package (`.tapp`) against the SDK; installed with `tantraos-app` (`userspace/appinstall/`) |
| `sdk/` | What apps are built against: TantraOS headers and Vala bindings (`sdk/README.md`) |
| `userspace/devd/` | Developer mode: Debian with `apt` and servers, `tantraos-devd` ([docs/linux-computer.md](docs/linux-computer.md)) |
| `userspace/lmkd/` | `tantraos-lmkd`, the low memory killer (M2) |
| `buildroot/br-patches/` | Changes to Buildroot itself (GTK pinned to 4.22.5, libvpx with NEON), applied by `make fetch` |
| `buildroot/patches/` | Our changes to packages, for every device (`BR2_GLOBAL_PATCH_DIR`) |
| `userspace/d2-spike/` | The same Settings page in GTK 4, Qt 6 Quick and LVGL, for the D2 comparison (not in the product image) |
| `tools/` | `run-qemu.sh`, `mem-budget.sh`, `test-image.py`, `d2-spike/` |
| `docs/` | Architecture, memory budget, storage layout, porting, roadmap |

## Home screen
![TantraOS home screen](docs/screenshot-home.png)

`tantraos-home` (`userspace/home/`) is a small C Wayland client drawn with cairo, running fullscreen under weston's kiosk shell (one app on screen at a time). It shows a clock, app grid and dock, and draws the status bar, which the compositor keeps above every app. Apps are `.desktop` files in `/usr/share/applications` (system) and `/data/apps/share/applications` (installed), ordered by `/etc/tantraos/home-layout.conf`; a new file appears on the home screen at once. Tapping an app runs its command; apps without one show a "coming soon" toast. Swipe up from the bottom edge (or press Super+H) to go home from an app; the app keeps running. Swipe up and hold (or press Alt+Tab) for the app switcher: tap a card to switch, swipe it sideways or tap × to close the app.

The phone starts locked, and locks again after 2 minutes without input or with Super+L (the power key on a phone). Swipe up to unlock. To require a PIN (4 to 16 digits), run this on the device; until the Settings app exists this is the only way:

```
printf '1234\n' | tantraos-pin set                      # set a PIN
printf '1234\n5678\n' | tantraos-pin set                # change it: current PIN, then new
printf '5678\n' | tantraos-pin clear                     # remove it
```

Notifications use the standard `org.freedesktop.Notifications` API (`tantraos-notifyd`, `userspace/notifyd/`), so apps using libnotify or `notify-send` work. New ones show as a banner; pull down on the status bar for the list (tap to open, swipe sideways to dismiss). The lock screen shows titles only. From a shell on the device:

```
tantraos-notify -a Mail 'New message' 'Hello'             # prints the id
tantraos-notify -u critical -A default:Open 'Alarm' 'Wake up'
tantraos-notify -r 7 'Download' '90%'                     # replace notification 7
```

The same pull-down panel starts with quick settings: Wi-Fi, mobile data, Bluetooth, flight mode, rotation lock and do not disturb tiles, and a brightness slider. They are kept by `tantraos-settingsd` (`userspace/settingsd/`) on the system bus, saved on `/data`, and switch the radios through rfkill. Scripts can use them as root:

```
busctl --system get-property org.tantraos.Settings /org/tantraos/Settings org.tantraos.QuickSettings1 WiFi
busctl --system set-property org.tantraos.Settings /org/tantraos/Settings org.tantraos.QuickSettings1 FlightMode b true
``` The compositor shell is `tantraos-shell` (`userspace/tantraos-shell/`), a fork of Weston's kiosk shell.

## Apps
| Settings | Clock | Files |
|---|---|---|
| ![Settings](docs/apps/settings.png) | ![Clock](docs/apps/clock-stopwatch.png) | ![Files](docs/apps/files.png) |

Apps are written in GTK 4 with libadwaita (decision D2). Settings is part of the system (`userspace/apps/`); every other app is a package built and installed apart from it (`apps/`, decision D10), and the basic ones come with the system, installed at the first boot. Settings changes the same settings as the quick settings tiles (through `tantraos-settingsd`), sets the screen lock PIN, and shows storage, memory and phone details. Clock has the time, a stopwatch and a timer. Files browses `/data/user`. Each uses 28–37 MB of memory (PSS) and opens in about 2 s under QEMU emulation.

Testing without a window: `GUI=shot tools/run-qemu.sh 64` (VNC + control sockets), then `IN_DOCKER_WORK=1 tools/screenshot.py out/run-64g/mon.sock shot.png` and `tools/tap.py out/run-64g/qmp.sock X Y`. Drop `IN_DOCKER_WORK=1` when QEMU runs on the host instead of in the build container.

## Status
`make build` succeeds and the image boots in QEMU with 2 GB RAM: no failed units, `data` grows to fill the 64 GB disk (F2FS), zram swap (~970 MB) is active, slot A is confirmed good, and the home screen comes up at a portrait 540x1080 display.

Measured: kernel 14.0 MB, idle memory 196 MB used after boot with the home screen running; logs persist across reboots. Under memory pressure `tantraos-lmkd` ends the least recently used background apps, never the one in front ([docs/memory-budget.md](docs/memory-budget.md)). `make test` runs 130 checks. The shell and apps run as an unprivileged user (`user`), not root, and each app runs in a sandbox (bubblewrap, Landlock, seccomp) that shows it only its own data; network, files, camera and other permissions are granted by the user (asked at first start, changed in Settings > App permissions). The user's files and apps' data are encrypted (fscrypt) and stay unreadable after boot until the first unlock with the PIN. The root filesystem is verified by dm-verity: a changed byte stops the boot. U-Boot boots one of two system slots; updates install into the other from Settings > System update (RAUC, signed bundles, `make update-server` for QEMU), and an update that does not start is rolled back by itself after three tries. The kernel is hardened and locked down (signed modules only), and a firewall drops inbound connections. Memory settings scale with the device's RAM (`tantraos-memory-generator`).

Not yet verified: slot rollback in a real boot, the 128 GB variant, encryption, OTA. The shell uses weston's software renderer (pixman) in QEMU. See `docs/roadmap.md`.

## Licence
TantraOS's own code is free software under the **GNU General Public License, version 3** ([LICENSE](LICENSE)). Copyright © 2026 TantraOS contributors. Anyone may use, study, change and share it; whoever passes on a changed version must pass on its source under the same licence. It comes with no warranty: installing it on a phone is at your own risk.

What is not ours keeps its own licence:
- A file that names a licence is under that one: `userspace/tantraos-shell/` is MIT, like the Weston code it comes from, and the Linux drivers on the device branches are GPL-2.0.
- Patches are under the licence of the program they change. The interface files and icons in `apps/browser/` come from GNOME projects, and `sdk/vapi/` from libadwaita and GtkSourceView; they stay under those projects' licences.
- The programs a build downloads (Linux, GTK, WebKitGTK, Debian and so on) each have their own licence; `make legal-info` in Buildroot lists the system's.
- The phone maker's files (firmware, drivers) are not in this repository and are not free to share. Each person takes them from their own phone or its official firmware, and an image built with them is for that person's own use.
