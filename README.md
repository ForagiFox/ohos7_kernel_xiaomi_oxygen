# ohos7_kernel_xiaomi_oxygen

Linux `6.6.12` (close-to-mainline) kernel for **Xiaomi Mi Max 2 (`oxygen` / Qualcomm MSM8953)** adapted with core **OpenHarmony 7.0 Release** kernel features.

```txt
NGL It will unmaintained
```

## Upstream Bases
- **SoC / Mainline Base:** [`msm8953-mainline/linux`](https://github.com/msm8953-mainline/linux) branch `6.6.12/main`
- **Device Tree Backport:** `arch/arm64/boot/dts/qcom/msm8953-xiaomi-oxygen.dts` backported from `msm8953-mainline/linux` branch `7.1.3/main` (adapted to `6.6.12` DTSI labels: `lab_vreg`/`ibb_vreg`, `cdc_pdm_lines_*_act`/`sus`, `&gpu { zap-shader { ... }; }`, and `&panel`)
- **OpenHarmony Reference:** [`openharmony/kernel_linux_6.6`](https://gitcode.com/openharmony/kernel_linux_6.6) branch `OpenHarmony-7.0-Release` (`6.6.101`)

## Ported OpenHarmony 7.0 Features
- **AccessTokenID (`CONFIG_ACCESS_TOKENID`):**
  - `drivers/accesstokenid/`
  - `task_struct.{token,ftoken}` (`include/linux/sched.h`, `kernel/fork.c`, `include/linux/uidgid.h`)
  - `/proc/<pid>/tokenid` and `/proc/<pid>/task/<tid>/tokenid` (`fs/proc/base.c`)
- **Binder IPC Extensions (`CONFIG_ANDROID_BINDER_IPC`, `CONFIG_BINDER_SENDER_INFO`):**
  - `BINDER_FEATURE_SET`, `BINDER_GET_ACCESS_TOKEN`, `BINDER_GET_SENDER_INFO` (`include/uapi/linux/android/binder.h`, `drivers/android/{Kconfig,binder_internal.h,binder.c}`)
- **HCK Vendor Hooks (`CONFIG_HCK`, `CONFIG_HCK_VENDOR_HOOKS`):**
  - `drivers/hck/` and `include/linux/hck/`
- **DFX / Logging Subsystems:**
  - `drivers/staging/hilog/` (`CONFIG_HILOG`)
  - `drivers/staging/hievent/` (`CONFIG_HIEVENT`)
  - `drivers/staging/hisysevent/` (`CONFIG_HISYSEVENT`)
  - `drivers/staging/hungtask/` (`CONFIG_DFX_HUNGTASK`, `CONFIG_DFX_HUNGTASK_USER`) + `kernel/hung_task.c` hooks
  - `drivers/staging/zerohung/` (`CONFIG_DFX_ZEROHUNG`)
  - `include/dfx/`
- **OpenHarmony SELinux Classes:**
  - `hideaddr`, `jit_memory`, `ced`, `code_sign`, `xpm` (`security/selinux/include/classmap.h`)
- **Xiaomi Mi Max 2 (`oxygen`) Display Panel Compatibles:**
  - `xiaomi,oxygen-r61322-auo` (`panel-xiaomi-auo-r61322.c`)
  - `xiaomi,oxygen-r63350-tianma` (`panel-xiaomi-tianma-r63350.c`)

## Build Instructions

### Requirements (Ubuntu 24.04)
```bash
sudo apt-get install -y gcc-aarch64-linux-gnu g++-aarch64-linux-gnu \
  flex bison bc cpio device-tree-compiler lz4 zstd libelf-dev libssl-dev \
  libncurses-dev dwarves kmod rsync make
```

### Compile
```bash
chmod +x build.sh
./build.sh
```

Or manually:
```bash
make O=out ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- \
  defconfig msm8953.config ohos7_oxygen.config
make O=out ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- -j$(nproc) \
  Image.gz qcom/msm8953-xiaomi-oxygen.dtb modules
```

## Compatibility Fixes Applied (vs `6.6.12/main`)
- **`drivers/staging/hilog/hilog.c`:** Fallback to `alloc_chrdev_region()` when static major `245` returns `-EBUSY`.
- **`drivers/staging/hungtask/hungtask_base.c`:** Replaced removed `do_each_thread`/`while_each_thread` macros with `for_each_process_thread()` and `PF_FROZEN` checks with `frozen()`.
- **`drivers/staging/hungtask/hungtask_user.c`:** Replaced `PF_FROZEN` with `frozen()` and guarded `profile_event_register(PROFILE_TASK_EXIT, ...)` (removed in Linux 6.6) with `#ifdef PROFILE_TASK_EXIT`.
- **`include/linux/hck/lite_hck_code_sign.h`:** Replaced missing `linux/xpm_types.h` include with `linux/types.h` and forward declarations for `struct fsverity_info` and `struct inode`.
- **`drivers/android/binder.c`:** Added `unsigned int size = _IOC_SIZE(cmd);` in `binder_ioctl()` for OpenHarmony ioctl checks.

## QEMU Hello World Verification
Verified on `qemu-system-aarch64` (`-M virt -cpu cortex-a53 -m 512M -smp 2`) with a static ARM64 `/init` initramfs:
- Kernel boots cleanly (`Linux 6.6.12-ohos7-oxygen aarch64`).
- `/proc/self/tokenid` returns `0x0 0x0`.
- `hilog` and `bbox` (`hievent`) char devices register cleanly in `/proc/devices`.
- `/dev/access_token_id` and `/dev/bbox` nodes are created via `devtmpfs`.
- `binderfs` mounts `/dev/binderfs/{binder,hwbinder,vndbinder}`.
- `BINDER_FEATURE_SET` ioctl returns `0x5` (`ACCESS_TOKENID=1`, `SENDER_INFO=1`).
- `/sys/kernel/hungtask/enable` sysfs node is present.

## Mini Recovery (`recovery/`)
A standalone static ARM64 recovery/updater (`ohos_recovery`) is included under `recovery/`, implementing the exact **OpenHarmony 7.0 `misc` partition layout** (`UpdateMessage` = 1120 B @ offset `0`, `UpdaterPara` = 256 B @ offset `1 MiB`) from `openharmony/update_updater` (`OpenHarmony-7.0-Release`):
- `recovery/ohos_recovery.c` — double-buffered anti-aliased `/dev/fb0` GUI (HarmonyOS-style light background, `OpenHarmony` wordmark, `Volume up/down to navigate...`, rounded pill buttons: `Update mode`, `Factory reset`, `Restart`, `Power off`), `evdev` hardware key + serial keyboard navigation, `Update mode` status card (`misc` + kernel ABI), built-in shell (`t` key or CLI fallback), and `ohos.recovery.autotest=1` mode.
- `recovery/gen_font.py` & `recovery/ui_font.h` — build-time generator and embedded anti-aliased alpha font/wordmark atlas.
- `recovery/build_recovery.sh` — compiles static `/init` (`-lm`) and packs `updater-ramdisk.cpio.gz` (`304 KB`). When `KERNEL_IMAGE` (and optional `DTB_IMAGE`) are provided, it appends the DTB and packs `ohos7-recovery-oxygen.img` using `mk_bootimg.py`.
- `recovery/mk_bootimg.py` — dependency-free Android boot image v0 packer (`base=0x80000000`, `pagesize=2048`).
- `recovery/mk_misc_img.py` — generates a 2 MiB raw OpenHarmony 7.0 `misc.img` for testing.

```bash
# Build recovery ramdisk (304 KB) + Android boot image for lk2nd
OUT_DIR=recovery/out \
KERNEL_IMAGE=out/arch/arm64/boot/Image.gz \
DTB_IMAGE=out/arch/arm64/boot/dts/qcom/msm8953-xiaomi-oxygen.dtb \
  ./recovery/build_recovery.sh

# Test safely in RAM on Mi Max 2 (requires unlocked bootloader + lk2nd)
fastboot boot recovery/out/ohos7-recovery-oxygen.img

# Generate test misc.img and verify in QEMU ARM64
python3 recovery/mk_misc_img.py recovery/out/misc.img
qemu-system-aarch64 -M virt -cpu cortex-a53 -m 512M -smp 2 -nographic -no-reboot \
  -kernel out/arch/arm64/boot/Image.gz \
  -initrd recovery/out/updater-ramdisk.cpio.gz \
  -drive if=none,id=misc,file=recovery/out/misc.img,format=raw \
  -device virtio-blk-device,drive=misc \
  -append "console=ttyAMA0 rdinit=/init loglevel=3 selinux=0 ohos.misc=/dev/vda"
```

## Boot & Status Notes
- **`lk2nd` is required** as a secondary bootloader on Xiaomi Mi Max 2 (`oxygen`) so the mainline kernel receives the proper LCD panel compatible (`xiaomi,oxygen-r61322-auo` or `xiaomi,oxygen-r63350-tianma`).
- **Scope:** This repository provides the Linux `6.6` kernel foundation with OpenHarmony 7.0 core kernel ABIs. Full OpenHarmony 7.0 bring-up additionally requires:
  - OpenHarmony userspace & board/SoC configs (`device/soc/qualcomm/msm8953`, `device/board/xiaomi/oxygen`, `vendor/xiaomi/oxygen`).
  - Optional HDF core drivers (`drivers_hdf_core` / `CONFIG_DRIVERS_HDF*`), Hyperhold/ZSwapd, Blackbox, and Epfs if needed by your product config.
  - Firmware blobs (`qcom/msm8953/xiaomi/oxygen/a506_zap.mdt`, `WCNSS_qcom_wlan_nv.bin`, ADSP/modem firmware).
  - Out-of-tree camera/flash/modem drivers as referenced in community mainline ports.
