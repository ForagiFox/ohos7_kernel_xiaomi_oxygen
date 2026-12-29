#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CC="${CROSS_COMPILE:-aarch64-linux-gnu-}gcc"
OUT_DIR="${OUT_DIR:-$SCRIPT_DIR/out}"
STAGE_DIR="$OUT_DIR/initramfs"

rm -rf "$STAGE_DIR"
mkdir -p "$STAGE_DIR"/{proc,sys,dev,tmp,mnt}

if [[ ! -f "$SCRIPT_DIR/ui_font.h" ]]; then
  echo "==> Generating embedded UI font header (ui_font.h)"
  python3 "$SCRIPT_DIR/gen_font.py" "$SCRIPT_DIR/ui_font.h"
fi

echo "==> Compiling static ARM64 ohos_recovery (/init)"
"$CC" -std=c11 -static -O2 -Wall -Wextra -Werror \
  -o "$STAGE_DIR/init" "$SCRIPT_DIR/ohos_recovery.c" -lm

echo "==> Packing updater-ramdisk.cpio.gz"
find "$STAGE_DIR" -mindepth 1 -printf "%P\n" | sort | \
  cpio -D "$STAGE_DIR" -H newc -o --quiet | \
  gzip -9 > "$OUT_DIR/updater-ramdisk.cpio.gz"

ls -lh "$STAGE_DIR/init" "$OUT_DIR/updater-ramdisk.cpio.gz"

# Pack an Android boot/recovery image for Mi Max 2 (lk2nd) when KERNEL_IMAGE is set
if [[ -n "${KERNEL_IMAGE:-}" && -f "${KERNEL_IMAGE}" ]]; then
  KERNEL_PAYLOAD="$KERNEL_IMAGE"
  if [[ -n "${DTB_IMAGE:-}" && -f "${DTB_IMAGE}" ]]; then
    echo "==> Appending DTB to kernel (Image.gz-dtb)"
    KERNEL_PAYLOAD="$OUT_DIR/Image.gz-dtb"
    cat "$KERNEL_IMAGE" "$DTB_IMAGE" > "$KERNEL_PAYLOAD"
  fi
  echo "==> Packing ohos7-recovery-oxygen.img via mk_bootimg.py"
  python3 "$SCRIPT_DIR/mk_bootimg.py" \
    --kernel "$KERNEL_PAYLOAD" \
    --ramdisk "$OUT_DIR/updater-ramdisk.cpio.gz" \
    --cmdline "${BOOT_CMDLINE:-console=tty0 loglevel=7 ignore_loglevel lk2nd.pass-ramoops=zap rdinit=/init}" \
    --board "oxygen" \
    --base 0x80000000 \
    --pagesize 2048 \
    -o "$OUT_DIR/ohos7-recovery-oxygen.img"
  ls -lh "$OUT_DIR/ohos7-recovery-oxygen.img"
fi
