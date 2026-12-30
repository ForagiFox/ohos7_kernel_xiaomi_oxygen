# file-upload — Prebuilt Recovery, Oniro 7.0 & Kernel Test Images

Prebuilt test artifacts for **Xiaomi Mi Max 2 (`oxygen` / MSM8953)** from:
- Kernel `main` (`b56ed50e0`): Linux `6.6.12-ohos7-oxygen` with `ACCESS_TOKENID` (+ quiet foreign ioctl patch), `HILOG`, `HIEVENT`, `HISYSEVENT`, `HUNGTASK`, `ZEROHUNG`, `BINDER_SENDER_INFO`, `ASHMEM`, `HMDFS_FS`, `DMABUF_HEAPS`, built-in `DRM_MSM=y`, built-in `xiaomi,oxygen-r61322-auo` & `xiaomi,oxygen-r63350-tianma` panels, `FB_SIMPLE=y`, `QCOM_LABIBB=y`, `QCOM_WLED=y`, `QCOM_PON=y`, `PSTORE_RAM=y`.
- Userspace: [`eclipse-oniro4openharmony/device_board_oniro` `v7.0.7`](https://github.com/eclipse-oniro4openharmony/device_board_oniro/releases/tag/v7.0.7) (`oniro_emulator_arm64.zip`).
- Firmware: [`KnoyanMitsu/firmware-xiaomi-oxygen`](https://github.com/KnoyanMitsu/firmware-xiaomi-oxygen).
- ALSA UCM2: [`msm8953-mainline/alsa-ucm-conf`](https://github.com/msm8953-mainline/alsa-ucm-conf).
- Secondary bootloader: `msm8916-mainline/lk2nd` (`de1b35f`).

## Verified Mi Max 2 (`oxygen`) Partition Map
- `misc` → `/dev/block/mmcblk0p43`
- `boot` → `/dev/block/mmcblk0p59`
- `recovery` → `/dev/block/mmcblk0p60`
- `cache` → `/dev/block/mmcblk0p63`
- `cust` (used as `/vendor`) → `/dev/block/mmcblk0p64`
- `system` → `/dev/block/mmcblk0p65`
- `userdata` (`/data`) → `/dev/block/mmcblk0p66`

## Files
| File | Size | Description |
|---|---:|---|
| `lk2nd-msm8953.img` | 364 KiB | Chainloaded bootloader (recommended for large ramdisks / `ramoops`) |
| `ohos7-recovery-oxygen.img` | 14.75 MiB | Updated kernel + Harmony-style mini recovery UI (RAM boot) |
| `ohos7-oniro-updater-oxygen.img` | 35.64 MiB | Updated kernel + **official Oniro `v7.0.7` ARM64 `updater.img`** + oxygen GPU/WCNSS firmware (RAM boot) |
| `ohos7-oniro-boot-oxygen.img` | 17.23 MiB | Updated kernel + Oniro `v7.0.7` ARM64 `ramdisk.img` + oxygen firmware (mounts `p65`=`/usr`, `p64`=`/vendor`, `p43`=`/misc`) |
| `oxygen-firmware-ucm.tar.gz` | 82 KiB | Firmware + `ucm2/Xiaomi/oxygen` + HDF/init/param/fstab overlay (`mmcblk0p66` for `/data`) |
| `updater-ramdisk.cpio.gz` | 304 KiB | Standalone Harmony-style mini recovery ramdisk |
| `Image.gz` | 15 MiB | Compressed ARM64 kernel (`image_size` = 43.69 MiB uncompressed) |
| `msm8953-xiaomi-oxygen.dtb` | 64 KiB | Backported Mi Max 2 (`oxygen`) device tree |
| `SHA256SUMS.txt` | — | SHA-256 checksums for all files |

## Safe Testing (RAM Boot Only First)
Do **not** `fastboot flash` `system` or `cust` before checking partition sizes via `cat /proc/partitions` in TWRP and confirming RAM boot works:

### 1. Retest updated kernel with mini recovery
```bash
fastboot boot ohos7-recovery-oxygen.img
```

### 2. Test official Oniro `v7.0.7` ARM64 `updater` (RAM-only, no eMMC changes)
```bash
fastboot boot lk2nd-msm8953.img
# once lk2nd fastboot menu appears:
fastboot boot ohos7-oniro-updater-oxygen.img
```

### 3. Capture crash log if anything reboots
```bash
fastboot boot lk2nd-msm8953.img
fastboot oem ramoops console && fastboot get_staged console.txt
```

### 4. Patching Oniro's `vendor.img`
```bash
./oniro/patch_oniro_vendor.sh images/vendor.img oxygen-firmware-ucm.tar.gz vendor-oxygen.img
```
