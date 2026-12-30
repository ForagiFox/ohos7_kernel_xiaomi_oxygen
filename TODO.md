# Xiaomi Mi Max 2 (`oxygen` / MSM8953) — OpenHarmony 7.0 / Oniro `v7.0.7` TODO

Status as of `file-upload` `962268646` (kernel `6.6.12-ohos7-oxygen`).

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

## Next / Pending
- [ ] **Power button backlight off:** pressing Power turns off UI/blanking, but LCD backlight stays on (`bl_power` / `drm_connector` / `qpnp-wled` / `display_composer_vdi_impl`)
- [ ] **Brightness control:** `SetDisplayBacklight` fails (`[SetBrightness@drm_connector.cpp:116] the prop id of brightness is invalid`, `ec=-5`)
- [ ] **UI & icon scaling (DPI):** `persist.window.screen.dpi` is currently `160` (icons/UI too small on 6.44" `1080×1920`)
- [ ] **Wi-Fi (`wcn36xx`):** cannot toggle on yet (check driver/firmware/HDI/wpa_supplicant)
- [ ] **Bluetooth:** cannot toggle on yet (check HCI/firmware/HDI)
- [ ] **Physical & capacitive keys:** capacitive Recents/Home/Back (`ft5406` firmware), Volume Up/Down (`gpio-keys`/`pm8941_resin`), Power short press (long press works)
- [ ] **Audio / Sensors / Modem:** validate `alsa_paths.json` / `msm8953-wcd` audio and other peripherals
- [ ] **Cleanup:** persist USB `hdc` params (`hardware_emulator.para`) in `vendor.img` & optional quiet kernel console once bring-up stabilizes
