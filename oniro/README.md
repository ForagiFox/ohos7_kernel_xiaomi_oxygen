# Oniro 7.0 (`v7.0.7`) Adaptation for Xiaomi Mi Max 2 (`oxygen` / MSM8953)

Scripts and config overlays to adapt prebuilt **Oniro Emulator ARM64 (`v7.0.7`, OpenHarmony-7.0-Release)** images for **Xiaomi Mi Max 2 (`oxygen`)** **without** rebuilding OpenHarmony userspace from scratch.

## Sources
- Prebuilt userspace: [`eclipse-oniro4openharmony/device_board_oniro` `v7.0.7`](https://github.com/eclipse-oniro4openharmony/device_board_oniro/releases/tag/v7.0.7) (`oniro_emulator_arm64.zip`)
- Firmware blobs: [`KnoyanMitsu/firmware-xiaomi-oxygen`](https://github.com/KnoyanMitsu/firmware-xiaomi-oxygen)
- ALSA UCM2 configs: [`msm8953-mainline/alsa-ucm-conf`](https://github.com/msm8953-mainline/alsa-ucm-conf) (`ucm2/Xiaomi/oxygen`, `ucm2/conf.d/xiaomi-oxygen`, `ucm2/codecs/msm8953-wcd`)

## What's Inside
- `oxygen-overlay/`
  - `etc/hdfconfig/alsa_adapter.json` — switched from `AudioPCI` to `xiaomi-oxygen`
  - `etc/hdfconfig/alsa_paths.json` — mapped to `msm8953-wcd` mixer controls from `alsa-ucm-conf`
  - `etc/init.emulator.cfg` — removed QEMU-specific `hisi_inno_phy` & hardcoded `resize2fs /dev/block/vdd`; kept `/dev/dri/card0`, `/dev/ion`, `/dev/ashmem`, `zram0`, `hungtask`
  - `etc/fstab.emulator` — Mi Max 2 eMMC `/data` (`/dev/block/mmcblk0p66`; verified map: `misc=p43`, `cust/vendor=p64`, `system=p65`, `userdata=p66`)
  - `etc/param/hardware_emulator.para` — enables USB HDC (`persist.hdc.mode=usb`, `persist.hdc.mode.usb=enable`) alongside TCP HDC
  - `etc/param/product_emulator.para` — product identity (`Oniro 7.0 (Mi Max 2)`)
  - `etc/init/emulator_{modem,touch,wifi}.cfg` — stubbed out fake QEMU daemons
- `build_oxygen_bundle.sh` — packs `oxygen-firmware-ucm.tar.gz` (overlay + firmware + UCM2)
- `patch_oniro_vendor.sh` — rootless `debugfs` injector into Oniro's `vendor.img` + `e2fsck -fn` check
- `repack_oniro_ramdisk.sh` — injects `a506_zap.*`, `a530_*`, and `WCNSS_qcom_*` firmware into `ramdisk.img` or `updater.img` so built-in `CONFIG_DRM_MSM=y` finds Adreno A506 firmware before `/vendor` is mounted

## Patching Your Own `oniro_emulator_arm64.zip`
```bash
# 1. Unzip oniro_emulator_arm64.zip -> images/{system.img,vendor.img,ramdisk.img,updater.img}
# 2. Patch vendor.img (rootless, requires e2fsprogs debugfs + e2fsck):
./oniro/patch_oniro_vendor.sh images/vendor.img oxygen-firmware-ucm.tar.gz vendor-oxygen.img

# 3. Repack ramdisk.img / updater.img with oxygen GPU & WCNSS firmware:
./oniro/repack_oniro_ramdisk.sh images/ramdisk.img oxygen-firmware-ucm.tar.gz ramdisk-oxygen.img
./oniro/repack_oniro_ramdisk.sh images/updater.img oxygen-firmware-ucm.tar.gz updater-oxygen.img
```

> **Note:** Oniro's `system.img` uses ~1.73 GiB inside a 3.0 GiB ext4 image, and `vendor.img` uses ~165 MiB inside a 500 MiB ext4 image (~335 MiB free). `WCNSS_wlan_dictionary.dat` is omitted because upstream stores it as a dangling symlink to `/mnt/vendor/persist/WCNSS_wlan_dictionary.dat`.
>
> **Known remaining gaps for full daily-driver bring-up:**
> - Kernel **does** include `ACCESS_TOKENID` (+ quiet foreign ioctl patch), `HILOG`, `HIEVENT`, `HISYSEVENT`, `HUNGTASK`, `ZEROHUNG`, `BINDER_SENDER_INFO`, `ASHMEM`, `HMDFS_FS`, `DMABUF_HEAPS`, `DRM_MSM=y`, and `oxygen` panel drivers `=y`.
> - Kernel does **not** yet include full out-of-tree `openharmony/drivers_hdf_core` (`CONFIG_DRIVERS_HDF=y`) — HDF userspace services expecting `/dev/hdf_*` kernel nodes may log warnings or need KHDF porting next.
> - Audio (`alsa_paths.json`), Wi-Fi (`wcn36xx`), Bluetooth, touchscreen (`ft5406_ts`), and sensors (`sensor-config` lacks `oxygen`) still need hardware bring-up validation.
