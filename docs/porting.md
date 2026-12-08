# Porting TantraOS to a device

Checklist (see `device/template/README.md`):
- [ ] SoC supported by mainline/LTS kernel, or a vendor tree rebased onto 6.18 (fragile; prefer mainline)
- [ ] Bootloader that can boot a kernel + dtb and select slot a/b (U-Boot recommended; unlocked bootloader required)
- [ ] Display, touch, storage (UFS/eMMC), Wi-Fi/BT firmware
- [ ] GPU driver in Mesa (freedreno/panfrost/etc.); proprietary GPUs are hard
- [ ] Modem path (ModemManager/oFono, QMI/MBIM); often needs vendor firmware
- [ ] Suspend/resume, battery, charging, thermal
- [ ] Measure idle memory with `tools/mem-budget.sh` and fix carve-outs
