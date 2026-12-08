# D2 spike: the same Settings page in three toolkits

PLAN.md M1.9. Each directory builds one app that draws the same page, so the
toolkits can be compared on the 2 GB QEMU image (`tools/d2-spike/measure.py`,
results in `docs/d2-toolkit-choice.md`). These apps are not part of the
product image; they are built only into the spike image (`make spike`).

| Directory | Toolkit | App id | Launcher |
|---|---|---|---|
| `gtk4/` | GTK 4 (C) | `org.tantraos.SpikeGtk` | `spike-gtk` |
| `qt6/` | Qt 6 Quick + Quick Controls, QML compiled ahead of time | `org.tantraos.SpikeQt` | `spike-qt` |
| `lvgl/` | LVGL 9 (C), Wayland shm driver, FreeType fonts | `org.tantraos.SpikeLvgl` | `spike-lvgl` |

All three render in software: QEMU has no GPU for the guest, and the
compositor uses pixman. The launchers select it explicitly
(`GSK_RENDERER=cairo`, `QT_QUICK_BACKEND=software`; LVGL draws in software
anyway), so a missing GL driver cannot change the result.

## The page

A 540 x 1038 window (the area below the status bar), light theme, DejaVu Sans,
each toolkit's own default widgets with a few size and colour settings, and
no window decorations:

- Title "Settings" (30 px bold).
- Section headers (15 px bold, blue) and rounded white cards (12 px side
  margin) holding rows 64 px high: title 18 px, optional subtitle 14 px grey,
  and a control on the right.
- Connections: Wi-Fi (Connected, switch on), Bluetooth (switch off), Mobile
  data (switch on), Flight mode (switch off).
- Display: Brightness (slider 1..100 at 70), Dark theme (switch off),
  Rotation lock (switch off), Font size (Default).
- Sound and notifications: Volume (slider at 50), Do not disturb (switch
  off), Ringtone (Default).
- Device: Storage (12.4 GB of 64 GB used, progress bar), Memory (1.2 GB free
  of 2 GB), About phone (TantraOS 0.1).

The page is taller than the window, so it scrolls. It does not talk to
`tantraos-settingsd`: the spike measures the toolkits, not D-Bus bindings.
