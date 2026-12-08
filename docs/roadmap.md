# Roadmap

1. ~~First boot~~ done (headless). Next: boot with GUI=1 to bring up the weston shell.
2. Verify zram, PSI, data growth on 64 and 128 GB, slot rollback in the real boot path.
3. dm-verity on rootfs, fscrypt on data, SELinux policy.
4. Replace stubs: powerd, netd, sensord, telephonyd; `tantraos-lmkd`.
5. Shell: home screen done (`tantraos-home`). Next: a way back to home while an app is open (home gesture/button), lock screen, notifications, app switcher, app runtime and packaging.
6. OTA: signed manifests, streaming write to the inactive slot.
7. First real-device port.
