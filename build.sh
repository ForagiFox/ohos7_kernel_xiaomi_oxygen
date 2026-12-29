#!/usr/bin/env bash
set -euo pipefail

ARCH="${ARCH:-arm64}"
CROSS_COMPILE="${CROSS_COMPILE:-aarch64-linux-gnu-}"
OUT_DIR="${OUT_DIR:-out}"
JOBS="${JOBS:-$(nproc)}"

echo "==> Configuring kernel (defconfig + msm8953.config + ohos7_oxygen.config)"
make O="$OUT_DIR" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" \
  defconfig msm8953.config ohos7_oxygen.config

echo "==> Building Image.gz, msm8953-xiaomi-oxygen.dtb, and modules (-j$JOBS)"
make O="$OUT_DIR" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" -j"$JOBS" \
  Image.gz qcom/msm8953-xiaomi-oxygen.dtb modules

echo "==> Build outputs:"
ls -lh \
  "$OUT_DIR/arch/arm64/boot/Image.gz" \
  "$OUT_DIR/arch/arm64/boot/dts/qcom/msm8953-xiaomi-oxygen.dtb"
