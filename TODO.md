# Xiaomi Mi Max 2 (`oxygen` / MSM8953) — OpenHarmony 7.0 / Oniro `v7.0.7` TODO

Status as of `main` (kernel `6.6.12-ohos7-oxygen`).

## Done (verified on real Mi Max 2 hardware)
- [x] Linux `6.6.12` close-to-mainline kernel with OpenHarmony 7.0 core ABIs (`ACCESS_TOKENID`, `HILOG`, `HIEVENT`, `HISYSEVENT`, `HUNGTASK`, `ZEROHUNG`, `BINDER_SENDER_INFO`, `ASHMEM`, `HMDFS_FS`, `DMABUF_HEAPS`)
- [x] Full Oniro `v7.0.7` boot to Lockscreen, Home Screen, and Settings → About (`1920 × 1080`, `4 GB`)
- [x] Touchscreen (`ft5406` / evdev bridge)
- [x] USB `hdc` root shell (`12d1:5000`, `oxygen-ohos7`) via `qcom-smbchg` + `dwc3-qcom` + `configfs` `ffs.hdc`
- [x] `zram0` swap (`1 GiB`)
- [x] **Graphics / GPU hardware acceleration — Adreno A506 (`FD506`)**
  - Clean Mesa `25.0.7` Freedreno build (`oniro/mesa-patches/freedreno-a506-ohos7.patch`):
    1. `fd5_emit.c`: preserve A506 `RB_DBG_ECO_CNTL = 0x00100200` and `VPC_DBG_ECO_CNTL = 0x00800400`
    2. `glsl_parser_extras.cpp`: allow `#version 320 es` shaders on GLES `3.1` contexts (fixes black screen from `CompThread_0` & `RSUniRenderThre` shader compile failures)
  - Verified smooth on real Mi Max 2; repacked into `vendor-oxygen.img.zst` on `file-upload`
- [x] Combined `lk2nd` + Oniro `boot` image (`ohos7-oniro-lk2nd-boot-oxygen.img` on `file-upload`) with 1.5s **Volume Down** fastboot poll window (no Volume Up needed)
- [x] **Display brightness control:** exposed DRM connector property `"brightness"` (`0..255`) in `drivers/gpu/drm/msm/dsi/dsi_manager.c` backed by `pmi8950_wled` (`0..4095`); verified end-to-end via `power-shell display -s` and real UI slider
- [x] **UI & icon scaling (DPI):** updated `/vendor/etc/window/resources/display_manager_config.xml` `<dpi>360</dpi>` (`VirtualPixelRatio: 2.25`, `480×853` vp, matching Mi Max 2 physical `343` dpi); verified on real device
- [x] **Power button backlight off:** patched `DrmDisplay::SetDisplayPowerStatus()` in `libdisplay_composer_vendor.z.so` (`oniro/patch_composer_power.py`) to save brightness and call `SetBrightness(0)` on screen off (restoring on wake), plus added `PM` suspend/resume callbacks in `drivers/video/backlight/qcom-wled.c` (`brightness=0 actual=0` verified on real device)

## Next / Pending
- [ ] **Real `s2idle` auto-sleep:** short Power press turns off display & backlight (`INACTIVE`), but does not enter `s2idle` yet (`SystemAutoSleepTime` is `-1` in `power_mode_config.xml`, `power_suspend.json` has `action: 0`)
- [ ] **Wi-Fi (`wcn36xx`):** cannot toggle on yet (check kernel config, `qcom_wcnss_pil`/firmware, `wpa_supplicant`, HDI)
- [ ] **Bluetooth:** cannot toggle on yet (check `bt_qca`/SMD/HCI/firmware/HDI)
- [ ] **Physical & capacitive keys:** capacitive Recents/Home/Back (`ft5406` firmware), Volume Up/Down (`gpio-keys`/`pm8941_resin`), Power short press behavior
- [ ] **Battery indicator stuck at 100%?** Check `/sys/class/power_supply/*` fuel gauge vs OHOS `BatteryService` (verify if real % is reported or mocked at 100%)
- [ ] **USB `hdc` reconnect bug:** after unplugging and replugging the USB cable, the Mi Max 2 stops re-enumerating (`12d1:5000`) / reconnecting `hdc` until reboot (check `dwc3-qcom` / `qcom-smbchg` extcon role switch, `hdcd`, and `oxygen_preinit.c` UDC rebind)
- [ ] **Cleanup:** persist USB `hdc` params (`hardware_emulator.para`), `<dpi>360</dpi>`, and patched `libdisplay_composer_vendor.z.so` in `vendor-oxygen.img.zst`; optional quiet kernel console once bring-up stabilizes

## Deferred (waiting on mainline drivers)
- [ ] **Audio / Sensors / Modem:** deferred until mainline MSM8953 drivers/support are ready
