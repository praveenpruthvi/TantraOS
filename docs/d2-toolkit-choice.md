# D2: which toolkit TantraOS apps are written with

Decision record for D2 (PLAN.md), from the M1.9 spike, December 2026.

**Decision: GTK 4** for TantraOS apps, starting with Settings, Clock and Files
(M1.10). The System UI (home screen, status bar, switcher, lock screen,
notifications, quick settings) stays as it is: one small cairo client,
`tantraos-home`, at about 8 MB.

Qt 6 Quick works too, but costs more memory, storage and build time, and its
licence fits a locked phone less well. LVGL is far lighter, but it cannot do
what a phone app platform needs: shape Indic and other complex scripts, take
text from an input method, or work with a screen reader.

## What was built

The same Settings page in each toolkit (`userspace/d2-spike/`, spec in its
README): a title, four sections in rounded cards, 14 rows with switches, two
sliders and a progress bar, taller than the screen so it scrolls. Each
version uses its toolkit's own widgets with a few size and colour settings.

| GTK 4.21.0 | Qt 6.11.3 Quick (Basic style) | LVGL 9.6.0 |
|---|---|---|
| ![GTK 4](d2/settings-gtk4.png) | ![Qt 6 Quick](d2/settings-qt6.png) | ![LVGL 9](d2/settings-lvgl.png) |

The screenshots were taken after a test drag, so two of them are scrolled a
little.

## How it was measured

- **Image:** `make spike` builds the product image plus the three toolkits in
  `out-spike/`. `tools/d2-spike/measure.py` boots that image in QEMU (Cortex-A72,
  4 CPUs, 2 GB RAM, 64 GB disk) the same way `make test` does, unlocks the
  phone, and starts each app the way the home screen would.
- **Runs:** three cold starts (page cache dropped first) and three warm starts
  per toolkit, interleaved. The tables show medians; the raw runs are in
  `d2/results.json`.
- **Start time:** from the process start (`/proc/<pid>/stat`) to the
  compositor mapping its first frame. That moment is logged by tantraos-shell
  as time since boot, on the same clock.
- **Memory:** read 5 s after start from `/proc/<pid>/smaps_rollup`.
- **Rendering:** all three render in software, because the guest has no GPU
  and the compositor uses pixman. This is set explicitly (`GSK_RENDERER=cairo`,
  `QT_QUICK_BACKEND=software`; LVGL always draws in software), so a missing GL
  driver cannot skew the result.
- **Emulation:** QEMU emulates the ARM CPU (TCG), which is several times
  slower than a phone. The times are useful for comparing the toolkits, not as
  absolute values.

### Results

| Median of 3 runs | GTK 4 | Qt 6 Quick | LVGL 9 |
|---|---|---|---|
| Cold start (s) | 1.86 | 2.62 | 0.31 |
| Warm start (s) | 1.04 | 1.20 | 0.20 |
| CPU time to start (ms) | 1140 | 1250 | 290 |
| RSS (MB) | 42.8 | 52.8 | 8.4 |
| PSS (MB) | 37.2 | 48.2 | 5.5 |
| Private memory (MB) | 33.4 | 45.0 | 3.7 |
| Threads | 7 | 4 | 1 |
| Idle CPU (ms per 10 s) | 0 | 0 | 80 |
| Install size added to the image (MB, uncompressed) | 45.0 | 99.2 | 0.7 |
| Of that, mapped by the running app (MB) | 26.3 | 46.5 | 0.7 |
| Packages added to the image | 13 | 10 | 1 |
| Build time added (min, 20-core host) | 9.3 | 28.9 | 4.4 |

For scale, on the same image `tantraos-home` (the whole System UI) has a PSS
of 8.3 MB and the compositor 3.2 MB. `free` reports 96 MB used at idle;
`make test` counts 180 MB, because it takes total minus MemAvailable, which
also includes kernel memory. With both toolkits installed, the compressed (erofs) root
filesystem grows from 44.6 MB to 116.6 MB.

### How to read the numbers

- **Private memory is the cost of each extra app.** With one app running,
  PSS and RSS are close: the toolkit libraries have no other process to share
  them with. A second GTK app shares those libraries and adds about its private
  memory, 33 MB. A second Qt app adds about 45 MB.
- **Most of that private memory is the toolkit, not the page.** That includes
  heap, glyph and style caches, and window-sized software render buffers
  (540 × 1038 × 4 bytes is 2.2 MB per buffer). On a phone with a GPU, GTK and
  Qt render with GL, which moves some of this into GPU memory. Measure that on
  the first device (M7).
- **MemAvailable is a poor guide here.** The script also records how much
  MemAvailable dropped. It is noisy (17 to 47 MB between runs of the same
  app) because the kernel counts some file-backed memory as reclaimable, so it
  is kept in the raw results only.
- **LVGL's idle CPU comes from its timer.** Its Wayland driver reads
  compositor events from a timer, so the app wakes about 30 times a second even
  when nothing changes: 0.8% of a core, and no deep idle. GTK and Qt sleep
  until there is input. Fixing that in LVGL means changing its driver.
- **The install size counts every package in the toolkit's dependency tree
  that the product image does not already have.**
  - GTK 4 adds GLib, Pango, HarfBuzz, librsvg, gdk-pixbuf, graphene, libepoxy,
    FriBidi, libjpeg, libtiff and PCRE2.
  - Qt adds qt6base, qt6declarative, qt6shadertools, qt6wayland,
    double-conversion and libb2, plus GLib and HarfBuzz.
  - LVGL is compiled into the app (660 kB), so it adds nothing else.
- **Scrolling was not compared.** QEMU here has no touchscreen, only a mouse:
  GTK does not scroll on a mouse drag, while Qt and LVGL do, so the work done
  is not the same. Software rendering under emulation also says little about a
  phone with a GPU. Compare scrolling on the first device (M7).

## Beyond the numbers

| | GTK 4 | Qt 6 Quick | LVGL 9 |
|---|---|---|---|
| Complex text (Indic scripts, Arabic, bidi) | Yes (Pango, HarfBuzz) | Yes (HarfBuzz) | Bidi and Arabic/Persian letter joining only; no shaping for Indic scripts |
| Input methods (Wayland text-input) | Yes | Yes | No; its own on-screen keyboard only |
| Screen readers (AT-SPI) | Yes | Yes | No |
| GPU rendering on a phone | GL and Vulkan renderers | RHI (OpenGL ES, Vulkan) | OpenGL ES draw unit (newer, fewer features) |
| Fractional scaling | Yes | Yes | No; sizes are set by hand |
| Existing mobile Linux apps | GNOME mobile and Phosh apps (libadwaita) | Plasma Mobile (Kirigami), Ubuntu Touch | None |
| Languages | C, Rust, Python, Vala, JavaScript | QML with C++ or Python | C (MicroPython bindings exist) |
| Licence | LGPL 2.1 or later | LGPL 3 or GPL, or a paid commercial licence | MIT |
| Build cost | Adds a Rust toolchain (librsvg) | Adds host and target Qt, the slowest build here | Small |

Two of these rows matter most for TantraOS:

- **Text and input are not optional on a phone.** People type and read in their
  own scripts. LVGL is a good fit for devices with fixed screens and a few
  languages. It is not a fit for an app platform used in Hindi, Kannada,
  Tamil or Arabic, or with an input method, or with a screen reader.
- **Qt's LGPL 3 licence asks more of a locked phone.** For consumer devices,
  LGPL 3 requires the installation information that lets users replace the
  Qt libraries on the device. With verified boot (M3), that means offering a
  supported way to install modified libraries, or buying a commercial
  licence. GTK's LGPL 2.1 has no such clause. This is not legal advice; check
  it before shipping, whichever toolkit is used.

## Why GTK 4

- **Memory:** it needs about 11 MB less per app than Qt Quick (PSS 37 against
  48 MB, private 33 against 45 MB). Each gigabyte of app memory holds about
  30 GTK apps of this size, against about 22 Qt apps, before the memory
  manager (M2) has to step in.
- **Start time:** it starts faster than Qt cold (1.9 against 2.6 s under
  emulation) and about as fast warm.
- **Storage and build:** it adds less than half of Qt's storage (45 against
  99 MB) and a third of its build time.
- **What a phone needs:** it does everything required in the table above, and
  existing mobile Linux apps (GNOME mobile and Phosh apps) are written with it.

LVGL would be the choice if memory were the only measure: about 4 MB of
private memory and 0.3 s to start. It is not chosen for apps because of text,
input methods and accessibility.

## Follow-up, recorded in PLAN.md

- **M1.10 is written with GTK 4.**
  - Package libadwaita, which Buildroot does not have, for adaptive phone
    layouts. Measure what it adds.
  - Pin a stable GTK release. Buildroot 2026.08 ships 4.21.0, a development
    series.
- **M2's memory budget** uses about 35 MB of private memory per GTK app as its
  starting estimate.
- **M3's sandbox** must allow the GTK runtime pieces apps need (fontconfig
  cache, GSettings schemas, the session bus for portals and the
  accessibility bus).
- **M7 repeats the start and memory measurements and adds scrolling** on the
  first device, with GPU rendering.
- **Spike tools:** the spike apps and `make spike` stay in the tree to re-run
  this comparison on a new release or device. They are never part of the
  product image.
