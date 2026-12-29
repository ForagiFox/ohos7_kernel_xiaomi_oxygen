# file-upload — Prebuilt Recovery & Kernel Test Images

Prebuilt artifacts from `main` (Linux `6.6.12-ohos7-oxygen` + standalone OpenHarmony 7.0 mini recovery) for **Xiaomi Mi Max 2 (`oxygen` / MSM8953)**.

## Files
- `ohos7-recovery-oxygen.img` — Android boot image v0 (`Image.gz-dtb` + `updater-ramdisk.cpio.gz`, **14.04 MiB**)
- `updater-ramdisk.cpio.gz` — standalone static ARM64 Harmony-style recovery ramdisk (**304 KB**)
- `Image.gz` — compressed ARM64 kernel (`CONFIG_FB_SIMPLE=y`, `CONFIG_REGULATOR_QCOM_LABIBB=y`, `CONFIG_BACKLIGHT_QCOM_WLED=y`, `CONFIG_POWER_RESET_QCOM_PON=y`)
- `msm8953-xiaomi-oxygen.dtb` — backported device tree for Xiaomi Mi Max 2 (`oxygen`)
- `SHA256SUMS.txt` — checksums

## Safe Testing (RAM boot only)
Requires unlocked bootloader + **`lk2nd`**. Do **not** `fastboot flash` before confirming it boots cleanly in RAM:

```bash
fastboot boot ohos7-recovery-oxygen.img
```

If the screen stays black or hangs, hold the Power button to reboot back to your normal OS/recovery.

> Verified in QEMU ARM64 (`[AUTOTEST] Result: PASS`). Hardware testing on physical Mi Max 2 is pending.
