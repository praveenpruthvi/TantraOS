# TantraOS development plan

This plan covers everything the scaffold still needs before TantraOS can run as a basic phone OS on real hardware. It is split into milestones that can be built and checked in QEMU first, then on a device.

`docs/roadmap.md` is the short summary; this file is the working plan. Update the status column as work lands.

## Where we are (baseline, December 2026)

Working and verified in QEMU (AArch64, 2 GB RAM, 64 GB disk):

- Linux 6.18 LTS with TantraOS config fragments, Buildroot 2026.08.2 userspace, glibc, systemd, built in Docker
- A/B GPT layout: erofs root slots, F2FS `data` grown to fill the disk on first boot
- zram swap (~970 MB, zstd); memory pressure (PSI) and MGLRU enabled in the kernel
- `tantraos-slot` A/B state with boot-count rollback (tested as a script, not yet through a real bootloader)
- Weston kiosk shell + `tantraos-home` home screen; tap to launch, "coming soon" toast, closing an app returns home
- Measured idle with home screen + terminal: 122 MB used of 1940 MB

## Constraints every task must respect

| Constraint | Target |
|---|---|
| RAM | Idle (shell + system services) at most 600 MB on a 2 GB device; at least 1.2 GB left for apps |
| Storage | Fits 64 GB and 128 GB; system slots stay under 1 GB each |
| Kernel | Stable LTS line (6.18 today); device ports rebase onto it, not onto vendor 4.x/5.x trees |
| Proof | Every milestone has an acceptance check that runs in QEMU (and on the device once M7 starts) |
| Measure | Any change that adds a daemon or library records its idle RSS in `docs/memory-budget.md` |

## Decisions to make first

These choices shape several milestones. Each has a recommendation; confirm or change them before starting the milestone that depends on them.

| ID | Decision | Recommendation | Why | Needed by |
|---|---|---|---|---|
| D1 | How to get past kiosk-shell limits (no home gesture, no lock layer, no app switcher) | Write `tantraos-shell`, a libweston shell module, starting from kiosk-shell's source, plus a private Wayland protocol for home/lock/notification surfaces | Keeps the compositor we already run and measured; kiosk-shell is a small, readable starting point | M1 |
| D2 | What apps are written with | **Decided (M1.9, December 2026): GTK 4.** The same Settings page was built in GTK 4, Qt 6 Quick and LVGL and measured on the 2 GB image ([d2-toolkit-choice.md](d2-toolkit-choice.md)) | GTK 4 needs about 11 MB less per app than Qt Quick and half the storage, and unlike LVGL it handles complex scripts, input methods and screen readers | M1 (apps), M3 (sandbox) |
| D3 | Network and modem stack | NetworkManager + ModemManager (both in Buildroot) instead of writing `netd`/`telephonyd` | Proven on Linux phones (postmarketOS, Mobian); handles Wi-Fi, mobile data and calls | M5 |
| D4 | OTA update system | RAUC (in Buildroot) with a custom bootloader backend that wraps `tantraos-slot` | Signed bundles, A/B install and rollback already solved; avoids writing our own updater | M6 |
| D5 | Bootloader for A/B in QEMU and on devices | U-Boot with boot-count; QEMU boots U-Boot instead of the kernel directly | Makes rollback testable through a real bootloader, and U-Boot is what most ports use | M6 |
| D6 | Mandatory access control | Start with Landlock + seccomp + namespaces (via bubblewrap) for app sandboxing; defer a full SELinux policy | SELinux policy work is large; Landlock/bubblewrap give app isolation sooner | M3 |
| D7 | First real device | **Decided (December 2026): Samsung Galaxy M02, SM-M022G/DS (MediaTek MT6739), with Samsung's own kernel** (notes and code on the `device/samsung-m02` branch). It replaces the SM-T515 tablet, whose volume buttons are unreliable. The MT6739 has no mainline support, so this device waives the mainline preference | Hardware support drives most of the remaining work; a vendor kernel gets the TantraOS userspace onto a real screen in weeks rather than months | M5, M7 |
| D8 | Android apps and Google Play | **Confirmed (December 2026):** keep the Linux base and run Android apps in Waydroid (LineageOS-based Android in an LXC container), each app in its own window. APKs install directly; Google Play works only after the user adds Google apps and registers the device with Google | Gives access to Android apps without moving TantraOS onto AOSP; Google apps cannot be shipped in the image because of Google's licensing, so the user installs them | M9 |
| D9 | How developer mode gets extra software (M10) | **Confirmed (December 2026):** a standard distribution (Debian, chosen by the user on 2026-12-27 for `apt`; it must also serve as a portable Linux server) in a container in `/data`, run with `systemd-nspawn` or podman, sharing the home folder, the network and USB devices. It is downloaded only when the user turns developer mode on | Gives thousands of ready packages without a TantraOS package system, and leaves the read-only, verified system and its updates untouched; the cost is about 0.3–1 GB of storage and no RAM while unused | M10 |
| D10 | How apps are built, shipped and installed | **Decided (December 2026, by the user):** apps are packages built apart from the system, as on any Linux or mobile system; the image build is for the OS only. The format is TantraOS's own signed archive (`.tapp`: manifest, payload, Ed25519 signature; `apps/README.md`), installed into `/data/apps` by `tantraos-app` and run from `/app` in the app's sandbox. Settings stays a system app; the basic apps come with the system as packages, installed at the first boot | Flatpak's runtimes are hundreds of MB, too much for 2 GB phones; opkg installs into the read-only, verified system. A small archive on the system's own libraries keeps packages at 20 KB to 2 MB, and the signature rule (an update needs the same developer key) matches Android's | M1 (apps), M9.5 (store) |

## Milestones at a glance

Estimates are rough, for one developer working full time with AI assistance. They will move once D1, D2 and D7 are settled.

| # | Milestone | Main outcome | Depends on | Estimate | Status |
|---|---|---|---|---|---|
| M0 | Build and test automation | Every push builds; boot + UI checks run automatically | none | 1–2 weeks | Done; CI waits for runner setup |
| M1 | Phone shell | Home gesture, app switcher, lock screen, notifications, quick settings | D1, D2 | 5–7 weeks | In progress: shell module, going home, app switcher, status bar, lock screen, notifications, quick settings done; D2 decided (GTK 4); apps: Settings, Clock, Files, Notes, Calendar, Gallery, Calculator |
| M2 | Memory management for 2 GB | `tantraos-lmkd`, per-app cgroups, memory tests | M1 (app launching) | 2–3 weeks | Kernel side done |
| M3 | Security baseline | Non-root user, dm-verity root, encrypted data, app sandbox | D6, M1 | 4–5 weeks | Done (December 2026; SELinux, M3.7, deferred) |
| M4 | Size, boot time, persistence | Small kernel, fast boot, persistent logs | none | 1–2 weeks | Done (boot-time target needs hardware) |
| M5 | System services | Real network, modem, audio, power, sensors, Bluetooth | D3, D7 | 4–6 weeks | Stubs only |
| M6 | Updates and A/B boot | U-Boot A/B, RAUC OTA, rollback through the bootloader, 128 GB check | D4, D5 | 3–4 weeks | Done (December 2026; delta updates, M6.8, later) |
| M7 | First device port | TantraOS boots to the home screen on a real phone | D7, M4, M6 | 6–10 weeks | Template only |
| M8 | Memory and storage management | App lifecycle with freezing, lmkd v2, zram/F2FS tuning, `/data` layout, quotas, flash health | M2, M3 | 4–6 weeks | Planned ([memory-storage-plan.md](memory-storage-plan.md)) |
| M9 | Android apps (Waydroid) | APKs and, optionally, Google Play run as windows on TantraOS | D8, M1.4, M2 | 4–6 weeks | Planned |
| M10 | Developer mode: a pocket Linux computer | Root, terminal, SSH, extra software and USB devices, without weakening phone mode or updates | D9, M3, M5 | 3–4 weeks | In progress: Debian with apt, servers and SSH work (December 2026) |

Suggested order: M0 and M4 first (short, and they make everything else faster to verify), then M1 → M2 → M3, with M5–M7 overlapping once a device is chosen.

```
weeks:  1   3   5   7   9   11  13  15  17  19  21  23  25
M0      ██
M4        ██
M1          ███████
M2                 ████
M3                     █████
M6                         █████
M5                         ███████
M7                             ██████████████
M8                         ██████
M9                               ██████
```

M8 and M9 were added in December 2026; their weeks are a first guess and overlap M5–M7. M10 was added in December 2026 with the second goal in the README's Vision; it is not in the chart yet.

---

## M0: Build and test automation

**Goal:** a broken build or boot is caught on the push that caused it, not weeks later.

| Task | Details | Files |
|---|---|---|
| M0.1 Headless boot test | Script that boots the image with `GUI=shot`, logs in on serial, and checks: no failed units, `/data` mounted, zram active, idle memory under budget | `tools/test-boot.py` |
| M0.2 UI smoke test | Reuse `screenshot.py` / `tap.py`: home screen renders, a tap opens Terminal, `exit` returns home; save screenshots as artifacts | `tools/test-ui.py` |
| M0.3 Install `mem-budget.sh` in the image | So tests and users can run it on the device | `buildroot/overlay/usr/bin/` |
| M0.4 CI build | GitHub Actions workflow running the Docker build. A full Buildroot build needs about 30 GB of disk and over an hour; GitHub-hosted runners are tight on both, so plan for a self-hosted runner on the build machine, with `dl/` cached between runs | `.github/workflows/build.yml` |
| M0.5 Release artifacts | CI attaches `tantraos-disk.img.zst` and `Image` to tagged builds | same workflow |

**Done when:** a push to `master` produces a pass/fail result for build, boot and UI tests, with screenshots attached.

**Status (December 2026):** M0.1–M0.3 done and passing (`make test`, 89 checks in about four and a half minutes by the end of M2; boot and UI suites share one VM, in `tools/test-image.py`). M0.4–M0.5 written (`.github/workflows/build.yml`); they run once a self-hosted runner is registered (`docs/ci.md`).

## M1: Phone shell

**Goal:** the shell behaves like a phone: you can always get home, switch apps, lock the screen and see notifications.

| Task | Details |
|---|---|
| M1.1 `tantraos-shell` module (D1) | Fork kiosk-shell into a TantraOS libweston shell module, built as its own Buildroot package and pinned to the Weston version. Layers, bottom to top: home, apps, panels (status bar, quick settings), notifications, lock screen |
| M1.2 Private shell protocol | `tantraos-shell-v1.xml`: lets `tantraos-home` register as the home surface, receive "show home" and "app list changed" events, and lets the lock screen and notification surfaces claim their layers |
| M1.3 Go home | Swipe up from the bottom edge (touch) and the Super/Home key (keyboard, QEMU) bring the home screen forward. The gesture pill becomes functional |
| M1.4 App switcher | Swipe up and hold (or Alt+Tab) shows open apps as cards with titles; tap to switch, swipe away to close. Thumbnails come later; titles and icons first |
| M1.5 Status bar as its own surface | Move the status bar out of `tantraos-home` so it shows over apps too |
| M1.6 Lock screen | Shown at boot and after screen-off; clock, date, notification count; PIN unlock. PIN hash stored under `/data/system/` with a slow KDF (argon2id or scrypt) |
| M1.7 Notifications | `tantraos-notifyd` implements the standard `org.freedesktop.Notifications` D-Bus API so existing Linux apps work; banners plus a pull-down list |
| M1.8 Quick settings | Pull down from the top: Wi-Fi, mobile data, Bluetooth, flight mode, brightness, rotation lock. Wired to real services once M5 lands; until then the toggles call the stubs |
| M1.9 App framework spike (D2) | Build the same Settings page in GTK4, Qt 6 Quick and LVGL; measure idle RSS, cold start time and binary size on the 2 GB QEMU image; record the result in `docs/` and pick one |
| M1.10 First real apps | In GTK 4 (D2): Settings (about phone, storage, memory, Wi-Fi, display, PIN), Clock, Files. Add them to `apps.conf`. First package libadwaita (not in Buildroot) for adaptive layouts, measure what it adds, and pin a stable GTK release (Buildroot 2026.08 ships 4.21.0, a development series) |
| M1.11 App registry | Move from `apps.conf` to standard `.desktop` files in `/usr/share/applications`, so installed apps appear on the home screen automatically |
| M1.12 On-screen keyboard | A touch keyboard for phones without keys: shown when an app's text field is active (Wayland text-input v3, which GTK 4 uses) and for terminals; apps shrink so the field stays visible |

**Done when:** in QEMU you can lock and unlock with a PIN, open two apps, switch between them, return home from any app, receive a test notification (`notify-send`), and use the quick settings panel. Idle memory with the shell running stays under 600 MB.

**Decisions:** D1 and D2 confirmed as recommended (December 2026).

**Status:**
- M1.1 done: `tantraos-shell` (`userspace/tantraos-shell/`), a fork of Weston 15.0.1 kiosk-shell built inside Weston's tree by a Buildroot hook; `weston.ini` uses `shell=tantraos`.
- M1.3 done: swipe up from the bottom edge (bottom 3% of the screen, at least 10% travel), the Home key and Super+H bring the home screen back; the app keeps running; short drags and taps near the edge still reach the app. Tested by `make test` with the emulated mouse. The touch path is written but untested, because the QEMU setup has no touchscreen yet: add `virtio-multitouch-pci` and touch tests with M1.4.
- M1.2 done with M1.4: `tantraos-shell-v1` (`userspace/tantraos-shell/protocol/`) reports windows to the home screen and lets it switch to or close them; only `/usr/bin/tantraos-home` may bind it. M1.5–M1.7 added the status bar, lock and overlay surfaces.
- M1.4 done: swipe up and hold (300 ms), Alt+Tab, Super+Tab and the Recent apps key open "Recent apps" in `tantraos-home`: cards with icon, name and window title, most recent first; tap to switch, × or swipe sideways to close, Clear all, an empty state. Tapping the icon of an app that is already open switches to it (`apps.conf` 7th field, the app id). Closing sends the normal close request, and the app is ended 3 s later if it ignores it. Tested by `make test` (8 new checks, 31 in total). Not done yet: window thumbnails, more than 6 cards (the rest are counted as "+N more"), and the touch path, which needs a QEMU touchscreen (`virtio-multitouch-pci`, QEMU 8.1 or later; the build container has 7.2).
- M1.5 done: the status bar is its own surface, set with `tantraos_shell_v1.set_status_bar` and shown in a panel layer above apps and the home screen. Apps are sized to the area below it (540×1038 at y = 42 in QEMU); the home screen keeps the whole screen and its wallpaper shows through the transparent bar. The bar is drawn by `tantraos-home` (one process for home, switcher and bar, which saves memory on 2 GB; quick settings in M1.8 will pull down from it). It takes no input yet. Not done: apps that ask for real fullscreen (video, games) still get the area below the bar; hiding the bar for them comes with M1.8 or the first such app. Tested by `make test` (2 new checks, 33 in total).
- M1.6 done: the shell starts locked and locks again on the power key, Super+L, the screen-lock key, a `lock` request or 120 s without input (`weston.ini` `idle-time`). While locked, an opaque curtain in the lock layer covers every app, the home screen and the status bar and takes all pointer and touch input; keyboard focus goes to the lock screen; home, switcher and edge-swipe bindings are off. The lock screen (drawn by `tantraos-home`) shows the time and date; swipe up unlocks when no PIN is set, otherwise opens a PIN pad (taps or keyboard). The PIN is checked by `tantraos-pin` (new package `tantraos-lock`): argon2id (32 MiB, 3 passes) hash in `/data/system/lock/pin` (0600, directory 0700), PIN passed on stdin only, lockout of 30 s after every 5th wrong PIN in a row, doubling up to 1 hour, which also refuses the right PIN. If the home screen crashes, Weston restarts and comes back locked. Tested by `make test` (9 new checks, 42 in total).
- M1.6 screen power (December 2026, for the first phone): the power key locks and turns the screen off, and turns it back on, still locked; the idle timeout also turns it off. The outputs are forced off (`weston_output_power_off`), so other input cannot turn them on, and touches are swallowed while the screen is off. On the phone, fbdrm then blanks the panel and the touch chip sleeps with it (M02 kernel patch 0017). Tested by `make test` (2 new checks, 132 in total).
- M1.6 limits, to close later:
  - ~~Setting a PIN is command-line only~~: Settings sets, changes and removes it since M1.10.
  - The idle lock is not covered by an automated test.
  - The lockout uses the wall clock, so changing the time can shorten it; move to a monotonic count kept across reboots, or to hardware-backed rate limiting, in M3/M7.
  - ~~Trust: `tantraos-home` runs as root~~: since M3.1 it runs as `user` and the check is made as root by the PIN service (`tantraos-pin.socket`). Since M3.3 the PIN also unlocks the user's encryption key.
- M1.7 done:
  - A session D-Bus (`dbus-daemon --session`, socket-activated at `/run/tantraos-bus/bus`) for the UI and app services. `DBUS_SESSION_BUS_ADDRESS` is set for the shell and its apps.
  - `tantraos-notifyd` (new package, `userspace/notifyd/`, sd-bus, about 2.7 MB RSS) implements `org.freedesktop.Notifications` (Notify, CloseNotification, GetCapabilities, GetServerInformation; NotificationClosed and ActionInvoked signals), so `notify-send`, libnotify and GLib apps work unchanged. It keeps at most 64 notifications (oldest dropped first), cuts app name, summary and body to 64/200/1000 characters, honours `urgency`, `resident` and the expire timeout, and logs ids, app names and actions but never the text.
  - A private interface, `org.tantraos.NotificationList1` at `/org/tantraos/Notifications` (List, Dismiss, DismissAll, Invoke; Posted and Changed signals), feeds the System UI. Invoke sends ActionInvoked only for actions the app offered.
  - `tantraos-home` draws a banner (5 s, 10 s for critical) and the pull-down list on a new overlay surface (`tantraos_shell_v1.set_overlay_surface`, panel layer, above apps and the status bar). Pull down on the status bar or tap it to open the list; tap a card to run its default action, swipe it sideways to dismiss, Clear all. The status bar shows a bell and the count. The lock screen shows the count and the newest 3 as app name and title only, never the body.
  - `tantraos-notify` sends one from scripts and tests (`-a APP -u critical -A key:Label -r ID SUMMARY BODY`).
  - Tested by `make test` (11 new checks, 53 in total).
- M1.7 limits, to close later:
  - No icons or images in notifications yet (`app_icon` and `image-data` are ignored).
  - Any process on the session bus can read or dismiss every notification through the private interface. Since M3.1 the bus belongs to `user`, but apps share that user; per-app identities come with the sandbox (M3.4).
  - After an action the app gets ActionInvoked but cannot bring itself to the front: needs an activation token (xdg-activation) in the shell.
  - No per-app mute or grouping by app yet (with Settings, M1.10). Do not disturb came with M1.8.
  - Notifications are in memory only and are lost when `tantraos-notifyd` restarts.
- M1.8 done:
  - New service `tantraos-settingsd` (`userspace/settingsd/`, system bus, `org.tantraos.Settings`, about 2.6 MB RSS). Its `org.tantraos.QuickSettings1` interface has read-write properties WiFi, Bluetooth, MobileData, FlightMode, RotationLock, DoNotDisturb and Brightness (1–100), and sends PropertiesChanged.
  - Settings are saved to `/data/system/settings/quick.conf` (0600, directory 0700). Writes go to a temporary file, then fsync and rename, one second after the last change, so dragging the slider writes once.
  - What is applied today:
    - Wi-Fi and Bluetooth soft-block or unblock their radios through `/dev/rfkill`.
    - Flight mode blocks every radio type and remembers Wi-Fi and Bluetooth, which can be turned back on while it is on, as on Android.
    - Brightness is written to `/sys/class/backlight` when a backlight exists. The value is never 0, so the screen cannot go fully dark.
    - A radio switched by something else (the rfkill tool, a hardware key) is reported as a change.
  - What is only stored until its service exists:
    - Mobile data, until ModemManager (M5.2).
    - Rotation lock, until auto-rotate (M5.5).
  - Do not disturb is applied by `tantraos-home`: no banners except critical ones, and notifications are still listed.
  - The pull-down panel now starts with quick settings: 6 tiles (tap to toggle) and a brightness slider, with notifications below. The status bar shows a plane in flight mode, hides the Wi-Fi icon when Wi-Fi is off, and shows a do-not-disturb sign.
  - Access is set by a D-Bus policy (`org.tantraos.Settings.conf`): only root may call the service. Other users are refused, which is tested.
  - The QEMU kernel gains `mac80211_hwsim` (two virtual Wi-Fi radios) and `hci_vhci` (a Bluetooth controller while `/dev/vhci` is open), so the tests check real rfkill state. M5.1 can use the same radios.
  - Tested by `make test` (12 new checks, 65 in total).
- M1.8 limits, to close later:
  - ~~The tiles only switch radios.~~ Since M5.1 (December 2026) a long press on a tile opens its settings: Wi-Fi opens the Wi-Fi networks page, the others the main Settings page. Pairing still needs BlueZ (M5.6).
  - QEMU has no backlight, so brightness is stored but has no visible effect there.
  - Mobile data and rotation lock do nothing yet (M5.2, M5.5).
  - ~~The policy allows root only~~: since M3.1 root and `user` (the shell, the home screen, Settings) may call it.
  - Apps that want real fullscreen still get the area below the status bar (from M1.5).
- M1.9 done: D2 is decided, GTK 4. The record is [d2-toolkit-choice.md](d2-toolkit-choice.md).
  - The same Settings page was written in GTK 4.21, Qt 6.11 Quick and LVGL 9.6 (`userspace/d2-spike/`).
  - `make spike` builds them into a copy of the product build tree (`out-spike/`). Packages whose dependencies change with the toolkits are rebuilt first, so the image matches a clean build.
  - `tools/d2-spike/measure.py` measures each one in QEMU with 2 GB RAM, three cold and three warm starts. tantraos-shell's window log line now includes the client pid and time since boot for this.
  - Results, as medians under emulation, all rendering in software:

    | | GTK 4 | Qt 6 Quick | LVGL 9 |
    |---|---|---|---|
    | Cold start | 1.86 s | 2.62 s | 0.31 s |
    | PSS | 37 MB | 48 MB | 5.5 MB |
    | Private memory | 33 MB | 45 MB | 3.7 MB |
    | Install size added | 45 MB | 99 MB | 0.7 MB |
    | Build time added | 9 min | 29 min | 4 min |

  - LVGL was not chosen, although it is the lightest: it has no complex-script shaping (Indic), no input method support and no accessibility, and it wakes 30 times a second when idle.
  - Qt was not chosen: it costs more memory, storage and build time, and LGPL 3's installation-information clause sits badly with verified boot (M3).
  - Spike limits: scrolling was not compared (no touchscreen in QEMU, and software rendering under emulation), and GPU rendering is untested. Both are repeated on the first device (M7).
- M1.10 done: the first real apps, in GTK 4 + libadwaita (`userspace/apps/`, package `tantraos-apps`). Screenshots in `docs/apps/`.
  - GTK is pinned to the stable 4.22.5 release (Buildroot ships the 4.21.0 development snapshot). Changes to Buildroot itself live in `buildroot/br-patches/` and are applied once each by `make fetch`.
  - libadwaita 1.9.4 is packaged (`buildroot/package/libadwaita/`); 1.10 needs a newer GLib than Buildroot has. Two patches: AppStream becomes optional (Buildroot has no AppStream; only the About dialog's `*_from_appdata` uses it), and release tarballs use their shipped `gtk.css` instead of asking for sassc.
  - `tools/br-reconfigure.sh` (from the M1.9 spike) now runs on every `make defconfig`: packages already built whose dependencies change with the new configuration are cleaned, so an incremental build matches a clean one. Adding GTK rebuilt cairo, systemd, util-linux and weston.
  - **Settings** (`org.tantraos.apps.Settings`): Wi-Fi, Bluetooth, mobile data, flight mode, brightness, rotation lock and do not disturb, read from and written to `tantraos-settingsd`, following changes made elsewhere (the quick settings shade, scripts). Screen lock PIN: set, change, remove through `tantraos-pin` (PINs on its stdin). Storage (`/data` used and free), memory (live, with zram) and About phone (OS name and build, kernel, A/B slot, toolkit versions).
  - **Clock** (`org.tantraos.apps.Clock`): the time and date, a stopwatch with laps, a countdown timer that ends with an urgent notification (shown in do not disturb). It counts on `CLOCK_BOOTTIME` and redraws only while something runs.
  - **Files** (`org.tantraos.apps.Files`): browses `/data/user` (first boot makes Documents, Downloads, Music, Pictures and Videos), follows changes on disk, opens text files and pictures, makes folders, renames, deletes.
  - Image: `/etc/os-release` names TantraOS with the git build id; `/etc/gtk-4.0/settings.ini` drops window buttons; the shell sets `GSK_RENDERER=cairo` for QEMU, as it sets pixman for weston.
  - Measured in `make test` (QEMU, 2 GB, software rendering): 1.7–2.1 s from tap to window; PSS Settings 36.6 MB, Clock 30.3 MB, Files 27.8 MB. That is no more than the plain GTK 4 page of the spike (37 MB), so libadwaita costs nothing measurable in memory; it adds 1.8 MB to the image. The root image is 69 MB (erofs); idle memory after boot is unchanged at 182 MB, since no app runs at boot.
  - Tested by `make test` (8 new checks, 73 in total): each app opens at 540×1038 below the status bar, apps stay within 60 MB PSS, a Settings switch changes `tantraos-settingsd` and a change made over D-Bus shows in Settings, Clock idles (9 CPU ticks in 10 s) and its stopwatch runs, Files makes a folder through its dialog.
- M1.10 limits, to close later:
  - Apps draw at 1 px per px; the home screen draws at 1.5 px per dp on the same screen, so app text is smaller. Fractional scaling (`wp_fractional_scale_v1`) in the shell, or a device with an integer scale, fixes it. Since December 2026 the home screen follows the output's integer scale (`wl_surface.preferred_buffer_scale`), so on a screen with `scale=2` in `weston.ini` (the M02's 720 px, 360 dp) the home screen and apps match; QEMU's 540 px screen still has the mismatch.
  - No accessibility bus (at-spi2-core) in the image yet; GTK logs a warning at start. Add it with the screen reader work.
  - ~~Wi-Fi and Bluetooth are on/off only~~: since M5.1 (December 2026) Settings lists and joins Wi-Fi networks. Bluetooth pairing comes with BlueZ (M5.6).
  - No time zone or world clocks: tzdata is not in the image. No alarms: waking a suspended phone needs a service with an RTC wake-up timer (M2). The timer does not run while the phone sleeps unless something else keeps it awake.
  - Files has no copy, move, share or trash (deleting is permanent), and opens only text and pictures.
  - The PIN dialogs and the Settings subpages are not covered by UI tests yet (the PIN tool itself is).
  - Apps were listed in `apps.conf` (replaced by `.desktop` files in M1.11).
- M1.11 done: the home screen lists apps from `.desktop` files (freedesktop Desktop Entry Specification) instead of `apps.conf`.
  - Directories: `/usr/share/applications` for system apps and `/data/apps/share/applications` for apps installed on the phone; a file id in `/data` overrides the system one, and `Hidden=true` there removes it. Both are watched with inotify, so an app appears or disappears as soon as its file does, without restarting the home screen.
  - Standard keys honoured: `Type`, `Name`, `Exec` (field codes dropped), `TryExec`, `NoDisplay`, `Hidden`, `Terminal` (such apps are not shown yet), `OnlyShowIn`/`NotShowIn` (the desktop name is `TantraOS`, also set as `XDG_CURRENT_DESKTOP`) and `StartupWMClass`; the window's app id is `StartupWMClass` or the file id. Optional TantraOS keys give the icon: `X-TantraOS-Colors`, `X-TantraOS-Glyph`, `X-TantraOS-Place`. `X-TantraOS-Keyboard=no` (December 2026) keeps the on-screen keyboard down for an app with its own keys, such as Calculator.
  - `/etc/tantraos/home-layout.conf` keeps the order and the "coming soon" placeholders; apps it does not list go into the grid, in name order, before the first placeholder. The grid shows 16 apps and the dock 5; more need home screen pages.
  - Settings, Clock, Files (package `tantraos-apps`) and Terminal (package `tantraos-home`) ship `.desktop` files.
  - Tested by `make test` (6 new checks, 79 in total): the system apps are `.desktop` files and the old file is gone, the layout matches, an app installed into `/data` appears without a restart and launches, `Hidden=true` hides a system app, and removing the files restores the home screen.
  - Limits: `Icon=` is not drawn yet (glyph or first letter instead; icons come with M9.5), localized names (`Name[xx]`) are ignored, subdirectories of `applications/` are not scanned, and there was no install tool yet (since December 2026: app packages, D10, `apps/README.md`).
- Power menu (December 2026, M5.4): holding the power key for 600 ms opens a power menu with Power off and Restart, over apps, home or the lock screen; a short press still turns the screen off and locks, and also closes the menu. `tantraos-powerd` gained `PowerOff()` and `Reboot()` on `org.tantraos.Power1`, which only root and `/usr/bin/tantraos-home` may call (checked from the caller's process). Tested by `make test` (7 new checks, 153 in total): the menu opens and closes, Restart and Power off reach powerd (with marker commands), over the lock screen too, and the phone's user from a shell is refused.
- Volume keys (December 2026, part of M5.3): one volume for all sound, 0 to 100 in 15 steps (`Volume` of `org.tantraos.QuickSettings1`, kept in `quick.conf`; 100 at first). The keys work in apps, on the lock screen and with the screen off; a card under the status bar shows the level. `/etc/asound.conf` puts ALSA's `softvol` before the card, and `tantraos-settingsd` sets its control, so apps need no change and there is no sound server to keep in memory. At 100 % samples pass unchanged.
- M1.12 done (December 2026, for the Galaxy M02, which has only power and volume keys): an on-screen keyboard.
  - `tantraos-shell` serves `zwp_text_input_manager_v3` (Weston only has text-input v1, which GTK 4 does not use) and tells the home screen when the focused app enables or disables text input, with the field's purpose. Typed text is committed through text-input (any character); Backspace, Enter, arrows and Ctrl/Alt combinations are typed as key presses, which also makes apps without text input, such as the terminal, usable.
  - The keyboard is drawn by `tantraos-home` (no extra process, about 1 MB of buffers while shown) on a new `set_keyboard_surface` surface at the bottom of the screen; apps are resized to end above it.
  - Layouts: letters (Shift, caps lock), two pages of symbols (with ₹), a number pad for number, phone and PIN fields; a terminal key row (Esc, Tab, Ctrl, Alt, arrows) for apps whose `.desktop` file lists `TerminalEmulator`; a hide key. Details in `userspace/tantraos-shell/README.md`.
  - Tested by `make test` (8 new checks, 146 in total): a GTK text field (Files, New folder) brings the keyboard up, typing on it creates the folder, it hides when the field goes; in the terminal, typed keys run a command, Ctrl then C stops it, the hide key folds it to the terminal row, and it is hidden on the home screen.
  - Not done: word suggestions, long press for accents, rotation. ~~Indian languages~~: done, see "Indian languages" below.
- More apps (December 2026): four of the home screen's "coming soon" placeholders are real apps.
  - **Notes** (`org.tantraos.apps.Notes`, `userspace/apps/notes.c`): plain-text notes, one file each in the app's own data, the first line as the title, newest first. It saves a moment after typing stops, on leaving the note and on quitting; an emptied note is removed.
  - **Calendar** (`org.tantraos.apps.Calendar`): a month view (GtkCalendar with finger-sized days), the chosen day's events below it, all-day or at a time, kept in `events.ini` in its own data. No reminders: they need wake-up alarms (M5.4).
  - **Gallery** (`org.tantraos.apps.Gallery`): `/data/user/Pictures` and its folders, newest first, in a grid that makes cells only for what is on screen; thumbnails are decoded in worker threads and cached as PNG in its own data. The viewer decodes at most twice the screen size (never larger than the picture) and steps with a swipe or the arrow keys; delete. Needs the "Your files" permission, which system apps have.
  - **Calculator**: GNOME Calculator 48.1, packaged in `buildroot/package/gnome-calculator/`. 49 and later need blueprint-compiler, which needs GObject Introspection data the image does not build; for the same reason the Vala bindings of libadwaita and GtkSourceView come from Ubuntu's dev packages of the same versions (in `vapi/`, unchanged), and one patch avoids a libsoup call Vala 0.56's bindings lack. No help pages, search provider or AppStream file. It runs without the network permission, so currency rates do not update.
  - Home screen: `X-TantraOS-Keyboard=no` keeps the on-screen keyboard down for Calculator, which has its own keypad. Fixed: an app listed in `home-layout.conf` after the first placeholder was shown twice.
  - Files and Gallery tell pictures by file name: the image has no MIME database (shared-mime-info), so Files could not open pictures before.
  - Measured in `make test` (QEMU, 2 GB): 2.0–2.8 s from tap to window; PSS Notes 25.3 MB, Calendar 23.2 MB, Gallery 23.1 MB (five pictures), Calculator 35.3 MB. Calculator and its libraries (GtkSourceView, libsoup, libgee, mpfr, mpc, sqlite) add about 8 MB to the image.
  - Tested by `make test` (8 new checks, 170 in total): each app opens full screen; a note typed on the keyboard is saved and listed; an event is added on today; Gallery shows the newest picture first, opens it and steps to the next; Calculator works out 7 × 6 with no pop-up keyboard.
  - Still "coming soon": Music (needs audio, M5.3), Weather and Maps (network), Store (app installs), and in the dock Phone and Messages (modem, M5.2), Browser (WebKitGTK, next) and Camera (no camera driver on the M02 yet).
  - December 2026: Weather (Open-Meteo, libsoup and json-glib), Music (GStreamer and ALSA) and Browser (WebKitGTK 2.52, GTK 4 port; the web process held to 384 MB) replace their placeholders. Each is built only when its libraries are in the image, and a layout line can give the placeholder to show when it is not: the M02 gets Weather and Browser, and keeps Music's placeholder until its audio works.
- Navigation (December 2026): Back, Home and Recent apps, as a button bar or as gestures (Settings, Display and notifications, "Gesture navigation"; settingsd `GestureNavigation`, off by default).
  - Buttons: the home screen draws a 48 dp bar on a new `set_nav_bar` shell surface; apps and the on-screen keyboard end above it. Gestures: the bar is hidden; a swipe in from either side edge is Back. Swiping up from the bottom (home, or hold for recent apps) works in both modes.
  - Back: the shell sends a `back` event to the home screen, which first closes its own layers (power menu, shade, full keyboard, permission prompt, app switcher) and otherwise asks the shell (`send_back`) to type XF86Back to the focused app. Apps (`userspace/apps/tantraos-back.h`) close an open dialog, pop a page, go back in the Browser's history, or minimize, which the shell turns into going home. libadwaita dialogs do not pass keys to their window's controllers, so each dialog gets its own.
  - Browser: asks sites for their phone pages (a mobile Safari user agent with Android and TantraOS in it).
  - Tested by the UI suite (11 new checks, 158 in total): the bar is shown, Back pops a page, Back on the first page goes home with the app kept, Recents then Back returns to it, Home, Back hides the keyboard then closes a dialog, gesture mode hides the bar, both edge swipes go back, the bar returns; the Browser sends the phone user agent and Back walks its history, then goes home.
  - Not done: a back gesture animation, and apps that ignore XF86Back (such as the terminal) are left only with Home or the swipe up.
- App packages (December 2026, D10): apps are built and installed apart from the system.
  - The system image keeps the OS and Settings; Clock, Files, Notes, Calendar, Gallery, Calculator, Weather, Music and Browser moved to `apps/`, one project each, built by `make apps` against the SDK a system build leaves in its output (`sdk/README.md`; the `tantraos-sdk` package adds `<tantraos/back.h>`, Vala bindings, meson, ninja and valac). A C app builds in seconds into a 20-30 KB package; Calculator (meson and Vala, from GNOME's tarball) into 1.5 MB. Changing an app no longer rebuilds the image.
  - Format (`.tapp`, `tools/tapp.py`): a tar of manifest, payload.tar.gz and an Ed25519 signature by the developer key the manifest names. Any key may sign a new app; an update needs the same key and no lower version; system app ids cannot be taken.
  - `tantraos-app` (`userspace/appinstall/`, C, with nettle and zlib, which the image already had): install, update, remove (with the app's data unless `--keep-data`), list, info. It unpacks the payload itself: only files, folders and links that stay inside the app, never through a link, owned by root, no set-id bits.
  - Apps live in `/data/apps/<id>`, records in `/data/apps/db`; the sandbox binds the app read-only at `/app` with its `bin/`, `share/` and `lib/` on the search paths.
  - Preinstalled: the image carries the packages in `/usr/share/tantraos/preinstall`, copied from the app build at each image build (not compiled there); `tantraos-app-preinstall.service` installs them at the first boot and newer copies after a system update, but not one the user removed. They keep their permissions until revoked, as system apps do.
  - `make build` = system, apps, image repack; `make image` repacks only. The build container's default cap is now 12 GB, 8 CPUs, 4 jobs (18 GB and 5 jobs only for compiling WebKitGTK).
  - Tested: `make test-appinstall` (29 checks on the PC, as a fake root: install, update, downgrade, another developer's key, system ids, wrong CPU or platform, a changed payload, seven hostile payloads, remove, preinstall rules), and the UI suite's package checks (preinstalled at first boot, install, run from /app, update, refusals, remove, a removed preinstalled app stays removed).
  - Not done: installing from the phone itself (a store or a file manager action, with a confirmation, M9.5), app removal in Settings, delta updates, and per-app storage use.
- Browser (December 28, 2026): GNOME Web 50.6 replaces our own small one (an existing browser instead of one from scratch). Details in `apps/README.md`.
  - Sign-ins last, also after the app was killed; "Sign in with" windows, downloads, tabs, history and incognito work.
  - Audio and video: WebKitGTK is built with GStreamer, and ffmpeg cut down to decoding what web pages use. Decoding runs on the CPU, so about 360p to 480p is realistic on the M02. No DRM and no WebRTC.
  - `make test` has a `web` part (24 checks) with a test site on the PC.
- Time zone (December 2026): the clock always came from the internet (systemd-timesyncd), but the phone stayed on UTC. `tantraos-settingsd` now owns the zone (`org.tantraos.Time1`, `userspace/settingsd/time.c`): `/etc/localtime` on the read-only system leads to a link in `/run/tantraos-time`, which app sandboxes and Debian (at its start) see too.
  - Automatic (the default): when the phone gets online, `tantraos-timezone.service` (no privileges, no access to `/data`) asks the web services in `/etc/tantraos/timezone.conf` which zone the connection is in, at most once an hour. They see the public IP address, nothing else. Not while a VPN is on, whose server may be in another country.
  - Settings > Date and time: the switch, and a searchable list to pick a zone, which turns the lookup off. The home screen follows at once; an app that is already open shows the new zone when it is opened again (GLib reads it once).
  - Later: the mobile network's own time zone (NITZ), once the modem works (M5.2).
- 12-hour or 24-hour clock (December 2026): a switch in Settings > Date and time (`Clock24` of `org.tantraos.Time1`; 24-hour at first). The choice is in `/run/tantraos-time/clock`, which app sandboxes see; apps read it with `<tantraos/clock.h>`. The status bar, the big clocks, notifications, Clock, Notes, Weather and the Browser follow it.
- Indian languages (December 2026): reading and typing, for the scripts of all of India's official languages. Menus stay in English.
  - Fonts: the `tantraos-fonts` package (Noto Sans for 13 scripts, Noto Nastaliq for Urdu web pages, colour emoji, Droid Sans Fallback for Chinese, Japanese and Korean; 20 MB, free licences). `tools/get-fonts.sh` takes them from Ubuntu's packages and checks their sums.
  - The home screen draws text with cairo's simple calls, which cannot shape these scripts; strings that need it now go through Pango (names of apps and songs, notifications, keyboard keys).
  - Keyboard: 12 layouts, chosen in Settings > Keyboard (`Keyboards` of `org.tantraos.QuickSettings1`). A globe key then goes from English to each of them; the space bar names the one in use. `tools/make-keyboards.py` makes `userspace/home/keyboards.h`: InScript, the Indian standard, fitted to a phone's width, for Devanagari, Bengali and Assamese, Telugu, Tamil, Gujarati, Kannada, Odia, Malayalam and Punjabi; a phonetic layout for Urdu; the alphabet's order for Santali and Manipuri. It fails if a letter of a script cannot be typed. The terminal keeps the English keyboard.
  - Not done: Kashmiri's and Sindhi's own letters, word suggestions, typing by sound in Latin letters, translated menus.
- Faster drawing without a GPU (December 2026): Mesa's llvmpipe (NEON code made by LLVM) replaces softpipe for the web engine, and GStreamer converts video colours with ORC. Measured on the Galaxy M02 before the change: softpipe took one full core of four for a 360p video and the ad-block list's compiler another for a minute, so YouTube's 480p stuttered.
  - libvpx is built with its NEON code on ARM (`buildroot/br-patches/0002`); Buildroot's package always leaves it out.
  - WebKit draws only the part of a page that changed (Browser patch 0009): a small loading spinner had kept more than three cores busy.
  - Still not smooth: YouTube's 480p on the Galaxy M02. The page's own count (`requestVideoFrameCallback`: 15 of 30 frames a second, 18 with two llvmpipe threads instead of four) is not what reaches the screen. With hardware decoding (2026-12-29) the page counts about 20, or 23 with two threads, but the Browser's window changes only 7.4 times a second, or 6.2 with two threads, so four threads stay. Every change redraws the whole window: about 80 ms in the Browser and 46 ms in Weston and the display driver. Hiding the player's buttons or its effects changes nothing.
- Blank pages in the Browser (December 2026), two causes:
  - The web process crashed on some pages (Gmail's sign-in) on 32-bit ARM: GCC 15.3 moved a memory read in JavaScriptCore before the check that guards it. `buildroot/patches/webkitgtk/0001` keeps the check first.
  - New tabs were blank on the phone, whose display reports a size of 0 mm: WebKitGTK computed an infinite zoom from it. `gtk-xft-dpi` is now set in `userspace/apps/gtk-settings.ini`.
  - The web tests check both.
- DNSSEC is off in systemd-resolved (December 2026), as on Debian and Fedora: behind routers that drop the signatures, names of signed domains did not resolve in the emulator image.
- Device experiment started (M7 preview): Samsung Galaxy Tab A 10.1 (2019) LTE, SM-T515 "gta3xl" (Exynos 7904, 2 GB RAM, 32 GB eMMC), a spare tablet. Plan, status and code on the `device/samsung-gta3xl` branch. Replaced by the Galaxy M02 in December 2026 (D7).
  - Kernel: mainline 6.18 (decided December 2026, not Samsung's 4.4). Mainline has the SoC's CPUs, clocks, pin control, eMMC, UART, I2C and keys; display, USB, touch, PMIC, GPU, Wi-Fi and modem are missing, so the first boots use the bootloader's framebuffer.
  - Done without touching the tablet: `tools/samsung-fw.py` / `make fw-inspect` read stock firmware (boot header, device tree layout, memory map, framebuffer, panel, button pins); `tools/bootimg.py` reads and writes Android boot images (v0-2) and makes a verification-disabled vbmeta; a draft device tree from the mainline Galaxy A8 board, which compiles; the kernel fragment; a storage mapping onto Samsung's partitions for 32 GB.
  - Stock firmware T515XXU8CWD2 read (December 2026): the device tree has its real memory map, framebuffer (0xec000000, HX8279D 1200x1920), firmware-reserved regions and key pins.
  - First-boot test image built (`make gta3xl-test`, 14 MB): an S-Boot wrapper of our own (hands the kernel our device tree, so the `dt`/`dtbo` partitions and Android stay untouched; switches the display controller to continuous refresh), the mainline kernel, and a test init that reports memory, partitions and keys on screen and reboots to Android on Power. `make gta3xl-test-qemu` checks the wrapper, init, misc handling and power-key reboot in QEMU: 12/12.
  - Waiting on the user: the bootloader unlock (the volume keys have a temporary fix), then flashing the test image to recovery. Unlocking and every flash are done only with the user's go-ahead.
- Next: M1 is complete; M2 (memory management for 2 GB) is next. The SM-T515 port continues in parallel as the user approves device steps.

## M2: Memory management for 2 GB

**Goal:** when memory runs short, background apps are killed in a sensible order before the phone stalls or the kernel's OOM killer picks something important.

| Task | Details |
|---|---|
| M2.1 Per-app cgroups | Launch every app through `systemd-run --user --scope` (or the shell's launcher) into its own cgroup under `apps.slice`, so each app's memory can be measured and limited |
| M2.2 App state reporting | The shell publishes each app's state (foreground, visible, background, cached) over D-Bus and writes it to the app's cgroup (`memory.low` for foreground, none for cached) |
| M2.3 `tantraos-lmkd` | Small C daemon: registers PSI triggers on `/proc/pressure/memory` (e.g. some 70 ms/1 s and full 100 ms/1 s), and on pressure kills the least recently used cached app, then background apps; never the foreground app, shell or system services. Logs every kill |
| M2.4 System protection | `MemoryMin`/`MemoryLow` for the shell and core services; `OOMScoreAdjust=-900` for the shell; apps get a positive `oom_score_adj` |
| M2.5 zram tuning | Measure compression ratio and CPU cost on real workloads; decide on zram writeback to a small file on `/data` for idle pages |
| M2.6 Memory stress test | Add a test app that allocates and touches N MB; script opens several copies and checks that the foreground app stays responsive, lmkd kills the oldest first, and the kernel OOM killer never fires |

**Done when:** the stress test passes in QEMU at 2 GB, and `docs/memory-budget.md` has measured numbers replacing the targets.

**Status (December 2026): M2 done.** Numbers and details in [memory-budget.md](memory-budget.md).
- M2.1: `tantraos-home` starts each app in its own systemd scope, `apps.slice/app-<app id>-<pid>.scope` (`StartTransientUnit`; the new process waits until it is in the scope before it runs the app). Not `systemd-run --user`: there is no user manager, and the home screen already has the system bus.
- M2.2: states foreground (in front, or just started until its window opens), background (2 most recent others) and cached, from the shell's window and focus events; applied as `oom_score_adj` 100/600/900 and `memory.low` 128 MB for the foreground app; published as `org.tantraos.Apps1` (`List`, `Launch`, `Changed`) on the system bus. Fixed on the way: the compositor did not report focus for a window activated before it was mapped (`tantraos-shell-protocol.c`).
- M2.3: `tantraos-lmkd` (`userspace/lmkd/`): PSI triggers, a cached app list refreshed on `Changed`, `cgroup.kill`, waits for a killed app's memory to be freed before the next decision, logs every kill.
- M2.4: `system.slice` `MemoryLow=160M`; shell `MemoryMin=48M`, `MemoryLow=96M`, `OOMScoreAdjust=-900`; services −500; lmkd −1000 (drop-ins in `buildroot/overlay/usr/lib/systemd/system/`).
- M2.5: app memory compresses 18–20:1 in zram (51 of 75 MB were same-filled pages; the rest 5.7:1). Decision: no zram writeback for now (little RAM to win, flash wear); revisit on hardware with Android apps. CPU cost needs a real device.
- M2.6: `tantraos-memhog` (GTK, incompressible fill) and a stress test in `make test`: six 400 MB apps on 2 GB; the 2–3 oldest are ended in order, the foreground app answers in about 50 ms, no kernel OOM kill. 9 new checks, 88 in total.
- Memory profile: the settings above scale with the RAM (classes 1, 2, 3, 4, 6 and 8+ GB): `tantraos-memory-generator`, a systemd generator, writes them at boot; devices can override them in `/etc/tantraos/memory.conf`. Table in [memory-budget.md](memory-budget.md); checked by `make test` at 2 GB and with `--ram 4096`.
- Limits: only apps started by the home screen are managed (a program started from Terminal stays in Terminal's scope); one window per app; the thresholds are tuned in QEMU only and need checking on the SM-T515.

## M3: Security baseline

**Goal:** no root login, a root filesystem that cannot be silently modified, encrypted user data, and apps that cannot read each other's files.

| Task | Details |
|---|---|
| M3.1 Non-root user | Shell and apps run as `user` (uid 1000). Device access through seatd/logind; remove the fixed root password and disable root login on the console in release builds (keep a `dev` build flag that allows it) |
| M3.2 dm-verity root | `post-image.sh` runs `veritysetup format` on each `rootfs.erofs`, appends the hash tree, and puts the root hash in the kernel command line via `dm-mod.create=` (no initramfs needed). Later (M6/M7), sign the root hash and verify it in the bootloader |
| M3.3 Encrypted data | fscrypt on F2FS (per-directory, like Android's file-based encryption). The `user` directory key is unlocked from the lock-screen PIN on first unlock; system directories use a device key. In QEMU the device key is a dev key; on devices it must come from hardware (M7) |
| M3.4 App sandbox (D6) | Launch apps through bubblewrap: private `/tmp`, their own data directory under `/data/apps/<id>`, read-only system, no access to other apps' data; Landlock and seccomp as defaults |
| M3.5 Permissions | Simple model to start: camera, microphone, location, contacts, network, each granted per app and enforced by which device nodes and D-Bus services the sandbox exposes |
| M3.6 Hardening | Kernel hardening options (stack protector, `init_on_free`, lockdown), no compilers/debug tools in release images, firewall default deny inbound |
| M3.7 SELinux (later) | Only after M3.1–M3.5: evaluate a minimal refpolicy-based policy; until then disable SELinux in the kernel fragment to avoid a half-configured state |

**Done when:** the console has no root login in a release build, modifying a byte of the root partition makes boot fail, `/data/user` is unreadable before the first unlock, and one app cannot read another app's files.

Progress:
- M3.2 (December 2026): `post-image.sh` formats `rootfs-verity.img` (the erofs image, then its sha256 hash tree, no verity superblock; about 0.8% larger) and writes the root hash, salt and dm table to `rootfs.verity` and `cmdline.txt` (in both boot partitions). The kernel (`CONFIG_DM_INIT`) builds `/dev/dm-0` "vroot" from `dm-mod.create=` before mounting root, so no initramfs is needed; the bootloader fills in the slot's partition. Any block that does not match its hash panics the kernel (`panic_on_corruption`), so a modified root never boots. `make test` checks that root is dm-0 over the slot's partition, and boots a copy of the disk with one byte of `rootfs_a` changed: the kernel reports `data block 0 is corrupt` and no login appears. 2 new checks, 91 in total.
- M3.6 (December 2026): `kernel/config/hardening.fragment` turns on KASLR, hardened usercopy, FORTIFY, freelist hardening and randomisation, list hardening, shadow call stacks, memory zeroing on allocation and on free, panic on oops, Yama, `dmesg_restrict` and no unprivileged BPF. Lockdown runs in integrity mode: no `/dev/mem`, `/dev/port` or `/proc/kcore`, and modules must be signed. The key is made per build and stays in the build directory. Modules are no longer zstd-compressed: the image's kmod could not read them, so loading them never worked. `60-tantraos-hardening.conf` sets `kptr_restrict=2`, ptrace limits, the strict `protected_*` file rules and no ICMP redirects. `tantraos-firewall.service` loads `/etc/nftables.conf` before the network starts: inbound traffic is dropped unless it answers a connection the phone opened (plus ICMP errors, IPv6 neighbour discovery and DHCP). The kernel grows from 12.4 to 14.0 MB (netfilter, signing, hardening); idle memory is unchanged (188 MB). `make test` checks lockdown, the settings above, that a module with its signature removed is refused while the signed one loads, the firewall policy, and that there are no compilers or debuggers in the image. 5 new checks, 96 in total.
- M3.7: SELinux was already off in `base.fragment`, with Landlock, lockdown, Yama and BPF as the active LSMs; the policy evaluation stays for later.
- M3.1 (December 2026):
  - `buildroot/users.table` adds `user` (uid 1000, no password, home `/data/user`, groups seat, video, render, input and audio).
  - The shell (weston and tantraos-home), the session bus and tantraos-notifyd run as that user. seatd opens the screen and input devices for it.
  - Two root-only operations moved into services that check their caller:
    - `tantraos-appd` (system bus, `org.tantraos.AppScopes1`) creates an app's scope in `apps.slice` only for a child process of the caller with the caller's uid. It sets the foreground app's MemoryLow (the value comes from the memory profile) only on scopes it made for that caller.
    - The PIN hash in `/data/system/lock` stays root's. `tantraos-pin`, run by anyone but root, passes the command through `/run/tantraos-pin.sock` to a root instance that systemd starts for each connection, so the lockout cannot be skipped and the hash cannot be read for offline guessing.
  - tmpfiles hand `/data/user` (mode 0700) to the user; `/data/system` stays root's.
  - Release builds (`BR2_TANTRAOS_RELEASE=y`) lock root and start no console login. This runs as a post-fakeroot script, after Buildroot has set the root password; developer builds keep the root console for `make test`.
  - `make test` checks:
    - the uids of the shell, home, notifyd and apps, and who owns the bus and the runtime directory;
    - `/data/user` and `/data/system` access;
    - that the user cannot read the PIN hash but the PIN service answers;
    - that appd refuses a process that is not the caller's child;
    - the release lockdown, on a copy of the image's `/etc/shadow`.
  - 7 new checks, 102 in total. Idle memory is unchanged (184 MB).
- M3.1 limits: every app runs as the same `user` as the shell, so apps can still reach each other's files, the session bus and the shell's Wayland socket. Per-app isolation is M3.4. The home screen still publishes the app states lmkd trusts; an app could claim the bus name first if the home screen is not running.
- M3.4 (December 2026):
  - The home screen starts every app through `tantraos-app-run`, which uses bubblewrap without setuid (user namespaces), then `tantraos-confine`, then the app.
  - What an app sees:
    - `/usr`, `/etc` and `/sys` read-only;
    - its own `/data/apps/<app id>` (since M3.3 `/data/appdata/<app id>`; also `$HOME`, mode 0700, made on first start);
    - private `/tmp` and `/run`; `/var/tmp` is the app's own `.tmp` folder on storage (since December 28, for large temporary files such as buffered video);
    - only the Wayland socket and the session bus from the session;
    - a minimal `/dev` plus `/dev/dri`.
    It has its own PID, IPC and UTS namespaces, so it can see only its own processes.
  - `tantraos-confine` sets no_new_privs and Landlock: everything is readable, but writes are allowed only to the app's directory, `/tmp`, its runtime directory, `/dev` and granted paths. Landlock scopes also block signals and abstract sockets outside the sandbox.
  - A hand-written seccomp filter (no libseccomp) returns EPERM for modules, mounts, kexec, BPF, perf, keyrings, ptrace, clock setting, io_uring, userfaultfd and new namespaces. `clone3` gets ENOSYS so that the C library falls back to `clone`, whose namespace flags the filter checks.
  - Desktop keys, honoured only for system apps in `/usr/share/applications`; an app installed on `/data` always gets the plain sandbox:
    - `X-TantraOS-Access`: `user-files` (`/data/user`, for Files), `system-bus` and `pin` (for Settings).
    - `X-TantraOS-Sandbox=none`: Terminal, a developer tool.
  - Settings now measures storage through its home directory and `/usr`, because `/data` and `/` inside the sandbox are bwrap's tmpfs.
  - Apps still open in 2.2–2.8 s under QEMU; the extra cost is one small bwrap process per app.
  - `make test` checks:
    - a probe run in a real sandbox: it sees only its own data, cannot see other apps' data or `/data/system`, cannot write `/etc`, and is blocked by Landlock under `/var` (writable by mount, not by rule);
    - that it cannot signal its sandbox's init, sees only its own processes, and has Seccomp 2 and NoNewPrivs 1;
    - that `user-files` opens `/data/user`;
    - that launched apps have their own mount namespace, the filter and their data directory.
  - 3 new checks, 105 in total. The registry test's app now leaves its marker in its own data directory rather than `/tmp`. The lock test waits for the lock screen to draw, after one failed run caught a black frame.
- M3.4 limits:
  - ~~Every app has the network~~: a permission since M3.5.
  - The session bus is shared unfiltered, so an app can read other apps' notifications through notifyd's private interface (needs xdg-dbus-proxy or per-app bus policy).
  - Apps share uid 1000; isolation comes from namespaces and Landlock, not from separate uids.
  - `/sys` is fully readable.
  - ~~The access keys are fixed per app, with no user consent yet~~: M3.5.
- M3.5 (December 2026):
  - **Permissions:** `network`, `user-files`, `camera`, `microphone`, `location` and `contacts`. Apps ask for them in `X-TantraOS-Permissions`.
  - **Who decides:** `tantraos-appd` keeps the decisions in `/data/system/permissions/grants`, a file only root can write and no sandbox can see. It serves them on `org.tantraos.Permissions1` (Get, List, Set with allow, deny or ask; a Changed signal) and checks app ids and permission names.
  - **Defaults:** apps from the system image have their permissions until the user turns them off. An app installed on `/data` is asked the first time it starts: the home screen shows a card with Don't allow and Allow, and nothing runs until the user answers.
  - **Enforcement:** the launcher binds only granted permissions:
    - `network`: the phone's network; without it, its own network namespace with only loopback;
    - `user-files`: `/data/user`;
    - `camera`: `/dev/video*`;
    - `microphone`: `/dev/snd`;
    - `location` and `contacts`: only passed on in `$TANTRAOS_PERMISSIONS` until their services exist.
  - **Revoking:** turning a permission off ends the app if it is running. The home screen listens for Changed and kills the app's scope.
  - **System access, not user-grantable:** `X-TantraOS-Access` (`system-bus`, `pin`, and the new `app-list`, a read-only view of installed apps' desktop files) stays limited to system apps.
  - **Settings:** a new page, Security > App permissions, lists every app that asks for permissions, with a switch for each. Files' `user-files` is now an ordinary permission.
  - **Tests:** `make test` checks:
    - the sandbox has no network unless granted;
    - the permission store rejects bad app ids, unknown permissions and bad decisions, and its file is root's;
    - the first-start prompt appears and nothing runs before the answer;
    - Allow is stored and the app gets network and files;
    - revoking ends the running app, and the next start has no network;
    - Don't allow is stored and the app runs without the permissions;
    - Settings changes a decision.
  - 6 new checks, 111 in total. Idle memory 188–194 MB.
- M3.5 limits:
  - Network is all or nothing: there is no per-app firewall rule or metering yet.
  - Location and contacts have no service to enforce them against yet (M5).
  - Camera and microphone are plain device access, untested in QEMU, which has no such devices.
  - The session bus is still shared unfiltered.
  - The prompt asks for all of an app's undecided permissions together, not one by one, and cannot ask at the moment the app uses something (runtime permissions need portals).
- M3.3 (December 2026):
  - **What is encrypted:** `/data/user` and `/data/appdata` (apps' data, moved from `/data/apps/<id>`) use fscrypt v2 on F2FS: AES-256-XTS for contents, AES-256-CTS for names, names padded to 32 bytes. The data partition is made with the `encrypt` feature. `/data/system`, `/data/home` (the session's own home, so the shell starts before any unlock) and installed apps' desktop files stay unencrypted.
  - **The key:** one 64-byte storage key, made at first boot by `tantraos-storage.service` (`tantraos-pin storage-setup`, before tmpfiles). It is stored only wrapped: XOR with argon2id(PIN followed by a device secret, salt), T=3 and 32 MiB, the same cost as the PIN hash. The identifier the kernel computes for the key checks the unwrap, so a wrong PIN never reaches the kernel. The device secret, `/data/system/lock/device.key`, is a placeholder for a hardware key (M7.6).
  - **Locked at boot:** the key is not in the kernel until the first unlock. Before it, `/data/user` lists only encrypted names and apps cannot start (`tantraos-app-run` reports "storage locked?").
  - **Unlocking:** `tantraos-pin check` unlocks the storage with a right PIN, or with no PIN when none is set, so swiping up also unlocks it. `set` and `clear` wrap the key again with the new PIN, or with none, before the PIN changes, so the two never disagree. `status` adds `storage locked|unlocked|none`. The home screen runs the check on the first swipe when no PIN is set and the storage is locked.
  - **Fixes on the way:** the PIN service answered without reading the client's input when no PIN was set, which reset the socket and lost the answer; it now reads the line first.
  - `tantraos-pin storage-lock` (root) takes the key out of the kernel again; files still open stay readable until closed.
  - The kernel adds `CONFIG_CRYPTO_AES_ARM64_CE_BLK` for AES-XTS with the ARMv8 crypto extensions.
  - **Tests:** `make test` checks:
    - storage is locked before the first unlock and its names are encrypted;
    - the wrapped key and device secret are root's, mode 0600, and the user cannot read them;
    - the first unlock as the user, through the PIN socket, opens the data;
    - the data filesystem has the encryption feature;
    - the data is locked again after a reboot and the swipe unlock opens it;
    - setting a PIN wraps the key with it;
    - after `storage-lock`, a wrong PIN leaves the data locked and the right one opens it.
  - 9 new checks, 120 in total. Idle memory 193 MB.
- M3.3 limits:
  - The device secret is a file on the same disk, so the PIN alone protects the data against someone with the disk. A 4-digit PIN gives no real protection offline until the secret comes from hardware (M7.6) with rate limiting there.
  - The key is not removed when the screen locks, only at shutdown (Android's "credential encrypted" storage works the same way).
  - Apps' data and the user's files share one key; there is no separate key for data an app needs before unlock (Android's "device encrypted" storage).
  - Data written before M3.3 is moved aside to `<dir>.unencrypted-<time>`, not migrated.
- Limits: the root hash is trusted because it comes from the boot partition; nothing signs it yet (M6/M7 bootloader). An OTA must write the new slot's root hash with its image.

## M4: Size, boot time and persistence

**Goal:** a smaller kernel, faster boot, and logs and settings that survive a reboot.

| Task | Details |
|---|---|
| M4.1 Kernel trim | Replace the full arm64 `defconfig` base (71 MB Image today) with a minimal base plus fragments; enable loadable modules for device drivers. Target: Image under 15 MB for QEMU |
| M4.2 Boot partition | Shrink `boot_a/b` back to 64 MB once the kernel is trimmed |
| M4.3 Fonts | Install only DejaVu Sans and Sans Mono |
| M4.4 Persistent state | Bind-mount `/var/lib` and `/var/log` from `/data/system/`; persistent `machine-id`; journald capped (`SystemMaxUse=32M`) |
| M4.5 Boot time | Measure with `systemd-analyze`; remove unneeded units (LVM, audit, unused timers); target power-on to home screen under 10 s in QEMU after first boot |
| M4.6 Image size | Report rootfs size in CI and fail if a slot exceeds 768 MB |

**Done when:** Image is under 15 MB, boot to home is under 10 s, and logs from the previous boot are readable with `journalctl -b -1`.

**Status (December 2026):** done, checked by `make test` (20 checks).

| Measure | Before | After |
|---|---|---|
| Kernel Image | 67.7 MB, 4598 built-in options | 12.4 MB, about 1150 (14.0 MB after M3.6 hardening and netfilter) |
| rootfs (erofs) | 47.9 MB | 44.5 MB |
| Boot to login (first boot, QEMU) | 36 s | 17 s |
| Kernel start to init | not measured | 0.7 s |
| Idle memory used | 212 MB | 178 MB |

- M4.1: kernel starts from an almost empty base (`kernel/config/tantraos_base_defconfig`) plus the fragments; modules enabled for ports. `tools/check-kernel-config.py` (also a test) fails if Kconfig drops a fragment option.
- M4.2: boot partitions back to 64 MB. M4.3: DejaVu Sans and Sans Mono only.
- M4.4: `/var/log` and `/var/lib` bind-mounted from `/data/system`; journald persistent, capped at 32 MB; stable machine-id passed on the kernel command line (`systemd.machine_id=`, from `run-qemu.sh` today, from the bootloader on devices).
- M4.5: LVM units masked; SELinux and audit off (see M3.7). Userspace boot is about 11 s, but under QEMU TCG emulation of arm64 on x86, which is several times slower than real hardware. The 10 s target is judged on the device in M7; the test only guards against regressions (limit 30 s).
- M4.6: kernel and rootfs size limits are checks in `make test`, so CI enforces them.

## M5: System services

**Goal:** replace the four stub services with real ones, mostly by adopting standard Linux daemons (D3) and adding thin TantraOS policy on top.

| Task | Details |
|---|---|
| M5.1 Network | NetworkManager with iwd as the Wi-Fi backend; remove the `tantraos-netd` stub. Shell and Settings talk to NetworkManager's D-Bus API |
| M5.2 Mobile data and calls | ModemManager; calls and SMS need a modem, so test on the chosen device or a USB LTE modem. A minimal Phone and Messages app come after D2 |
| M5.3 Audio | PipeWire + WirePlumber; volume keys, routing between speaker, earpiece and headset (device-specific UCM files in M7) |
| M5.4 Power (`tantraos-powerd`, real) | Screen off after idle, power key handling, suspend when the screen is off and no wakelock is held (kernel autosleep/wakelocks are already enabled), battery and charging state on D-Bus, low-battery shutdown |
| M5.5 Sensors | Orientation and ambient light from IIO; auto-rotate and auto-brightness. iio-sensor-proxy is not packaged in Buildroot; package it or write a small `tantraos-sensord` |
| M5.6 Bluetooth | BlueZ; pairing UI in Settings |
| M5.7 Time and location | Time zone setting in Settings; NTP already works; location (GeoClue) optional |
| M5.8 Status bar data | Signal, Wi-Fi, battery and charging icons read from the services above; remove placeholders |
| M5.9 Memory check | Record each service's idle RSS; the M2 budget still has to hold |

**Done when:** in QEMU, Wi-Fi-style networking works through NetworkManager and audio plays; on the device, Wi-Fi connects, a call can be placed and the phone suspends with the screen off.

Progress:
- M5.1, first part (December 2026): Wi-Fi networks in Settings.
  - The image already runs iwd (Wi-Fi) and systemd-networkd (addresses), on the phone too, so Settings talks to iwd's D-Bus API directly rather than through NetworkManager. Whether D3 should change to iwd + networkd for good is still open.
  - Settings > Wi-Fi: the Wi-Fi row keeps its switch and opens a page listing the networks iwd sees (connected first, then by signal; secured or open, Strong to Weak), with a status line and a "Scan for networks" button. Tapping a network joins it; a secured one asks for its password in a dialog (Settings registers as iwd's agent; only iwd may call it). Tapping the connected network opens its details, with Disconnect and Forget: IP address, router, DNS, subnet mask, IPv6 address and the phone's MAC address (from networkd's `Describe`), and signal, speed, band and security (from iwd's `StationDiagnostic`). The values can be selected and copied, and follow changes while the page is open. The IP address is also on the connected network's row in the list. iwd saves joined networks in `/var/lib/iwd`.
  - `user` (Settings runs as it) joins the `netdev` group, which iwd's D-Bus policy allows.
  - `25-wireless.network`: networkd asks for an address by DHCP on a Wi-Fi station (not on iwd's access point). Without it the phone joined networks but never got an address (first run on the Galaxy M02).
  - On 32-bit ARM, graphene is built without NEON and GCC vectors: GTK keeps its 16-byte-aligned types in 8-byte-aligned memory, and NEON stores with an alignment hint fault (SIGBUS) on real hardware, which QEMU does not check. Settings and Clock died at start on the M02 until this.
  - A long press on a quick settings tile closes the panel and opens Settings at that tile's page: `tantraos-settings --page=wifi` when it is not running, its `show-page` action (GApplication, over the session bus) when it is.
  - Tested by `make test` with the two `mac80211_hwsim` radios: iwd makes the second one an access point, and Settings lists it and joins it with the password; a long press on the Wi-Fi tile opens the Wi-Fi page, with Settings running and not running.
  - VPN (WireGuard), built in:
    - `tantraos-settingsd` serves `org.tantraos.Vpn1` on its object: Import (a wg-quick style configuration), Remove, Details (no private key), Connect, Disconnect, and the properties Profiles, Active, State (off, connecting, connected, failed), Handshake and Error. Configurations are kept in `/data/system/vpn` (root only); scripts (PreUp, PostUp...) are refused.
    - Turning one on writes a `.netdev` and a `.network` for `tvpn0` to `/run/systemd/network` (the private key readable by `systemd-network` only) and reloads networkd. Routing is wg-quick's: the tunnel's routes in table 51820, used by everything but WireGuard's own packets (firewall mark 0x7476), and the main table first except for its default route. So a VPN for all traffic still reaches its server through Wi-Fi, and its DNS servers answer every name.
    - "Connected" means a handshake in the last 3 minutes (`wg show`); with none 30 s after turning on, the state is "failed" ("the server does not answer").
    - Settings > Connections > VPN lists the VPNs with a switch each (one on at a time) and adds one from a pasted configuration or a `.conf` file (Settings gains `user-files` to open it). The status bar shows a key while a VPN is on (faint until the server answers).
    - Kernel: WireGuard and policy routing in the QEMU kernel; the M02's 4.14 kernel gets the backported module (`wireguard-linux-compat`). Its kernel does not load modules by itself (`CONFIG_STATIC_USERMODEHELPER`), so settingsd loads it when a VPN is turned on (found on the phone 2026-12-28; tried there with a Proton VPN server).
    - Tested by `make test` with a second WireGuard interface as the server on 127.0.0.1: a configuration is saved root-only and one with PostUp is refused, details leave the key out, the Settings switch turns it on and the handshake completes, a VPN for some networks leaves other traffic alone, one for all traffic routes everything but its own packets through the tunnel and sets its DNS, and turning it off removes the interface and rules.
  - Still to do in M5.1: hidden networks, enterprise (802.1X) networks, the `tantraos-netd` stub's removal, the Wi-Fi icon's signal strength in the status bar (M5.8), and for the VPN: an always-on option and blocking traffic while it is down, a VPN tile in quick settings, and other VPN types (OpenVPN, IPsec) if users need them.
- M5.4, first part (December 2026, for the first phone): `tantraos-powerd` replaces the stub.
  - It reads the first `Battery` supply and every charger in `/sys/class/power_supply` (uevents, and again every minute) and publishes `Level`, `State` and `Plugged` as `org.tantraos.Power1` on the system bus. The status bar follows it and draws a bolt while a charger is connected; it reads sysfs itself when powerd is not running.
  - It warns at 15 % and at 5 % (a notification, closed when the phone is plugged in). At 0 % with no charger it shows a notice and turns the phone off 10 s later, unless a charger was plugged in meanwhile.
  - `tantraos-charger.target`: the boot an Android bootloader makes when a charger is plugged into a phone that is off (`androidboot.mode=charger`; the device's initramfs chooses the target). Only `tantraos-powerd --charger` and the charging screen run: holding power for a second reboots into the normal system, and unplugging turns the phone off.
  - settingsd: a device can cap a backlight's 100 % in `/etc/tantraos/backlight.conf` (`NAME MAX`), for panels whose top values are an outdoor boost.
  - Tested by `make test` with the kernel's `test_power` battery (a module in the QEMU kernel, loaded only by the test): state on D-Bus and the bolt, both warnings, the empty-battery shutdown and charger mode (with the commands replaced by `true`). 6 new checks, 138 in total. Idle memory 188 MB.
  - Charging screen (`tantraos-charger-ui`, in the `tantraos-powerd` package): charger mode has no compositor, so it draws straight to the display with DRM (a dumb buffer and cairo): a battery filled to the level (green, red under 15 %), a sweep and a bolt while charging, the percentage, "Charging" or "Charged", and how to start the phone. The screen turns off after 10 s (DPMS off and framebuffer blank, so touch sleeps too) and a press of power shows it again. Without a DRM display it only blanks the screen, as before; it replaces `tantraos-charger-screen-off.service`. Tested by `make test` with the shell stopped (5 new checks, 158 in total); it uses about 5 MB (PSS).
  - Suspend: `tantraos-powerd` suspends the phone when the screen is off and nothing holds a wakelock, the way Android's suspend service does it, without kernel autosleep (the M02's 4.14 kernel lacks `CONFIG_PM_AUTOSLEEP`): a thread reads `/sys/power/wakeup_count` (which blocks while a wakelock is held), writes it back and writes `mem` to `/sys/power/state`. Wakelocks it holds itself: `tantraos-screen` while the screen is on (the shell, which is not root, reports the screen in `/run/tantraos-power/screen`, so `/sys/power` stays root-only), `tantraos-boot` until the shell is up, and `tantraos-plugged` while a charger is connected if `stay-awake-plugged = yes`. After each resume it stays up 3 s, so the shell can turn the screen on when the power key woke the phone (mainline evdev holds no wakeup source for key presses). Settings in `/etc/tantraos/power.conf` (`suspend`, `stay-awake-plugged`); the QEMU image has `suspend = no`, since its keyboard cannot wake a suspended machine. seatd no longer binds the seat to a virtual terminal (`SEATD_VTBOUND=0`): the kernel switches to its own console around a suspend, which took the screen from Weston and left it black. Tested by `make test` (4 new checks, 162 in total): the screen wakelock follows the screen, the QEMU image does not suspend, and with suspend on powerd suspends when the screen goes off (kernel `pm_test=freezer`, since virtio-gpu cannot resume in QEMU) and the screen comes back.
  - Still to do in M5.4: wakelocks for apps (alarms, music, downloads; an API on `org.tantraos.Power1`), RTC alarms for the Clock app, measuring sleep current on the phone, and battery details in Settings.

## M6: Updates and A/B boot

**Goal:** an update can be installed while the phone runs, and a bad update rolls back by itself.

| Task | Details |
|---|---|
| M6.1 U-Boot for QEMU (D5) | Build U-Boot for `qemu_arm64`; QEMU boots U-Boot, which reads slot state, picks `boot_a`/`boot_b`, counts boot attempts and passes `root=` for the slot. `run-qemu.sh` stops choosing the slot itself |
| M6.2 Slot state in the bootloader | Move the `tantraos-slot` state into U-Boot env (or a `misc` partition read by U-Boot); keep `tantraos-slot` as the Linux-side tool |
| M6.3 RAUC integration (D4) | System config with two slot pairs (boot + rootfs), signed bundles built in `post-image.sh`, RAUC's custom bootloader backend calling `tantraos-slot` |
| M6.4 Update client | `tantraos-update`: checks an update URL, downloads the bundle to `/data/updates`, installs with RAUC, reports progress to the shell; Settings → System update page |
| M6.5 Signing keys | Dev keys in the repo for QEMU; release keys kept out of the repo and documented in `docs/` |
| M6.6 Rollback test | Automated: install a deliberately broken bundle, reboot three times, check the device is back on the old slot |
| M6.7 128 GB check | Boot checks pass on 128 GiB (`test-image.py --size 128 --only boot`: `/data` 126.2 GiB), and so does the update and rollback suite (`--size 128 --only update`) |
| M6.8 Delta updates (later) | RAUC adaptive or casync, to cut download size |

**Done when:** an update installs from Settings, reboots into the new slot and is confirmed; a broken update returns to the old slot without user action; both 64 GB and 128 GB pass.

Progress (details in [updates.md](updates.md)):
- M6 (December 2026):
  - **U-Boot (M6.1, M6.2):** U-Boot 2026.07 (`qemu_arm64`) is the bootloader. QEMU starts it with `-bios`, and `run-qemu.sh` no longer picks the slot. Its whole default environment is `board/qemu-arm64/uboot-env.txt`, and it never saves it. Each boot it:
    - reads the slot state from the misc disk, importing only the slot names;
    - burns a try on an unconfirmed slot, or records `rolled_back` and switches slots when none are left;
    - writes the state back;
    - loads `Image` and `bootargs-<slot>.txt` (the dm-verity table with the root hash, `root=`, `slot=`, `rauc.slot=`) from the slot's boot partition, and adds the disk's machine-id.
    Linux's `tantraos-slot` keeps editing the same text block; `select` moved into U-Boot. A kernel panic reboots after 5 s, so a broken root costs one try.
  - **RAUC (M6.3):** RAUC 1.15.2 with two slot groups (`boot.N` as the child of `rootfs.N`). `tantraos-slot` is its custom bootloader backend. RAUC starts on demand over D-Bus and is not running at boot. `post-image.sh` builds a signed verity bundle (64 MB) and `update/update.txt` for every image. The kernel gains loop devices and squashfs for bundles.
  - **Update service and Settings (M6.4):**
    - `tantraos-updated` (root, D-Bus-activated, exits after two idle minutes) serves `org.tantraos.Update1`: GetStatus, Check, Install, Restart, and a Changed signal. It runs `/usr/libexec/tantraos-update`, which fetches `update.txt` and the bundle over HTTP into `/data/updates`, runs `rauc install` and reports progress.
    - Settings > Phone > System update shows the state, a progress bar, and one button (Check, Download and install, Restart now). It also shows the installed version and slot, and a note after a fall back.
    - `make update-server` offers the last build to QEMU phones at `10.0.2.2:8000`.
  - **Keys (M6.5):** `update/keys/dev.*.pem` sign development bundles, and the certificate is the phone's keyring (`/etc/rauc/keyring.pem`, in the verified root). Release builds set `BR2_PACKAGE_TANTRAOS_UPDATE_KEYRING`, `_SIGNING_CERT` and `_SIGNING_KEY` to keys outside the repository.
  - **Fix on the way:** the phone had never had an IPv4 address. Buildroot's DHCP setting matched `eth0`, but the interface is `enp0s3`. `20-wired.network` now matches any Ethernet interface.
  - **Tests (M6.6, M6.7):** a new update suite runs in its own VM and serves bundles from the test. It checks:
    - U-Boot boots the slot named in misc, with the machine-id;
    - RAUC and the update service are not running at boot, and RAUC sees both slot groups;
    - a bundle with a broken signature is refused ("Verifying signature failed") and nothing changes;
    - Check finds the offered version;
    - the user installs from Settings by tapping Download and install (13 s under QEMU, slot b active with 3 tries);
    - the download is removed afterwards;
    - Restart now boots slot b, which confirms itself;
    - settings and logs survive;
    - a bundle with one changed root byte installs, fails dm-verity three times, and the phone is back on slot b by itself about 50 s later, with `rolled_back=a` shown to Settings.

    It passes on 64 and 128 GiB. 10 new checks, 130 in total. Idle memory is 196 MB, and nothing new runs at boot.
- M6 limits ([updates.md](updates.md)):
  - Nothing verifies what U-Boot boots yet: signed FIT images belong to the device's U-Boot (M7).
  - No downgrade protection.
  - Whole 64 MB bundles (deltas are M6.8).
  - Plain HTTP; the signature protects the content, not privacy.
  - The misc block has no checksum.

## M7: First device port

**Goal:** TantraOS boots to the home screen on a real phone with display, touch, Wi-Fi and storage working.

**Choosing the device (D7):** prefer a phone whose system-on-chip is supported by the mainline Linux kernel, with an unlockable bootloader and an active postmarketOS port to learn from. Qualcomm SDM845 and SM7225 phones and Pine64 devices are common examples. A device with more than 2 GB can still be used: boot with `mem=2G` on the kernel command line so it behaves like the target.

| Task | Details |
|---|---|
| M7.1 Device directory | `device/<codename>/` from the template: kernel fragment, device tree, partition sizes, Buildroot defconfig |
| M7.2 Kernel | Mainline LTS with device patches kept as a small, documented patch set; no vendor kernel unless there is no alternative |
| M7.3 Boot | Bootloader chain for the device (U-Boot or the vendor bootloader with an Android boot image); A/B slot selection from M6 |
| M7.4 Display and touch | DRM/KMS driver and Mesa GPU driver (e.g. freedreno); switch Weston from the pixman software renderer to the GPU renderer |
| M7.5 Storage, Wi-Fi, modem, audio | Firmware packaging, UCM audio config, modem through ModemManager |
| M7.6 Hardware-backed keys | Use the device's keystore or TEE for the data encryption key (M3.3) if available; document the fallback if not |
| M7.7 Flashing tool | `tools/flash.sh` using fastboot (or writing an SD-card image), with recovery instructions in `docs/porting.md` |
| M7.8 Device test pass | Run the M0 tests on the device over serial or USB networking; record memory, boot time and battery drain |

**Done when:** the phone boots TantraOS to the home screen, touch works, Wi-Fi connects, the battery level is real, and an OTA update installs and rolls back on the device.

**Hardware video on the Galaxy M02 (2026-12-29):**

- H.264 is decoded by the phone's video hardware, through libhybris and the video libraries from the phone's own firmware: 720p at 161 frames a second and 4 ms of CPU per frame, against 100 frames a second and 34 ms in software, with identical pictures.
- A small locked-down service, one process per video, does the decoding; a GStreamer element gives the frames to the Browser. The code is on the device branch, `userspace/vdec/`. On master, the app sandbox passes the service's socket when there is one, and WebKit asks streaming sites for H.264 when only H.264 has a hardware decoder.
- VP9 has no hardware decoder on this chip.
- Next: drawing. All of it still runs on the CPU, and it now limits how many video frames reach the screen.

**Faster drawing on the CPU (2026-12-29):** patches in `buildroot/patches/`, for every device without a working graphics driver.

- Mesa's llvmpipe has a fast path for upright rectangles in 8-bit colour, which is nearly everything a web page is made of. It was only for x86, and GLES2 programs never got it. Now it has NEON code and takes them, also with a depth/stencil buffer attached. Off screen on the Galaxy M02, in ms for each picture, before and after: solid colour 6.4 and 1.0, a 480p video 14.2 and 3.6, a page with the video over it 32 and 6.0 (with a depth buffer 40 and 5.8).
- Two mistakes were found on the way and fixed: a crash when a surface was only cleared, and uniforms read from the wrong place, which gave wrong colours. A random drawing test compares the fast path with the normal one: 6 seeds of 20 pictures show no visible difference.
- WebKit draws only the part of its window that changed, draws a video only when it has a new frame, and skips the colour matrix when it would change nothing. GTK draws a picture in memory without copying it first.
- On the Galaxy M02, fbdrm copies only what changed to the display (device branch, kernel patch 0023).
- YouTube at 480p on the Galaxy M02, updates of the Browser's window each second: 7.2 before, 22.5 with the changes, for a video of 30 frames a second. The CPU is 76% busy instead of 96%. This is without kernel patch 0023.
- GTK redrew the whole window for every change, in every app: with two window buffers, the full redraw of the first frame was handed from one to the other forever. Fixed (GTK patch 0002), so a change of 100 × 100 points redraws just that. That showed a second mistake: a shadow was erased when only the area next to its box was redrawn (patch 0003). Checked in the emulator with a GTK that repeats each partial redraw in full and compares: random taps in Settings, Calculator, Notes, Calendar, Clock, Files, Weather and the Browser, more than 400 redraws, two of them with a difference (6 and 12 colour values, at most 10 of 255).
- YouTube at 480p on the Galaxy M02 (2026-12-30), GTK before and after the fix: 24.7 and 29.4 updates of the window a second, for a video of 30 frames a second, with none dropped; CPU 78% and 71% busy; fbdrm copies a frame in 5.9 ms instead of 12.7. At the start of the day before it was 7.2 updates.
- **The graphics chip draws under TantraOS (2026-12-30).** Through libhybris, with the libraries and the firmware from the phone's own Samsung software, it reports "PowerVR Rogue GE8100, OpenGL ES 3.2". Tests so far are off-screen only:

  | 720x1600 | Time |
  |---|---|
  | One full-screen layer (chip at 570 MHz) | 3.7 to 6.5 ms, processor free |
  | Eight blended full-screen layers | 22 ms |
  | Reading the picture back with `glReadPixels` | 71 to 74 ms, too slow to use |
  | Drawing into shared memory (dma-buf from `/dev/ion`) | 6.4 ms |
  | Processor copying that picture out, cached memory | 6 ms |

  - The pictures were right in the first test, but a stricter one (`userspace/gpu/test.c`) found a few hundred old pixels: the kernel's hand-over of a shared buffer (`DMA_BUF_IOCTL_SYNC`) does nothing on this phone, so the processor sometimes reads old data from its cache. Kernel patch 0024 does the hand-over; it still has to be proved on the phone.
  - Patch 0025: a cache request to `/dev/ion` for memory that was not touched yet stopped the kernel and restarted the phone (found by accident in these tests).
  - The kernel driver and the libraries are the same version (1.13, build 5776728). The driver failed at boot only because the image has no `rgx.fw` and `rgx.sh`.
  - The libraries look for files under `/vendor` and `/system/vendor`, so the image needs these folders as links.
  - After use the driver keeps about 4 MB. Power use, long runs and several programs at once are not tested.
- Next, in this order, because pictures must go to the screen without being read back:
  1. Built, to be tried on the phone: the firmware and the graphics libraries in the image (from each phone's own firmware, never shared), and a check at every start (`tantraos-gpu-check`) that draws a few pictures and compares them. Apps use the chip only after it passed.
  2. Built: `libEGL`, `libGLESv2` and `libgbm` for Linux programs on top of the phone's own driver (`userspace/gpu`, installed in `/usr/lib/gpu`), for off-screen pictures and dma-buf buffers. Windows (GBM surfaces for Weston, Wayland) come with step 4.
  3. Built: WebKit's web process draws pages with the chip into shared memory, and the Browser's window reads that memory directly (WebKit patch 0006, permission `graphics`). A test page with moving layers, off-screen on the phone: 17 to 25 animation frames a second and 72–77 % processor on the CPU, 47 to 49 frames and 44–46 % with the chip.
  4. Weston on the chip, and fbdrm showing a dma-buf; if possible without a copy.
  5. GTK on the chip only if it beats today's drawing in speed and memory; every program that uses the chip loads about 11 MB of libraries.
  The drawing on the CPU stays as the fallback for phones without a usable graphics chip.

## M8: Memory and storage management

**Goal:** a 2 GB phone stays fast with many apps open (native and Android), and storage stays healthy and never fills up in a way that breaks the system.

The full plan is in [memory-storage-plan.md](memory-storage-plan.md). Summary of tasks:

| Task | Details |
|---|---|
| M8.1 App lifecycle | Foreground, visible, background, cached and killed states from the shell, written to each app's cgroup |
| M8.2 Freezer | Freeze cached apps (and the Waydroid container when no Android app is visible) with the cgroup v2 freezer, then reclaim their memory |
| M8.3 lmkd v2 | Several PSI levels, reclaim before kill, kill order by state and score, kill statistics on D-Bus |
| M8.4 Trim signals | D-Bus memory trim signal to apps before freezing and under pressure |
| M8.5 Kernel tuning | zram size and recompression, writeback with a daily write limit, swappiness, MGLRU `min_ttl_ms`; kept only if measured better |
| M8.6 GPU memory | Count dmabuf and GPU memory per app in lmkd and the budget tool |
| M8.7 `/data` layout | `system`, `apps`, `user`, `media`, `cache`, `updates`, `android`, `swap` with owners and encryption policy |
| M8.8 F2FS tuning | Compression for chosen directories, `reserve_root`, GC while charging, TRIM |
| M8.9 Quotas and low storage | Project quotas per app, cache cleaning, warning and stop thresholds |
| M8.10 Flash health and reset | Wear indicators, write budget, factory reset by destroying keys |
| M8.11 Tests | Memory stress with native apps and Waydroid; fill-disk, power-loss and quota tests on 64 and 128 GB |

**Done when:** the stress tests pass at 2 GB with native apps and Waydroid, kills follow the planned order, the storage tests pass on both disk sizes, and Settings shows per-app memory and storage.

## M9: Android apps (Waydroid)

**Order (2026-12-29):** waits until the system is fast enough on a 2 GB phone and developer mode (M10) is in good shape: those two come first. Checked so far, on the Galaxy M02: its kernel has binder, binderfs, namespaces and NAT; Waydroid has Android 13 images for 32-bit ARM, with and without Google apps; Debian 13 (backports) has Waydroid for armhf. Not tried yet.

**Goal:** Android apps run on TantraOS as normal windows; APKs install; Google Play works if the user chooses to add it.

**How it works (D8):** Waydroid runs a LineageOS-based Android system in an LXC container that shares the TantraOS kernel. Android talks to the kernel through binder; each Android app appears as its own Wayland window in `tantraos-shell`. The Android system image is downloaded at first setup, not built into the TantraOS image.

**Google apps:** Google Play and Google Play Services cannot be included in the TantraOS image (Google licenses them only to certified device makers). The setup offers two choices, and the user picks:

- Plain LineageOS-based image: APKs from any source, F-Droid, Aurora Store.
- Image with Google apps (Waydroid's GAPPS image): Google Play works after the user registers the device's Android ID at Google's uncertified-device page. Some apps that require device certification (banking, some streaming) may still refuse to run.
- microG is a lighter, open-source option for apps that need Google services; offered later.

| Task | Details |
|---|---|
| M9.1 Kernel | `ANDROID_BINDER_IPC`, `ANDROID_BINDERFS` (`ANDROID_BINDER_DEVICES=""`), plus what LXC needs: namespaces, `VETH`, `BRIDGE`, netfilter NAT, `MEMFD`. Add as `kernel/config/android.fragment`; check with `check-kernel-config.py` |
| M9.2 Packages | LXC and dnsmasq and nftables (already in Buildroot); new TantraOS packages for `libglibutil`, `libgbinder`, `python-gbinder` and `waydroid` |
| M9.3 First setup | "Android apps" in Settings: explains the two image choices, downloads the chosen Waydroid image to `/data/android`, checks its checksum, shows progress and size (about 1–1.5 GB). Nothing is downloaded without the user asking |
| M9.4 Windows | Waydroid multi-window mode, so each Android app is a window with its own `app_id`; the M1.4 switcher and going home work for them unchanged |
| M9.5 App list | Waydroid writes `.desktop` files for installed Android apps; with M1.11 they appear on the home screen, with icons |
| M9.6 APK install | Open an `.apk` from Files to install it (`waydroid app install`); remove from the home screen's app menu. Every direct install goes through M9.11 first |
| M9.11 APK security checks | Full plan in [apk-install-security.md](apk-install-security.md). Installing APK files is off by default and allowed per source. The file is staged, then scanned in a sandbox (no network, memory and time limits) for file integrity, signature and signer (debug keys, impersonation, mismatched updates, downgrades), permissions in plain language with risky combinations flagged, app configuration (old target SDK, debuggable, cleartext), code signals (dynamic code loading, packers, `su`), trackers, and an offline malware blocklist and YARA rules. A review screen shows the risk level and what the app can access; the user confirms (high risk twice; invalid or blocklisted files cannot be installed). Install log and re-scan on update |
| M9.7 Start on demand | The container starts when an Android app is opened and stops after a few minutes with no Android window; it is frozen while no Android window is visible (M8.2). Target: no Android memory used when no Android app has been opened |
| M9.8 Integration | Shared folder for Downloads and Pictures; clipboard; notifications from Android forwarded to `tantraos-notifyd`; network through the host |
| M9.9 Graphics | QEMU uses software rendering, so Android will be slow there; on devices use the GPU (Mesa freedreno/panfrost through Android's Mesa build in the image) |
| M9.10 Tests | In QEMU: kernel options present, container starts, an open-source test APK installs and opens a window, the container stops when idle and its memory is returned. Speed and Google Play are checked on the device |

**Risks:**
- Android on top of TantraOS costs about 0.6–1 GB of RAM while running, which is half of a 2 GB phone; start-on-demand and freezing (M9.7, M8.2) are required, not optional.
- Under QEMU TCG, Android will take minutes to boot; real checks happen on the device (M7).
- Waydroid follows its own release cycle and Android versions; pin a version and test upgrades.

**Done when:** on the device, an APK installs (after the M9.11 review screen) and runs as a window, the M9.11 test APKs give the expected risk levels and refusals, the switcher and home gesture work with it, the container uses no memory until an Android app is opened, and (with the GAPPS image chosen by the user and the device registered) an app installs from Google Play.

---

## M10: Developer mode (a pocket Linux computer)

**Status (2026-12-27):** the server half works: M10.1, M10.4 (without graphical programs), M10.6 and the software part of M10.7 and M10.8. Guide: [linux-computer.md](linux-computer.md).

- Debian 13 (armhf and arm64) runs as a systemd-nspawn container with its own systemd, on the phone's network. Tried first on the M02's 4.14 kernel in QEMU: it boots with no failed units, so Debian 12 was not needed.
- The base system (45 MB compressed, 200 MB unpacked) is part of the system image instead of a download: it works offline and dm-verity checks it. It makes each OS update about 45 MB larger.
- `sudo` in Debian asks for no PIN; turning developer mode on does (M10.2). SSH (M10.3) takes a password or a key, over Wi-Fi: keys only was the plan, passwords were added at the user's request (2026-12-28). There is no password until the owner sets one, and root cannot log in; not yet over the USB cable.
- No user namespace: servers could not use ports below 1024, and 4.14 cannot map file owners for the shared documents folder. Debian's root cannot make device files, load modules or set the clock, but someone who takes over root there and tries hard could still reach the phone's storage. To look at again for newer kernels.
- Not done: windows for graphical programs (M10.4), USB devices (M10.5), SSH over USB (M10.3), the sign in quick settings (M10.1).

**Goal:** the second goal in the README's Vision. The owner can use the phone as a portable Linux computer for building, installing and running projects, without weakening the default phone mode or breaking updates.

| Task | Details |
|---|---|
| M10.1 Switch | "Developer mode" in Settings, off by default. Turning it on needs the PIN, explains what changes and shows it permanently in quick settings. Turning it off undoes everything below |
| M10.2 Root and terminal | The `user` account gets `sudo` (with the PIN) only in developer mode; a Terminal app with a real shell |
| M10.3 SSH | An SSH server, off by default even in developer mode, with a password the owner sets or a key, started from Settings. It is reachable over Wi-Fi and over USB (USB network gadget, so a PC can log in through the cable) |
| M10.4 Extra software (D9) | A Debian container in `/data/dev`, with the home folder, network, Wayland and USB devices shared. Its graphical apps open as normal windows. Part of the system image, unpacked only when the user asks |
| M10.5 USB devices | USB OTG host with common drivers: serial adapters (CDC ACM, FTDI, CP210x, CH341) for microcontrollers, USB Ethernet, keyboards and mice, storage. Access to them through a `dialout`-style group in developer mode |
| M10.6 Run things | User systemd services and timers, so projects keep running in the background; they are kept out of the app memory limits only when the user says so |
| M10.7 Docs | A "TantraOS as a Linux computer" guide: SSH in, install software, talk to a microcontroller over USB serial, run a small web service |
| M10.8 Tests | In QEMU: the switch, `sudo` only in developer mode, SSH with a key, a package installs in the container, a USB serial device (QEMU `usb-serial`) appears, everything is gone after switching off, and an update and rollback still work with developer mode on |

**Risks:**
- Root access and SSH widen the attack surface. Hence off by default, PIN to enable, no SSH password until the owner sets one, visible indicator.
- A full distribution container costs storage (0.3–1 GB) and, while running, memory; it must use no memory when idle.
- What USB host and charging-while-host support each phone has varies; check it on the device (M7).

**Done when:** on the device, developer mode can be switched on and off. A PC logs in over SSH (Wi-Fi and USB cable). A package from the container installs and runs. A USB serial device (for example a microcontroller board) can be used. An OTA update and a rollback still work with developer mode on.

---

## Risks

| Risk | Effect | Mitigation |
|---|---|---|
| Weston's shell API changes between versions | `tantraos-shell` breaks on Weston upgrades | Pin the Weston version; upgrade deliberately with M0 tests |
| App toolkit too heavy for 2 GB (D2) | Few apps fit in memory | Measured in M1.9: GTK 4 at about 33 MB private memory per app. Budget enforced by M2 tests. M1.10: libadwaita adds no measurable memory (apps 28–37 MB PSS) and 1.8 MB of storage |
| Device hardware not supported in mainline | Port stalls on GPU, modem or camera | Choose the device by mainline status (D7); start M7 early, in parallel |
| Proprietary firmware and modem blobs | Licensing and redistribution limits | Fetch firmware from the device at install time where the license requires it |
| Full builds are slow (over an hour) | Slow iteration and CI | Per-package rebuilds locally; self-hosted runner with download cache |
| Security work slips behind features | A phone OS that is easy to tamper with | M3 is scheduled before M5–M7; release builds require M3 done |
| Android (Waydroid) uses too much memory | Native apps get killed while Android runs | Start on demand, freeze when hidden, stop when idle (M9.7, M8.2); measure in M8.11 |
| Google Play availability | Users expect Play; Google apps cannot be shipped | User installs the GAPPS image and registers the device (M9.3); document clearly; offer microG later |

## Definition of done for TantraOS 0.1

TantraOS 0.1 is ready when all of these are true:

- [ ] M0–M6 acceptance checks pass in CI
- [ ] On the chosen device: boots to the lock screen, PIN unlock, home, app switching, notifications
- [ ] Wi-Fi works and the status bar shows real signal and battery
- [ ] Idle memory at most 600 MB with `mem=2G`; the memory stress test passes
- [ ] Root partition verified by dm-verity; user data encrypted; no root login
- [ ] A signed OTA update installs, and a broken one rolls back
