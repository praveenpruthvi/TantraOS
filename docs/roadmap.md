# Roadmap

Summary only. The full plan, with tasks, decisions and acceptance checks for each milestone, is in [PLAN.md](PLAN.md).

| # | Milestone | Status |
|---|---|---|
| M0 | Build and test automation (CI, boot and UI tests) | Done; CI needs a self-hosted runner |
| M1 | Phone shell: home gesture, app switcher, lock screen, notifications, quick settings | Done (December 2026): home screen, going home, app switcher, status bar, lock screen with PIN, notifications, quick settings; toolkit chosen: GTK 4 ([D2](d2-toolkit-choice.md)); first apps in GTK 4 + libadwaita: Settings, Clock, Files; apps listed from `.desktop` files |
| M2 | Memory management for 2 GB (`tantraos-lmkd`, per-app cgroups) | Done (December 2026): apps in their own cgroups with foreground/background/cached states, `tantraos-lmkd` ends the oldest apps under pressure, shell and services protected; stress test passes at 2 GB; measured numbers in [memory-budget.md](memory-budget.md) |
| M3 | Security: non-root user, dm-verity, encrypted data, app sandbox | Done (December 2026): non-root session (M3.1), dm-verity root (M3.2), encrypted user data (M3.3), app sandbox (M3.4), permissions (M3.5), kernel hardening and firewall (M3.6); SELinux deferred |
| M4 | Size, boot time, persistent logs | Done: kernel 12.4 MB, persistent logs |
| M5 | System services: network, modem, audio, power, sensors, Bluetooth | Stubs only |
| M6 | Updates and A/B boot through U-Boot + RAUC | Done (December 2026): U-Boot picks the slot and rolls back, RAUC installs signed bundles, Settings > System update; deltas later |
| M7 | First real device port | Template only |
| M8 | Memory and storage management: app freezing, lmkd v2, quotas, flash health ([plan](memory-storage-plan.md)) | Planned |
| M9 | Android apps in Waydroid; Google Play if the user adds it | Planned |
| M10 | Developer mode: the phone as a pocket Linux computer (root, terminal, SSH, extra software, USB devices; see the README's Vision) | In progress: Debian with apt, servers and SSH ([guide](linux-computer.md)) |

Done so far: first boot in QEMU (2 GB RAM, 64 GB disk), zram, A/B layout with F2FS data, home screen with tap-to-launch.
