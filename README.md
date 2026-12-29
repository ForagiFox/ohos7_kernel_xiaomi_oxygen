# file-upload — Prebuilt Recovery, Kernel & lk2nd Test Images

Prebuilt artifacts from `main` (Linux `6.6.12-ohos7-oxygen` + standalone OpenHarmony 7.0 mini recovery) and `msm8916-mainline/lk2nd` (`de1b35f`) for **Xiaomi Mi Max 2 (`oxygen` / MSM8953)**.

## Files
- `lk2nd-msm8953.img` — secondary bootloader (`msm8916-mainline/lk2nd` `de1b35f`, includes `xiaomi,oxygen` DTS & AUO/Tianma panel detection, **364 KiB**)
- `ohos7-recovery-oxygen.img` — Android boot image v0 (`Image.gz-dtb` + `updater-ramdisk.cpio.gz`, **14.04 MiB**)
- `updater-ramdisk.cpio.gz` — standalone static ARM64 Harmony-style recovery ramdisk (**304 KB**)
- `Image.gz` — compressed ARM64 kernel (`CONFIG_FB_SIMPLE=y`, `CONFIG_REGULATOR_QCOM_LABIBB=y`, `CONFIG_BACKLIGHT_QCOM_WLED=y`, `CONFIG_POWER_RESET_QCOM_PON=y`)
- `msm8953-xiaomi-oxygen.dtb` — backported device tree for Xiaomi Mi Max 2 (`oxygen`)
- `SHA256SUMS.txt` — checksums

## Safe Testing (RAM boot only — chainload via `lk2nd`)
Requires unlocked bootloader. Do **not** `fastboot flash` before confirming everything boots cleanly in RAM:

1. Boot into **stock Xiaomi fastboot** (power off, hold `Vol Down + Power`).
2. Chainload `lk2nd` into RAM:
   ```bash
   fastboot boot lk2nd-msm8953.img
   ```
   > On a stock Android `boot` partition, `lk2nd` expects the OS at a `+512 KiB` offset, so it automatically falls back to the `lk2nd` fastboot menu (`ERR_INVALID_BOOT_MAGIC`). If an `extlinux.conf` exists on another partition, hold `Vol Down` right after the screen turns on to force the `lk2nd` fastboot menu.
3. Once the **lk2nd fastboot menu** appears, boot the recovery image into RAM:
   ```bash
   fastboot boot ohos7-recovery-oxygen.img
   ```

If the screen stays black or hangs, hold the Power button to reboot back to your normal OS/recovery.

> Note: `ohos7-recovery-oxygen.img` has been verified in QEMU ARM64 (`[AUTOTEST] Result: PASS`). Hardware testing on physical Mi Max 2 is pending.
