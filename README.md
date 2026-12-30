# file-upload — Prebuilt Recovery, Oniro 7.0 & Kernel Images

Prebuilt artifacts for **Xiaomi Mi Max 2 (`oxygen` / MSM8953)** running **OpenHarmony 7.0 / Oniro `v7.0.7` (`OpenHarmony-7.0.0.39`)**:
- **Kernel `main` (`2837554f6`):** Linux `6.6.12-ohos7-oxygen` with `ACCESS_TOKENID`, `HILOG`, `HIEVENT`, `HISYSEVENT`, `HUNGTASK`, `ZEROHUNG`, `BINDER_SENDER_INFO`, `ASHMEM`, `HMDFS_FS`, `DMABUF_HEAPS`, built-in `DRM_MSM=y`, `xiaomi,oxygen-r61322-auo` & `xiaomi,oxygen-r63350-tianma` panels, `USB_DWC3_QCOM=y` + `CHARGER_QCOM_SMBCHG=y` + `BATTERY_QCOM_FG=y`, `USB_CONFIGFS_F_FS=y`, `ZRAM=y`.
- **Graphics (Freedreno A506):** Mesa `25.0.7` with 2 surgical fixes:
  1. `fd5_emit.c`: preserve A506 `RB_DBG_ECO_CNTL = 0x00100200` & `VPC_DBG_ECO_CNTL = 0x00800400`.
  2. `glsl_parser_extras.cpp`: allow `#version 320 es` shaders on GLES `3.1` contexts (fixes black screen in `CompThread_0` & `RSUniRenderThre`).
- **Secondary bootloader (`lk2nd`):** `msm8916-mainline/lk2nd` (`de1b35f`) patched with a **1.5s Volume Down poll window** so you can enter `lk2nd` fastboot reliably without Volume Up (press/hold **Volume Down** right after the Mi logo appears; inside the menu Volume Down cycles and Power selects).
- **Userspace:** [`eclipse-oniro4openharmony/device_board_oniro` `v7.0.7`](https://github.com/eclipse-oniro4openharmony/device_board_oniro/releases/tag/v7.0.7).

## Hardware Bring-Up Status / TODO
- [x] Boot Oniro `v7.0.7` to Lockscreen, Home Screen, and Settings → About (`1920 × 1080`, `4 GB`)
- [x] Touchscreen (`ft5406` / evdev bridge)
- [x] USB `hdc` root shell (`12d1:5000`, `oxygen-ohos7`)
- [x] `zram0` swap (`1 GiB`)
- [x] **Graphics / GPU hardware acceleration — Adreno A506 (`FD506`)** (verified smooth on real Mi Max 2)
- [x] Combined `lk2nd` + `boot` image (`ohos7-oniro-lk2nd-boot-oxygen.img`, Volume Down → `lk2nd` fastboot)
- [ ] Power button turns off display **backlight** properly (currently backlight stays on)
- [ ] Display brightness slider / control (`drm_connector` brightness prop / sysfs backlight)
- [ ] UI & icon scaling / DPI (`persist.window.screen.dpi` currently `160`)
- [ ] Wi-Fi (`wcn36xx` / firmware bring-up)
- [ ] Bluetooth
- [ ] Capacitive navigation keys (Recents, Home, Back) & Volume keys in OHOS
- [ ] Power button short press (long press works)
- [ ] Make USB `hdc` config permanent in `vendor.img` (`hardware_emulator.para`) & optional console quiet mode

## Verified Mi Max 2 (`oxygen`) Partition Map
- `misc` → `/dev/block/mmcblk0p43`
- `boot` → `/dev/block/mmcblk0p59` (64 MiB)
- `recovery` → `/dev/block/mmcblk0p60`
- `cache` → `/dev/block/mmcblk0p63`
- `cust` (used as `/vendor`) → `/dev/block/mmcblk0p64`
- `system` → `/dev/block/mmcblk0p65`
- `userdata` (`/data`) → `/dev/block/mmcblk0p66`

## Files
| File | Size | Description |
|---|---:|---|
| `ohos7-oniro-lk2nd-boot-oxygen.img` | 18.1 MiB | **Combined single-flash `boot` image:** `lk2nd` (offset `0x0`, 1.5s Vol- fastboot trigger) + `ohos7-oniro-boot-oxygen.img` (offset `0x80000` / 512 KiB) |
| `ohos7-oniro-boot-oxygen.img` | 17.6 MiB | Standalone kernel + Oniro ramdisk (for flashing from **inside** `lk2nd` fastboot without overwriting `lk2nd`) |
| `vendor-oxygen.img.zst` | 35.2 MiB | Repacked Oniro `vendor.img` (500 MiB ext4) with clean **Freedreno A506 (`FD506`)** `libgallium_dri.so` |
| `libgallium_dri-fd506.so.zst` | 4.28 MiB | Standalone clean Freedreno A506 Mesa `25.0.7` DRI driver (`72423d99...`) |
| `lk2nd-msm8953.img` | 365 KiB | Standalone `lk2nd` with 1.5s Volume Down fastboot poll window |
| `ohos7-recovery-oxygen.img` | 14.75 MiB | Kernel + Harmony-style mini recovery UI (RAM boot) |
| `ohos7-oniro-updater-oxygen.img` | 35.64 MiB | Kernel + official Oniro `v7.0.7` `updater.img` + oxygen firmware (RAM boot) |
| `oxygen-firmware-ucm.tar.gz` | 82 KiB | Firmware + `ucm2/Xiaomi/oxygen` + HDF/init/param/fstab overlay |
| `updater-ramdisk.cpio.gz` | 304 KiB | Standalone mini recovery ramdisk |
| `Image.gz` | 15 MiB | Compressed ARM64 kernel |
| `msm8953-xiaomi-oxygen.dtb` | 64 KiB | Backported Mi Max 2 (`oxygen`) device tree |
| `SHA256SUMS.txt` | — | SHA-256 checksums for all files |

## Flashing
### Flash combined `lk2nd` + Oniro `boot` (from Xiaomi stock fastboot)
```bash
fastboot flash boot ohos7-oniro-lk2nd-boot-oxygen.img
```
- Normal boot (Power) → automatically boots Oniro 7.0.
- Enter `lk2nd` fastboot → press Power, then hold **Volume Down** right after the Mi logo appears (1.5s window). Inside the menu, **Volume Down** cycles options and **Power** selects.
- Note: holding **Volume Down** *before* Power still enters Xiaomi stock fastboot.

### Flash repacked `vendor` (with Freedreno A506)
```bash
zstd -d vendor-oxygen.img.zst -o vendor-oxygen.img
fastboot flash cust vendor-oxygen.img
```
*(Or push `libgallium_dri-fd506.so.zst` via `hdc` directly into `/vendor/lib64/chipsetsdk/libgallium_dri.so`.)*
