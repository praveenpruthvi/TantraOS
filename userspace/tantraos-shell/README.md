# tantraos-shell

TantraOS's Weston shell module (`shell=tantraos` in `weston.ini`, installed as `tantraos-shell.so`). It shows one app at a time, fullscreen, like a phone, and adds the phone navigation that Weston's kiosk shell lacks: going home and the app switcher.

## Origin

Forked from Weston 15.0.1 `kiosk-shell/` (MIT licence, copyright Collabora Ltd.). The upstream files are kept as close to the original as possible so Weston upgrades stay easy:

| File | Status |
|---|---|
| `kiosk-shell.c` | upstream, with small edits marked `TANTRAOS:` (three helpers made non-static; `kiosk_shell_surface_bring_to_front()` added; bindings and the protocol registered; hooks on surface commit, activation, removal and destruction that feed the app switcher) |
| `kiosk-shell.h` | upstream, plus `TANTRAOS` fields in `kiosk_shell` and `kiosk_shell_surface`, and declarations at the end under `TANTRAOS additions` |
| `kiosk-shell-grab.c`, `kiosk-shell-grab.h` | upstream, unchanged |
| `tantraos-home-gesture.c` | TantraOS: edge swipe (go home; hold for the switcher) and keys |
| `tantraos-shell-protocol.c` | TantraOS: server side of `tantraos-shell-v1` |
| `tantraos-lock.c` | TantraOS: screen lock (lock layer, curtain, lock surface, lock keys, idle lock) |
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

| Action | Input |
|---|---|
| Go home | Swipe up from the bottom edge (starting in the bottom 3% of the screen, travelling at least 10% of its height) and let go; the Home key (`KEY_HOMEPAGE`); Super+H |
| App switcher | The same swipe, then hold still for 300 ms before letting go; the Recent apps key (`KEY_APPSELECT`); Alt+Tab; Super+Tab |

The home screen is the window with app id `tantraos-home`. Apps that were in front keep running in the background.

## App switcher and `tantraos-shell-v1`

The switcher is drawn by `tantraos-home`, not by the compositor. The shell tells the home screen about windows over the private protocol in `protocol/tantraos-shell-v1.xml`:

- Events: `window_added`, `window_changed` (app id or title), `window_removed`, `window_focused` (0 = home), `show_switcher`, `home`.
- Requests: `activate_window`, `close_window`, `go_home`, `set_status_bar`, `set_overlay_surface`, `set_lock_surface`, `lock`, `unlock`.
- `set_overlay_surface` gives a surface the overlay role: fullscreen, in the panel layer above the status bar, under the lock layer. `tantraos-home` uses it for notification banners and the pull-down panel (quick settings and the notification list); its input region limits where it takes input (only the banner card, or the whole screen while the panel is open), and attaching no buffer hides it.
- Lock events: `locked` (also sent on binding while locked), `unlocked`.
- The protocol is private and unreleased: it changes together with `tantraos-home`, without version bumps, until TantraOS 0.1.
- A window is a mapped toplevel without a parent, other than the home screen.
- Only `/usr/bin/tantraos-home` may bind the global (checked with the client's pid and `/proc/<pid>/exe`); other clients get a protocol error.
- `close_window` sends the normal close request; if the window is still there 3 seconds later the app gets `SIGTERM`, as swiping an app away on a phone ends it.

## Lock screen

The shell starts locked. The lock layer is always at `WESTON_LAYER_POSITION_LOCK`, above everything. Locking moves into it an opaque black curtain (16384×16384, captures all input) and, above that, the lock surface from `tantraos-home`; unlocking moves both out. Keyboard focus goes to the lock surface while locked, and `kiosk_shell_surface_activate()` and the session handler do not give it to apps; it goes back to the focused app on unlock. Home, switcher and edge-swipe bindings, and `activate_window`/`go_home`, do nothing while locked.

The app and status bar layers are never taken out of the layer list. libweston unmaps a view that is moved into a layer that is not shown, so hiding those layers would leave windows mapped during the lock (the home screen at start-up) invisible after unlocking.

Locks on: start-up, `KEY_POWER`, `KEY_SCREENLOCK`, Super+L, the `lock` request, and the compositor's idle signal (`idle-time` in `weston.ini`). Only the `unlock` request unlocks; `tantraos-home` sends it after `tantraos-pin check` accepts the PIN (or a swipe when no PIN is set). `weston.log` records `tantraos-shell: locked` and `unlocked`, which `make test` reads.

Screen power, as on a phone: `KEY_POWER` and the idle signal lock and turn the screen off; `KEY_POWER` turns it back on, still locked. Super+L and `KEY_SCREENLOCK` only lock. The outputs are forced off with `weston_output_power_off()`: libweston wakes from `weston_compositor_sleep()` on any key or touch, but leaves forced-off outputs off. While the screen is off a touch grab swallows every touch, so a phone in a pocket taps nothing. `weston.log` records `tantraos-shell: screen off` and `screen on`.

## Status bar

`set_status_bar` gives the shell a surface for the status bar. It is shown at the top of the first output in a panel layer (`WESTON_LAYER_POSITION_UI`), above apps and the home screen. Its height reserves space: app windows are configured to the work area below it and centred there (`tantraos_shell_work_area()`, `tantraos_shell_center_view()`, used in place of the output size in `kiosk-shell.c`). The home screen keeps the whole output. When the bar's height changes or the bar goes away, every window is reconfigured. Each new window is logged in `weston.log` with its size and position (`tantraos-shell: window ...`), which `make test` checks.

`tantraos-home` keeps the most-recently-used order from `window_focused`. Tapping an app icon whose `.desktop` entry has an app id (`StartupWMClass`, or the file id) that is already open switches to it instead of starting another copy.
