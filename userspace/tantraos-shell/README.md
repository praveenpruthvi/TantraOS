# tantraos-shell

TantraOS's Weston shell module (`shell=tantraos` in `weston.ini`, installed as `tantraos-shell.so`). It shows one app at a time, fullscreen, like a phone, and adds the phone navigation that Weston's kiosk shell lacks.

## Origin

Forked from Weston 15.0.1 `kiosk-shell/` (MIT licence, copyright Collabora Ltd.). The upstream files are kept as close to the original as possible so Weston upgrades stay easy:

| File | Status |
|---|---|
| `kiosk-shell.c` | upstream, with small edits marked `TANTRAOS:` (three helpers made non-static; `kiosk_shell_surface_bring_to_front()` added; home bindings registered) |
| `kiosk-shell.h` | upstream, plus declarations at the end under `TANTRAOS additions` |
| `kiosk-shell-grab.c`, `kiosk-shell-grab.h` | upstream, unchanged |
| `tantraos-home-gesture.c` | TantraOS: going home (edge swipe, Home key, Super+H) |
| `meson.build` | TantraOS: builds `tantraos-shell.so` |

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
| Go home | Swipe up from the bottom edge (bottom 3% of the screen, at least 10% of the screen height), the Home key (`KEY_HOMEPAGE`), or Super+H |

The home screen is the window with app id `tantraos-home`. Apps that were in front keep running in the background; launching them again from the home screen currently starts a new copy (the app switcher, PLAN.md M1.4, will bring running apps back instead).
