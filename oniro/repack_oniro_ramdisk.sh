#!/usr/bin/env bash
set -euo pipefail

# Inject Mi Max 2 (oxygen) GPU & WCNSS firmware into an Oniro cpio.gz ramdisk (ramdisk.img or updater.img)
# so built-in DRM/MSM can load a506_zap/a530 firmware even before /vendor is mounted.
# Usage: ./repack_oniro_ramdisk.sh <in-ramdisk.img> <oxygen-firmware-ucm.tar.gz> <out-ramdisk.img>

IN_RD="${1:?Usage: $0 <in-ramdisk.img> <oxygen-firmware-ucm.tar.gz> <out-ramdisk.img>}"
BUNDLE="${2:?Usage: $0 <in-ramdisk.img> <oxygen-firmware-ucm.tar.gz> <out-ramdisk.img>}"
OUT_RD="${3:?Usage: $0 <in-ramdisk.img> <oxygen-firmware-ucm.tar.gz> <out-ramdisk.img>}"

WORK="$(mktemp -d)"
FW_STAGE="$(mktemp -d)"
trap 'rm -rf "$WORK" "$FW_STAGE"' EXIT

mkdir -p "$(dirname "$OUT_RD")"

echo "==> Extracting $IN_RD"
gzip -dc "$IN_RD" | cpio -D "$WORK" -idmu --quiet

echo "==> Extracting GPU/WCNSS firmware from $BUNDLE"
tar -xzf "$BUNDLE" -C "$FW_STAGE" ./firmware

mkdir -p "$WORK/lib/firmware/qcom/msm8953/xiaomi/oxygen" "$WORK/lib/firmware/qcom"
cp -a "$FW_STAGE/firmware/qcom/msm8953/xiaomi/oxygen/." "$WORK/lib/firmware/qcom/msm8953/xiaomi/oxygen/"
cp -a "$FW_STAGE/firmware/qcom/a530_"*.fw "$WORK/lib/firmware/qcom/" 2>/dev/null || true
cp -a "$FW_STAGE/firmware/a530_"*.fw "$WORK/lib/firmware/" 2>/dev/null || true

echo "==> Repacking $OUT_RD"
find "$WORK" -mindepth 1 -printf "%P\n" | sort | \
    cpio -D "$WORK" -H newc -o --quiet | \
    gzip -9 > "$OUT_RD"

ls -lh "$IN_RD" "$OUT_RD"
