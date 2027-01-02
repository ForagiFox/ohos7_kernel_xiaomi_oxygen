# Xiaomi Mi Max 2 (`oxygen` / MSM8953) — OpenHarmony 7.0 / Oniro `v7.0.7` TODO

Status as of `main` (kernel `6.6.12-ohos7-oxygen`).

## Done (verified on real Mi Max 2 hardware)
- [x] Linux `6.6.12` close-to-mainline kernel with OpenHarmony 7.0 core ABIs (`ACCESS_TOKENID`, `HILOG`, `HIEVENT`, `HISYSEVENT`, `HUNGTASK`, `ZEROHUNG`, `BINDER_SENDER_INFO`, `ASHMEM`, `HMDFS_FS`, `DMABUF_HEAPS`)
- [x] Full Oniro `v7.0.7` boot to Lockscreen, Home Screen, and Settings → About (`1920 × 1080`, `4 GB`)
- [x] Touchscreen (`ft5406` / evdev bridge)
- [x] USB `hdc` root shell (`12d1:5000`, `oxygen-ohos7`) via `qcom-smbchg` + `dwc3-qcom` + `configfs` `ffs.hdc`
- [x] `zram0` swap (`1 GiB`)
- [x] **Graphics / GPU hardware acceleration — Adreno A506 (`FD506`)**
  - Clean Mesa `25.0.7` Freedreno build (`oniro/mesa-patches/freedreno-a506-ohos7.patch`)
  - Verified smooth on real Mi Max 2; repacked into `vendor-oxygen.img.zst` on `file-upload`
- [x] Combined `lk2nd` + Oniro `boot` image (`ohos7-oniro-lk2nd-boot-oxygen.img` on `file-upload`) with 1.5s **Volume Down** fastboot poll window (no Volume Up needed)
- [x] **Display brightness control:** DRM connector property `"brightness"` (`0..255`) in `drivers/gpu/drm/msm/dsi/dsi_manager.c` backed by `pmi8950_wled` (`0..4095`)
- [x] **UI & icon scaling (DPI):** `<dpi>360</dpi>` in `/vendor/etc/window/resources/display_manager_config.xml` (`VirtualPixelRatio: 2.25`, `480×853` vp)
- [x] **Power button backlight off:** patched `DrmDisplay::SetDisplayPowerStatus()` (`oniro/patch_composer_power.py`) + `PM` suspend/resume in `drivers/video/backlight/qcom-wled.c` (`brightness=0 actual=0`)
- [x] **Wi-Fi (`wcn36xx`):** built-in `QCOM_WCNSS_PIL`, `QRTR`, `QRTR_SMD`, `CFG80211`, `MAC80211`, `WCN36XX` + `wcnss.{mdt,b*}` from `modem` partition in `/vendor/firmware/`; auto-boots via `firmware_class.path=/vendor/firmware` + `start_wcnss_remoteproc()` in `oniro/oxygen_preinit.c`; verified auto-connect (`192.168.1.25`), `ping 1.1.1.1` (3/3, 0% loss), `ping example.com` (2/2, 0% loss)
- [x] **Bluetooth (`btqcomsmd` / `hci0`):** kernel `hci0` + `rfkill0` auto-live; `oniro/libbt_vendor_oxygen.c` shim with H4 reassembly pump + async `BT_OP_INIT` callback (`100ms`) keeps `bluetooth_service` alive past the 5s `HciOnHDIInitedTimerTimeout` watchdog (Classic+BLE discovery verified)
- [x] **Battery indicator (`qcom_fg`):** renamed `power_supply` from `qcom-battery` to `battery` and exposed `POWER_SUPPLY_PROP_PRESENT = 1` in `drivers/power/supply/qcom_fg.c`; verified live in OHOS `BatteryService` (`capacity: 99`, `voltage: 4323552`, `nowCurrent: 140837`, `temperature: 335`, `present: 1`, `technology: Li-ion`, `pluggedType: 2`)
- [x] **Physical & capacitive keys (`edt-ft5x06.c`):** mapped `y > max_y` (`2000`) touches on `xiaomi,oxygen` to `KEY_MENU` (`x<360`), `KEY_HOMEPAGE` (`360<=x<720`), and `KEY_BACK` (`x>=720`) in `drivers/input/touchscreen/edt-ft5x06.c`; verified Home, Back, Power, and Volume Down working on hardware (Recents left key emits `KEY_MENU`, not bound to Overview by default in OHOS 7.0 SceneBoard)
- [x] **Hardware video decoding (Venus) & subsystem auto-boot (`nura-drivers` phase 1):**
  - Built-in `MEDIA_SUPPORT`, `V4L2_MEM2MEM_DEV`, `VIDEO_QCOM_VENUS`, `QCOM_Q6V5_PAS`, `QCOM_Q6V5_MSS`, `QCOM_FASTRPC`, `LEDS_AW2013` in `arch/arm64/configs/ohos7_oxygen.config` (`6.6.12` already sends `0xdeadb000` EOS and accepts truncated last capability)
  - Copied `venus.*`, `adsp.*`, `modem.*`, `mba.mbn` from modem partition (`/dev/block/mmcblk0p55`) to `/vendor/firmware/`
  - Updated `oniro/oxygen_preinit.c` to start WCNSS (`a204000.remoteproc`) and ADSP (`c200000.remoteproc`) by name (fixing `remoteproc0` shift) and auto-bind `1d00000.venus`
  - Applied `nura-drivers` patches: `dw9768` (`dongwoon,dw9763`), `leds-aw2013` (no writes while off), and `camss` MSM8953 (`200/266.67 MHz` CSIPHY timer only)
  - Verified on boot: `wlan0`, `hci0`, `ADSP` (`running`), `Venus` (`/dev/video0`, `/dev/video1`), `white:indicator` (`aw2013`) all live; Modem (`4080000.remoteproc`) verified bootable live
- [x] **Audio kernel, FastRPC & speaker bring-up (`nura-drivers` phase 2 — `tas2560` + `qdsp6` + `hexagonrpcd`):**
  - Ported `sound/soc/codecs/tas2560.c` (using `mutex_init()` for Linux `6.6.12`) and wired `SND_SOC_TAS2560` into Kconfig/Makefile
  - Added `speaker_amp@4c` (reset GPIO 20), `earpiece_amp@4f` (reset GPIO 127), `quinary-mi2s` RX/TX DAI links, `tlmm_pri_ws_default` (`gpio92` / `pri_mi2s_ws` Word Select clock), and `fastrpc` (`adsp`) node in `arch/arm64/boot/dts/qcom/msm8953-xiaomi-oxygen.dts`
  - Built-in `QCOM_APR`, `SND_SOC_APQ8016_SBC`, `SND_SOC_QDSP6`, `SND_SOC_QDSP6_Q6VOICE`, `SND_SOC_MSM8916_WCD_ANALOG/DIGITAL`, `SND_SOC_TAS2560`
  - Cross-compiled static `linux-msm/hexagonrpc` (`hexagonrpcd`) to `/vendor/bin/hexagonrpcd` and auto-launched it from `oniro/oxygen_preinit.c` as soon as `/dev/fastrpc-adsp` appears on ADSP boot
  - Updated live `/vendor/etc/hdfconfig/alsa_paths.json` Speaker routes from generic WCD (`PRI_MI2S_RX` / `SPK DAC Switch`) to TAS2560 (`QUIN_MI2S_RX` + `Speaker Amp*` / `Earpiece Amp*`)
  - Updated `/vendor/etc/audio/audio_policy_config.xml` (`primary_output` → `48000 Hz`, `bufferSize="4096"`)
  - Patched `/vendor/lib64/libaudio_render_adapter.z.so` (`PCM Playback Switch` → `Speaker Amp Switch`, `Master Playback Volume` → `RX1 Digital Volume`, `Master Playback Switch` → `Speaker Amp Switch`) to fix `RenderInitImpl` fd leak (`EBUSY`) and `RenderStartImpl` `-1` failure
  - Reproducible patches & configs saved in `oniro/audio-patches/` (`patch_audio_render_adapter.py`, `alsa_paths.json`, `audio_policy_config.xml`, `README.md`)
  - **Verified on real hardware:** `aplay -D hw:0,2 /data/local/tmp/test440.wav` and YouTube (*Bad Apple!!*) in Oniro Browser both play cleanly through the Mi Max 2 loudspeaker with working volume control (even without `tas2560_aac.bin`)

## Next / Pending
- [x] **Real `s2idle` auto-sleep (`44cc82dcf`):**
  - Enabled `"action": 1` in `/vendor/etc/power_config/power_suspend.json` (`oniro/oxygen-overlay/etc/power_config/power_suspend.json`) so `powermgr` enters `State: SLEEP` and invokes kernel `s2idle`
  - Fixed `mdp5_pipe_release()` (`drivers/gpu/drm/msm/disp/mdp5/mdp5_pipe.c`) returning `-EINVAL` (`-22`) during `msm_pm_prepare()` — `failed_prepare` dropped to **`0`** and userspace freeze completed in `4ms`
  - Note: while plugged into USB, `battery` and `qcom-smbchg-usb` wakeup sources (`wakeup_count=3`) trigger `-EBUSY` (`-16`); `pwrkey` and `resin` both have `wakeup=enabled`
- [x] **Recents key binding (`cf126d9c8`, `6c637c9ad`):** mapped left capacitive button (`x < 360`) in `drivers/input/touchscreen/edt-ft5x06.c` to `KEY_LEFTMETA` + `KEY_TAB` (`Meta + Tab` / `2076 + 2049`); verified opening OHOS 7.0 SceneBoard **Recents / Overview** on real hardware
- [x] **USB `hdc` reconnect bug & charging fix (`2a21b44bd`, `6ed48ffc7`):**
  - Wired `usbin-uv` and `usbin-ov` IRQs to `smbchg_handle_usb_source_detect()` and enabled USB charge path for `SDP` in `drivers/power/supply/qcom-smbchg.c`
  - Raised `constant-charge-current-max-microamp` from `1000000` to `2000000` (2 A) in `arch/arm64/boot/dts/qcom/msm8953-xiaomi-oxygen.dts`
  - Added `oniro/oxygen-overlay/etc/init/oxygen_usb.cfg` (`/vendor/etc/init/oxygen_usb.cfg`) setting `sys.usb.controller=7000000.usb` and `sys.usb.configfs=1` at `init` so `init.usb.configfs.cfg` rebinds `/config/usb_gadget/g1/UDC` on replug
  - **Verified on real hardware:** charging indicator and `hdc` (`12d1:5000`) both reconnect reliably on every unplug/replug
- [ ] **Audio optional polish:** test headphones, mic, and earpiece-only call route; optionally add `tas2560_aac.bin` tuning file
- [x] **Modem remoteproc + `rmtfs` auto-start:**
  - Enabled built-in `CONFIG_QCOM_RMTFS_MEM=y` (`/dev/qcom_rmtfs_mem1`) in `arch/arm64/configs/ohos7_oxygen.config`
  - Cross-compiled static `linux-msm/rmtfs` (`-DANDROID` pure sysfs, no `libudev`) to `/vendor/bin/rmtfs`
  - Added `start_rmtfs()` (waiting for `/dev/qcom_rmtfs_mem1` and `/dev/block/by-name/{modemst1,modemst2,fsg,fsc}`) + `start_remoteproc_by_name("4080000.remoteproc", ...)` in `oniro/oxygen_preinit.c`
  - **Verified on boot:** `rmtfs` (PID 199) and `hexagonrpcd` (PID 202) auto-launch, all 4 EFS partitions open `(0:0)`, and **zero `dog.c:1526` watchdog crashes**
- [x] **Modem QMI-to-AT bridge (`oniro/qmi_at_bridge.c`):**
  - Cross-compiled static zero-dep `qmi_at_bridge` talking raw QMI-over-QRTR (`DMS`, `UIM`, `NAS`, `VOICE`, `WMS`, `WDS`) and serving a PTY at `/dev/ttyUSB0` for `libril_vendor.z.so`
  - Supports `IMEI`, `IMEISV`, `MEID`, `MFR`, `MODEL`, `REV`, SIM status (`CPIN?`), real `IMSI`/`ICCID` (`AT+CIMI`, `AT+CRSM` `176`/`192`), signal/reg (`CSQ`/`HCSQ`/`CREG`/`CGREG`/`CEREG` mode 2 with `TAC`/`CELL_ID`/`ACT`, compound `COPS=3,0;...`, `^SYSINFOEX`), voice (`ATD;`/`ATA`/`ATH`/`CHLD`/`CLCC`), SMS PDU send (`AT+CMGS=`), and data (`AT+CGDCONT`/`AT^NDISDUP`/`AT^DHCP?`/`AT+CGACT?`)
  - Auto-activates USIM provisioning session (`QMI_UIM_CHANGE_PROV_SESSION=0x0038`) and brings modem `ONLINE` (`QMI_DMS_SET_OP_MODE=0x002E`)
  - Auto-launched from `oniro/oxygen_preinit.c` (`start_qmi_at_bridge()`) after `4080000.remoteproc` starts
  - **Verified on real hardware:** `qmi_at_bridge --probe` reads real `IMEI`, `IMEISV`, `MEID`, `IMSI=510102890248438`, `ICCID=8962100828902484381`, `OPERATOR=Telkomsel`, `REG_STATE=1` (home), `RAT=8` (LTE), `RSSI_DBM=-54`, `TAC=0x179F`, `CELL_ID=0x0358CC18`; OHOS `SYS_UI` reports `hasSimCard0: true`, `RilVendor` parses `^SYSINFOEX`, `^HCSQ`, and `+COPS` (`Telkomsel` / `51010`) with `err = 0`, and `TelephonySubsystem` reports **`RadioInfo::ProcessGetImei get imei success slotId:0`**
- [ ] **Modem live SMS/Call/Data testing:** SIM is registered on Telkomsel LTE and `CONFIG_RMNET=y` + `CONFIG_QCOM_IPA=y` are now built-in and flashed; next steps are fixing OHOS `SimFile` `IMSI is null` notification timing and testing Voice/SMS/Data
- [x] **Camera kernel bring-up (`IMX386` rear 12MP, `S5K5E8` front 5MP, `DW9763` AF, `CAMSS`):**
  - Ported `drivers/media/i2c/imx386/` and `drivers/media/i2c/s5k5e8/` to Linux `6.6.12` (`init_cfg`, `v4l2_subdev_get_pad_*`, `pm_runtime_get_if_active`, `compat_link_freq_to_bitmap`) and enabled built-in `CAMSS`, `CCI`, `DW9768`, `IMX386`, `S5K5E8`
  - Added `pinctrl-names = "default";` to `&cci` so `gpio26/27/29/30/31/32` mux to `cam_mclk`/`cci_i2c` (fixed `-110` queue 0 timeout)
  - **Verified on real hardware:** `/dev/media0` (`Qualcomm Camera Subsystem`), `imx386 0-0010` (`v4l-subdev19`), `s5k5e8 0-002d` (`v4l-subdev18`), `dw9768 0-000c` (`v4l-subdev20`), `/dev/video0..video7` (`msm_vfe*`), and `/dev/video8..video9` (Venus) all live
- [ ] **Camera optional / userspace:** add `leds-qcom-pmi8950-torch.c` (rear dual-tone LED torch) and OHOS `camera_host` / V4L2 media-controller pipeline integration
- [x] **Repacked images (live snapshot):**
  - `ohos7-oniro-lk2nd-boot-oxygen.img` (`20,357,120` bytes, SHA-256 `9f7643dc414fd1c2e3c79adab668575c403fa8ae0f3944a27e9bfbac7e8f090f`) with quiet bootlogo cmdline (`quiet loglevel=0 vt.global_cursor_default=0 fbcon=map:99`), `CONFIG_RMNET=y`, `CONFIG_QCOM_IPA=y`, `qcom-smbchg` `usbin-uv`/`usbin-ov` IRQ + SDP enable fix, 2A max charge current, `edt-ft5x06` Recents `Meta+Tab` mapping, and `mdp5_pipe_release` `s2idle` fix; flashed & readback-verified to `/dev/block/mmcblk0p59`
  - `vendor-oxygen.img.zst` (`71.0 MiB`, SHA-256 `2cba365ba0954bc357d3fea1de26f1d6474cf5194c7fc460ac22bf4e33751494`) snapshotted from live `/dev/block/mmcblk0p64` containing all verified patches (`hexagonrpcd`, `rmtfs`, `qmi_at_bridge`, `libgallium_dri.so`, `libaudio_render_adapter.z.so`, `libbt_vendor.z.so`, `libdisplay_composer_vendor.z.so`, `alsa_paths.json`, `audio_policy_config.xml`, `oxygen_audio_init.sh`, `oxygen_audio.cfg`, `oxygen_usb.cfg`, `power_suspend.json`, `display_manager_config.xml`, and `wcnss`/`venus`/`adsp`/`modem` firmware)

## Deferred (waiting on mainline drivers)
- [ ] **Sensors:** deferred until mainline MSM8953 support is ready
