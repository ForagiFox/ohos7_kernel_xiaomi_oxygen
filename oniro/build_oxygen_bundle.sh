#!/usr/bin/env bash
set -euo pipefail

# Build oxygen-firmware-ucm.tar.gz for Oniro 7.0 on Xiaomi Mi Max 2 (oxygen)
# Usage: ./build_oxygen_bundle.sh <fw-oxygen-dir> <alsa-ucm-dir> [out-tar-gz]

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FW_DIR="${1:?Usage: $0 <fw-oxygen-dir> <alsa-ucm-dir> [out.tar.gz]}"
UCM_DIR="${2:?Usage: $0 <fw-oxygen-dir> <alsa-ucm-dir> [out.tar.gz]}"
OUT_TAR="${3:-$SCRIPT_DIR/out/oxygen-firmware-ucm.tar.gz}"

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

mkdir -p "$(dirname "$OUT_TAR")"

# 1. Copy oxygen overlay (etc/hdfconfig, etc/audio, etc/init*, etc/param, etc/fstab.emulator)
cp -a "$SCRIPT_DIR/oxygen-overlay/." "$STAGE/"

# 2. Copy firmware files into both standard qcom/msm8953/xiaomi/oxygen/ and flat firmware/ paths
mkdir -p "$STAGE/firmware/qcom/msm8953/xiaomi/oxygen" \
         "$STAGE/firmware/qcom" \
         "$STAGE/firmware"

for f in a506_zap.b00 a506_zap.b01 a506_zap.b02 a506_zap.mdt \
         WCNSS_qcom_cfg.ini WCNSS_qcom_wlan_nv.bin; do
    if [[ -f "$FW_DIR/$f" ]]; then
        cp -L "$FW_DIR/$f" "$STAGE/firmware/qcom/msm8953/xiaomi/oxygen/$f"
    fi
done

for f in a530_pfp.fw a530_pm4.fw; do
    if [[ -f "$FW_DIR/$f" ]]; then
        cp -L "$FW_DIR/$f" "$STAGE/firmware/qcom/$f"
        cp -L "$FW_DIR/$f" "$STAGE/firmware/$f"
    fi
done

for f in "$FW_DIR"/cpp_firmware_*.fw; do
    [[ -f "$f" ]] && cp -L "$f" "$STAGE/firmware/"
done

# Note: WCNSS_wlan_dictionary.dat in upstream repo is a symlink to /mnt/vendor/persist/
# Skip broken symlink so tar/debugfs stays clean.

# 3. Copy ALSA UCM2 configs for Xiaomi Mi Max 2 (oxygen) & msm8953-wcd codec
UCM_DST="$STAGE/etc/audio/alsa/share/alsa/ucm2"
mkdir -p "$UCM_DST/Xiaomi" "$UCM_DST/conf.d" "$UCM_DST/codecs"
cp -a "$UCM_DIR/ucm2/Xiaomi/oxygen" "$UCM_DST/Xiaomi/"
cp -a "$UCM_DIR/ucm2/conf.d/xiaomi-oxygen" "$UCM_DST/conf.d/"
cp -a "$UCM_DIR/ucm2/codecs/msm8953-wcd" "$UCM_DST/codecs/"

tar -C "$STAGE" -czf "$OUT_TAR" .
ls -lh "$OUT_TAR"
echo "==> Built $OUT_TAR"
