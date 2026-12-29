# tantraos-shell

TantraOS's Weston shell module (`shell=tantraos` in `weston.ini`, installed as `tantraos-shell.so`). It shows one app at a time, fullscreen, like a phone, and adds the phone navigation that Weston's kiosk shell lacks: going home and the app switcher.

## Origin

Forked from Weston 15.0.1 `kiosk-shell/` (MIT licence, copyright Collabora Ltd.). The upstream files are kept as close to the original as possible so Weston upgrades stay easy:

| File | Status |
|---|---|
| `kiosk-shell.c` | upstream, with small edits marked `TANTRAOS:` (three helpers made non-static; `kiosk_shell_surface_bring_to_front()` added; bindings and the protocol registered; hooks on surface commit, activation, removal and destruction that feed the app switcher; minimizing goes home) |
| `kiosk-shell.h` | upstream, plus `TANTRAOS` fields in `kiosk_shell` and `kiosk_shell_surface`, and declarations at the end under `TANTRAOS additions` |
| `kiosk-shell-grab.c`, `kiosk-shell-grab.h` | upstream, unchanged |
| `tantraos-home-gesture.c` | TantraOS: edge swipes (bottom: go home, hold for the switcher; sides: back) and keys |
| `tantraos-shell-protocol.c` | TantraOS: server side of `tantraos-shell-v1` |
| `tantraos-lock.c` | TantraOS: screen lock (lock layer, curtain, lock surface, lock keys, idle lock) |
| `tantraos-keyboard.c` | TantraOS: on-screen keyboard support (`zwp_text_input_manager_v3`, keyboard surface, typing keys) |
| `protocol/tantraos-shell-v1.xml` | TantraOS: private protocol between the shell and `tantraos-home` |
| `meson.build` | TantraOS: generates the protocol code and builds `tantraos-shell.so` |

To see every change against upstream: `grep -n TANTRAOS *.c *.h`.

## Building

The module needs Weston's internal headers and helper libraries, so it is built inside the Weston source tree: after Weston is extracted and patched, Buildroot copies this directory into it and adds `subdir('tantraos-shell')` to Weston's `meson.build` (`buildroot/package/tantraos-shell/tantraos-shell.mk`).

Buildroot does not notice changes in this directory by itself. After editing, rebuild Weston:

```
docker run --rm -u $(id -u):$(id -g) -v $PWD:/work -w /work tantraos-builder \
    make -C dl/buildroot-2026.08.2 O=/work/out BR2_EXTERNAL=/work/buildroot weston-dirclean all
```

## Upgrading Weston

1. Diff the new Weston `kiosk-shell/` against the upstream version recorded above.
2. Copy the new upstream files over ours and re-apply the `TANTRAOS:` edits.
3. Update the version in this README and run `make test`.

## Navigation

Two styles, chosen in Settings (Gesture navigation, settingsd's `GestureNavigation`):

- **Buttons** (the default): `tantraos-home` shows a 48 dp navigation bar at the bottom with Back, Home and Recent apps (`set_nav_bar`). Apps end above it and the on-screen keyboard sits on it.
- **Gestures**: the bar is hidden (no buffer attached), apps get its space back, and the side edges go back.

| Action | Input |
|---|---|
| Go home | Home button; swipe up from the bottom edge (starting in the bottom 3% of the screen, travelling at least 10% of its height) and let go; the Home key (`KEY_HOMEPAGE`); Super+H |
| App switcher | Recent apps button; the same swipe, then hold still for 300 ms before letting go; the Recent apps key (`KEY_APPSELECT`); Alt+Tab; Super+Tab |
| Back | Back button; in gesture navigation, a swipe in from the left or right edge (starting in the outer 4% of the width, travelling 10% of it inwards) |

The edge swipes work like the bottom one: the press is held back until it is clearly a swipe; if it is not, the app gets it as it happened (touch: forwarded live; mouse: replayed from where it started), so taps and short drags near the edges still work.

Back goes to the home screen first (`back` event, or its own button): it hides the keyboard, closes the pull-down panel, the switcher (back to the last app), the power menu or the permission question. Otherwise it asks the shell for `send_back`, which presses `KEY_BACK` on the focused app. GTK apps see `XF86Back`: libadwaita's navigation views go back a page, and TantraOS apps (`userspace/apps/tantraos-back.h`) close a dialog, go back their own way (the Browser's history) or minimize. Minimizing goes home (`desktop_surface_minimized_requested`).

The home screen is the window with app id `tantraos-home`. Apps that were in front keep running in the background.

## App switcher and `tantraos-shell-v1`

The switcher is drawn by `tantraos-home`, not by the compositor. The shell tells the home screen about windows over the private protocol in `protocol/tantraos-shell-v1.xml`:

- Events: `window_added`, `window_changed` (app id or title), `window_removed`, `window_focused` (0 = home), `show_switcher`, `home`, `back`.
- Requests: `activate_window`, `close_window`, `go_home`, `set_status_bar`, `set_overlay_surface`, `set_lock_surface`, `lock`, `unlock`, `set_keyboard_surface`, `keyboard_text`, `keyboard_key`, `set_nav_bar`, `send_back`.
- `set_nav_bar` gives a surface the navigation bar role: at the bottom of the first output, in the panel layer. Its height is taken off the bottom of the app work area and the keyboard moves up onto it (`weston.log`: `tantraos-shell: navigation bar height N`, read by `make test`). Attaching no buffer hides it (gesture navigation) and turns the side-edge back swipes on.
- `back`: the back gesture; see Navigation.
- `set_overlay_surface` gives a surface the overlay role: fullscreen, in the panel layer above the status bar, under the lock layer. `tantraos-home` uses it for notification banners and the pull-down panel (quick settings and the notification list); its input region limits where it takes input (only the banner card, or the whole screen while the panel is open), and attaching no buffer hides it.
- Lock events: `locked` (also sent on binding while locked), `unlocked`.
- Keyboard event: `keyboard_wanted` (see On-screen keyboard below).
- `power_menu`: the power key is being held; `tantraos-home` shows Power off and Restart, on the overlay, or on its lock surface while locked (the lock layer covers the overlay), and calls `org.tantraos.Power1.PowerOff` or `Reboot` on `tantraos-powerd`.
- `volume_key`: a volume key is pressed or held; `tantraos-home` changes `Volume` of `org.tantraos.QuickSettings1` by one of 15 steps and shows it on the overlay or the lock surface.
- The protocol is private and unreleased: it changes together with `tantraos-home`, without version bumps, until TantraOS 0.1.
- A window is a mapped toplevel without a parent, other than the home screen.
- Only `/usr/bin/tantraos-home` may bind the global (checked with the client's pid and `/proc/<pid>/exe`); other clients get a protocol error.
- `close_window` sends the normal close request; if the window is still there 3 seconds later the app gets `SIGTERM`, as swiping an app away on a phone ends it.

## Lock screen

The shell starts locked. The lock layer is always at `WESTON_LAYER_POSITION_LOCK`, above everything. Locking moves into it an opaque black curtain (16384×16384, captures all input) and, above that, the lock surface from `tantraos-home`; unlocking moves both out. Keyboard focus goes to the lock surface while locked, and `kiosk_shell_surface_activate()` and the session handler do not give it to apps; it goes back to the focused app on unlock. Home, switcher and edge-swipe bindings, and `activate_window`/`go_home`, do nothing while locked.

The app and status bar layers are never taken out of the layer list. libweston unmaps a view that is moved into a layer that is not shown, so hiding those layers would leave windows mapped during the lock (the home screen at start-up) invisible after unlocking.

Locks on: start-up, `KEY_POWER`, `KEY_SCREENLOCK`, Super+L, the `lock` request, and the compositor's idle signal (`idle-time` in `weston.ini`). Only the `unlock` request unlocks; `tantraos-home` sends it after `tantraos-pin check` accepts the PIN (or a swipe when no PIN is set). `weston.log` records `tantraos-shell: locked` and `unlocked`, which `make test` reads.

Screen power, as on a phone: a short press of `KEY_POWER` (released within 600 ms) and the idle signal lock and turn the screen off; `KEY_POWER` turns it back on, still locked. Holding `KEY_POWER` for 600 ms with the screen on sends `power_menu` to the home screen instead (`weston.log`: `tantraos-shell: power menu`), locked or not. A Weston key binding never sees the release (libweston installs a grab that swallows it), so the power binding starts its own keyboard grab and a timer; the release ends the grab. Super+L and `KEY_SCREENLOCK` only lock. The outputs are forced off with `weston_output_power_off()`: libweston wakes from `weston_compositor_sleep()` on any key or touch, but leaves forced-off outputs off. While the screen is off a touch grab swallows every touch, so a phone in a pocket taps nothing. `weston.log` records `tantraos-shell: screen off` and `screen on`. The shell also writes `on` or `off` to `/run/tantraos-power/screen` (a new file renamed into place); `tantraos-powerd` holds a wakelock while the screen is on and lets the phone suspend when it is off.

The volume keys send `volume_key` at once, and every 120 ms after 500 ms while held (libinput does not repeat keys, so they have a grab and a timer too). They work locked and with the screen off, which stays off.

## Status bar

`set_status_bar` gives the shell a surface for the status bar. It is shown at the top of the first output in a panel layer (`WESTON_LAYER_POSITION_UI`), above apps and the home screen. Its height reserves space: app windows are configured to the work area below it and centred there (`tantraos_shell_work_area()`, `tantraos_shell_center_view()`, used in place of the output size in `kiosk-shell.c`). The home screen keeps the whole output. When the bar's height changes or the bar goes away, every window is reconfigured. Each new window is logged in `weston.log` with its size and position (`tantraos-shell: window ...`), which `make test` checks.

`tantraos-home` keeps the most-recently-used order from `window_focused`. Tapping an app icon whose `.desktop` entry has an app id (`StartupWMClass`, or the file id) that is already open switches to it instead of starting another copy.

## On-screen keyboard

The keyboard is drawn by `tantraos-home`; the shell does the rest (`tantraos-keyboard.c`).

- Text input. Weston's own text backend speaks only text-input v1, which GTK 4 does not use. The shell serves `zwp_text_input_manager_v3` (version 1, what GTK 4 binds) itself. A text input gets `enter` when its client has the seat's keyboard focus, and `leave` when focus moves away. When the focused app enables text input (a text field got focus, or the user tapped it again), the shell sends `keyboard_wanted` 1 with the field's content purpose; when it disables it or focus moves, `keyboard_wanted` 0. `weston.log` records `tantraos-shell: keyboard wanted=N purpose=N`.
- Typing. `keyboard_text` commits the text to the active text input (`commit_string`, then `done`), so any character can be typed. With no active text input, or with Ctrl or Alt held, each character is typed as key presses with the US layout through `notify_key()`, as a hardware keyboard would; the terminal works this way. `keyboard_key` types one key (Backspace, Enter, arrows, Esc, Tab) with modifiers. Nothing is typed while locked.
- Placement. `set_keyboard_surface` gives the keyboard surface its own layer, `WESTON_LAYER_POSITION_UI - 1`: above apps, below the status bar, the overlay and the lock screen. It sits at the bottom of the first output. While it has content its height is taken off the bottom of the apps' work area, so the field being typed in stays visible; the home screen keeps the whole screen. `weston.log` records `tantraos-shell: keyboard height N`.

When it shows (in `tantraos-home`): while an app is in front and `keyboard_wanted` is 1, and always for apps whose `.desktop` file lists `TerminalEmulator` in `Categories`, which also get a row of terminal keys (Esc, Tab, Ctrl, Alt, `-`, `/`, `|`, arrows). The hide key hides it until the next text field or app; for terminals it folds the keyboard to the terminal row. Layouts: letters (Shift: tap for one letter, double tap for caps lock), two pages of symbols (including ₹), and a number pad for the digits, number, phone and PIN purposes. Backspace and the arrows repeat while held. The bottom 3% of the keyboard is left empty for the swipe-up home gesture.

Not done yet: word suggestions and other languages (Kannada, Hindi and others need an input method engine), a long press for accented letters, and a key preview bubble.
