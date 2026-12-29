# file-upload — Prebuilt Recovery, Kernel & lk2nd Test Images

Prebuilt artifacts from `main` (Linux `6.6.12-ohos7-oxygen` + standalone OpenHarmony 7.0 mini recovery) and `msm8916-mainline/lk2nd` (`de1b35f`) for **Xiaomi Mi Max 2 (`oxygen` / MSM8953)**.

## Files
- `lk2nd-msm8953.img` — secondary bootloader (`msm8916-mainline/lk2nd` `de1b35f`, includes `xiaomi,oxygen` DTS & AUO/Tianma panel detection, **364 KiB**)
- `ohos7-recovery-oxygen.img` — Android boot image v0 (`Image.gz-dtb` + `updater-ramdisk.cpio.gz`, **14.04 MiB**)
  - Cmdline: `console=tty0 loglevel=7 ignore_loglevel lk2nd.pass-ramoops=zap rdinit=/init`
  - Removed `earlycon=msm_serial_dm,0x78af000` (because `serial@78af000` is `status = "disabled"` on `oxygen`)
- `updater-ramdisk.cpio.gz` — standalone static ARM64 Harmony-style recovery ramdisk (**304 KB**)
- `Image.gz` — compressed ARM64 kernel (`CONFIG_FB_SIMPLE=y`, `CONFIG_REGULATOR_QCOM_LABIBB=y`, `CONFIG_BACKLIGHT_QCOM_WLED=y`, `CONFIG_POWER_RESET_QCOM_PON=y`, `CONFIG_PSTORE_RAM=y`)
- `msm8953-xiaomi-oxygen.dtb` — backported device tree for Xiaomi Mi Max 2 (`oxygen`)
- `SHA256SUMS.txt` — checksums

## Safe Testing (RAM boot only — chainload via `lk2nd`)
Requires unlocked bootloader. Do **not** `fastboot flash` before confirming everything boots cleanly in RAM:

1. Boot into **stock Xiaomi fastboot** (power off, hold `Vol Down + Power`).
2. Chainload `lk2nd` into RAM:
   ```bash
   fastboot boot lk2nd-msm8953.img
   ```
3. Once the **lk2nd fastboot menu** appears, boot the recovery image into RAM:
   ```bash
   fastboot boot ohos7-recovery-oxygen.img
   ```

## If It Still Reboots (Capture Crash Log via `ramoops`)
1. Enter stock fastboot and run `fastboot boot lk2nd-msm8953.img`.
2. In `lk2nd` fastboot menu, dump the previous boot console log:
   ```bash
   fastboot oem ramoops console && fastboot get_staged console.txt
   fastboot oem ramoops dump && fastboot get_staged dump.bin
   ```
