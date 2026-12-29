#!/usr/bin/env bash
set -euo pipefail

# Inject oxygen-firmware-ucm.tar.gz into a copy of Oniro's vendor.img using debugfs (no root needed).
# Usage: ./patch_oniro_vendor.sh <input-vendor.img> <oxygen-firmware-ucm.tar.gz> <output-vendor.img>

IN_IMG="${1:?Usage: $0 <input-vendor.img> <oxygen-firmware-ucm.tar.gz> <output-vendor.img>}"
BUNDLE="${2:?Usage: $0 <input-vendor.img> <oxygen-firmware-ucm.tar.gz> <output-vendor.img>}"
OUT_IMG="${3:?Usage: $0 <input-vendor.img> <oxygen-firmware-ucm.tar.gz> <output-vendor.img>}"

DEBUGFS="$(command -v debugfs || echo /sbin/debugfs)"
E2FSCK="$(command -v e2fsck || echo /sbin/e2fsck)"

STAGE="$(mktemp -d)"
CMDFILE="$(mktemp)"
trap 'rm -rf "$STAGE" "$CMDFILE"' EXIT

echo "==> Extracting bundle $BUNDLE"
tar -xzf "$BUNDLE" -C "$STAGE"

echo "==> Copying $IN_IMG -> $OUT_IMG"
mkdir -p "$(dirname "$OUT_IMG")"
cp --sparse=auto "$IN_IMG" "$OUT_IMG"

echo "==> Generating debugfs command script"
# Ensure directories exist (debugfs mkdir is harmlessly ignored if already present)
(
    cd "$STAGE"
    find . -mindepth 1 -type d | sort | while read -r d; do
        p="/${d#./}"
        echo "mkdir $p"
    done
    find . -mindepth 1 -type f | sort | while read -r f; do
        p="/${f#./}"
        abs="$STAGE/${f#./}"
        echo "rm $p"
        echo "write \"$abs\" $p"
        echo "set_inode_field $p mode 0100644"
    done
) > "$CMDFILE"

echo "==> Applying $(wc -l < "$CMDFILE") debugfs commands to $OUT_IMG"
"$DEBUGFS" -w -f "$CMDFILE" "$OUT_IMG" > /dev/null 2>&1

echo "==> Verifying filesystem integrity (e2fsck -fn)"
"$E2FSCK" -fn "$OUT_IMG"

echo "==> Verifying key injected files"
"$DEBUGFS" -R "ls /firmware/qcom/msm8953/xiaomi/oxygen" "$OUT_IMG" 2>/dev/null
"$DEBUGFS" -R "ls /etc/audio/alsa/share/alsa/ucm2/Xiaomi/oxygen" "$OUT_IMG" 2>/dev/null
"$DEBUGFS" -R "cat /etc/hdfconfig/alsa_adapter.json" "$OUT_IMG" 2>/dev/null
echo "==> Done: $OUT_IMG"
