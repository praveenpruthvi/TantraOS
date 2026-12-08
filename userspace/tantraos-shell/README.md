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
- Requests: `activate_window`, `close_window`, `go_home`.
- A window is a mapped toplevel without a parent, other than the home screen.
- Only `/usr/bin/tantraos-home` may bind the global (checked with the client's pid and `/proc/<pid>/exe`); other clients get a protocol error.
- `close_window` sends the normal close request; if the window is still there 3 seconds later the app gets `SIGTERM`, as swiping an app away on a phone ends it.

`tantraos-home` keeps the most-recently-used order from `window_focused`. Tapping an app icon whose `apps.conf` entry has an app id that is already open switches to it instead of starting another copy.
