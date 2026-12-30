#!/usr/bin/env bash
set -euo pipefail

# Fix Oniro v7.0.7 ARM64 updater.img for standalone boot on Xiaomi Mi Max 2 (oxygen):
#   - Inject oxygen GPU/WCNSS firmware into /lib/firmware
#   - Create missing top-level dirs (/mnt, /storage, /data, /log, /param, /sdcard, /vendor/etc)
#   - Add /etc/fstab.updater and /vendor/etc/fstab.updater for verified oxygen GPT nodes
#   - Populate /dev from devtmpfs via /bin/oxygen_setup.sh in pre-init
#   - Register missing "updater" service in /etc/updater_common.cfg
#
# Usage: ./fix_updater_ramdisk.sh <in-updater.img> <oxygen-firmware-ucm.tar.gz> <out-updater.img> [rk3568-resources-dir] [libhdi_input.z.so]

IN_RD="${1:?Usage: $0 <in-updater.img> <oxygen-firmware-ucm.tar.gz> <out-updater.img> [rk3568-resources-dir] [libhdi_input.z.so]}"
BUNDLE="${2:?Usage: $0 <in-updater.img> <oxygen-firmware-ucm.tar.gz> <out-updater.img> [rk3568-resources-dir] [libhdi_input.z.so]}"
OUT_RD="${3:?Usage: $0 <in-updater.img> <oxygen-firmware-ucm.tar.gz> <out-updater.img> [rk3568-resources-dir] [libhdi_input.z.so]}"
RES_DIR="${4:-}"
HDI_INPUT_SHIM="${5:-}"

WORK="$(mktemp -d)"
FW_STAGE="$(mktemp -d)"
trap 'rm -rf "$WORK" "$FW_STAGE"' EXIT

mkdir -p "$(dirname "$OUT_RD")"

echo "==> Extracting $IN_RD"
gzip -dc "$IN_RD" | cpio -D "$WORK" -idmu --quiet

echo "==> Injecting oxygen GPU/WCNSS firmware"
tar -xzf "$BUNDLE" -C "$FW_STAGE" ./firmware
mkdir -p "$WORK/lib/firmware/qcom/msm8953/xiaomi/oxygen" "$WORK/lib/firmware/qcom"
cp -a "$FW_STAGE/firmware/qcom/msm8953/xiaomi/oxygen/." "$WORK/lib/firmware/qcom/msm8953/xiaomi/oxygen/"
cp -a "$FW_STAGE/firmware/qcom/a530_"*.fw "$WORK/lib/firmware/qcom/" 2>/dev/null || true
cp -a "$FW_STAGE/firmware/a530_"*.fw "$WORK/lib/firmware/" 2>/dev/null || true

echo "==> Creating missing runtime directories"
mkdir -p \
    "$WORK/mnt/data" \
    "$WORK/storage" \
    "$WORK/data/log/hilog" \
    "$WORK/data/log/faultlog/temp" \
    "$WORK/data/log/faultlog/hilog" \
    "$WORK/log/crash" \
    "$WORK/param" \
    "$WORK/sdcard" \
    "$WORK/dev_real" \
    "$WORK/dev/pts" \
    "$WORK/dev/graphics" \
    "$WORK/dev/dri" \
    "$WORK/dev/input" \
    "$WORK/dev/block" \
    "$WORK/dev/binderfs" \
    "$WORK/dev/unix/socket" \
    "$WORK/dev/cpuset/system-background" \
    "$WORK/vendor/etc" \
    "$WORK/etc/param/ohos_const"

if [[ ! -L "$WORK/vendor/lib64" && ! -d "$WORK/vendor/lib64" ]]; then
    ln -s /lib64 "$WORK/vendor/lib64"
fi

if [[ -n "$HDI_INPUT_SHIM" && -f "$HDI_INPUT_SHIM" ]]; then
    echo "==> Installing Linux evdev HDI input shim -> /lib64/passthrough/indirect/libhdi_input.z.so"
    mkdir -p "$WORK/lib64/passthrough/indirect"
    cp -f "$HDI_INPUT_SHIM" "$WORK/lib64/passthrough/indirect/libhdi_input.z.so"
    chmod 0755 "$WORK/lib64/passthrough/indirect/libhdi_input.z.so"
    # ld-musl-aarch64.path includes /lib64 (not /lib64/passthrough or .../indirect),
    # so expose both the HDI passthrough service and our evdev shim in /lib64.
    ln -sfn passthrough/indirect/libhdi_input.z.so "$WORK/lib64/libhdi_input.z.so"
    if [[ -f "$WORK/lib64/passthrough/libinput_interfaces_service_1.0.z.so" ]]; then
        ln -sfn passthrough/libinput_interfaces_service_1.0.z.so "$WORK/lib64/libinput_interfaces_service_1.0.z.so"
    fi
fi

echo "==> Installing fstab.updater for Xiaomi Mi Max 2 (oxygen)"
cat > "$WORK/etc/fstab.updater" <<'EOF'
# Xiaomi Mi Max 2 (oxygen / MSM8953) updater fstab
/dev/block/mmcblk0p43  /misc    none  none                                   wait
/dev/block/mmcblk0p65  /system  ext4  ro,barrier=1                           wait
/dev/block/mmcblk0p64  /vendor  ext4  ro,barrier=1                           wait
/dev/block/mmcblk0p66  /data    ext4  discard,noatime,nosuid,nodev,usrquota  wait
EOF
cp "$WORK/etc/fstab.updater" "$WORK/vendor/etc/fstab.updater"

echo "==> Installing /bin/oxygen_setup.sh (devtmpfs + binderfs + permissions)"
cat > "$WORK/bin/oxygen_setup.sh" <<'EOF'
#!/bin/sh
mkdir -p /dev_real /dev/graphics /dev/input /dev/pts /dev/block /dev/binderfs /dev/dri /dev/unix/socket
mount -t devtmpfs devtmpfs /dev_real 2>/dev/null || true
if [ -d /dev_real ]; then
    cp -a -n /dev_real/. /dev/ 2>/dev/null || true
    for n in console null zero full ptmx random urandom tty tty0 ttyAMA0 ttyMSM0 kmsg \
             fb0 access_token_id ashmem bbox hilog mmcblk0 mmcblk0p43 mmcblk0p64 \
             mmcblk0p65 mmcblk0p66; do
        if [ ! -e "/dev/$n" ] && [ -e "/dev_real/$n" ]; then
            cp -a "/dev_real/$n" "/dev/$n" 2>/dev/null || true
        fi
    done
    for sub in dri input block snd; do
        if [ -d "/dev_real/$sub" ]; then
            mkdir -p "/dev/$sub"
            cp -a -n "/dev_real/$sub/." "/dev/$sub/" 2>/dev/null || true
        fi
    done
fi
[ -e /dev/graphics/fb0 ] || { [ -e /dev/fb0 ] && ln -sf /dev/fb0 /dev/graphics/fb0; }
mkdir -p /dev/block/by-name
[ -e /dev/block/mmcblk0p43 ] && ln -sf /dev/block/mmcblk0p43 /dev/block/by-name/misc
[ -e /dev/block/mmcblk0p64 ] && ln -sf /dev/block/mmcblk0p64 /dev/block/by-name/cust
[ -e /dev/block/mmcblk0p64 ] && ln -sf /dev/block/mmcblk0p64 /dev/block/by-name/vendor
[ -e /dev/block/mmcblk0p65 ] && ln -sf /dev/block/mmcblk0p65 /dev/block/by-name/system
[ -e /dev/block/mmcblk0p66 ] && ln -sf /dev/block/mmcblk0p66 /dev/block/by-name/userdata
mount -t devpts devpts /dev/pts 2>/dev/null || true
mount -t binder binder /dev/binderfs 2>/dev/null || true
for b in binder hwbinder vndbinder; do
    [ -e "/dev/$b" ] || { [ -e "/dev/binderfs/$b" ] && ln -sf "/dev/binderfs/$b" "/dev/$b"; }
done
chmod 666 /dev/console /dev/null /dev/zero /dev/tty /dev/tty0 /dev/fb0 \
          /dev/access_token_id /dev/ashmem /dev/binder /dev/hwbinder /dev/vndbinder 2>/dev/null || true
chmod 666 /dev/dri/* /dev/input/* 2>/dev/null || true
# Use fbdev (/dev/graphics/fb0) directly: bin/updater's DrmDriver crashes (SIGSEGV/rc=139) on MSM8953
if [ -d /dev/dri ] && [ -e /dev/graphics/fb0 ]; then
    mv /dev/dri /dev/dri_off 2>/dev/null || true
fi
exit 0
EOF
chmod 0755 "$WORK/bin/oxygen_setup.sh"

if [[ -n "$RES_DIR" && -d "$RES_DIR" ]]; then
    echo "==> Installing official OpenHarmony updater UI resources (scaled 720x1280 -> 1080x1920)"
    mkdir -p "$WORK/resources" "$WORK/data/updater"
    cp -a "$RES_DIR/pages" "$RES_DIR/images" "$RES_DIR/string" "$WORK/resources/"
    printf 'en' > "$WORK/data/updater/locale"
    python3 - "$WORK/resources/pages" <<'PY'
import json, pathlib, sys
pages_dir = pathlib.Path(sys.argv[1])
scale_keys = {"x", "y", "w", "h", "fontSize", "width", "height"}
def scale_obj(obj):
    if isinstance(obj, dict):
        return {
            k: (int(round(v * 1.5)) if k in scale_keys and isinstance(v, (int, float)) else scale_obj(v))
            for k, v in obj.items()
        }
    if isinstance(obj, list):
        return [scale_obj(v) for v in obj]
    return obj
for name in ("menu.json", "confirm.json", "upd.json"):
    p = pages_dir / name
    if p.exists():
        data = json.loads(p.read_text(encoding="utf-8"))
        p.write_text(json.dumps(scale_obj(data), indent=4, ensure_ascii=False), encoding="utf-8")
PY
fi

echo "==> Installing /bin/updater_run.sh wrapper (unbind fbcon during UI + clean fallback)"
cat > "$WORK/bin/updater_run.sh" <<'EOF'
#!/bin/sh
# Silence kernel/init fbcon drawing so official updater UI is not overwritten by text boxes
OLD_PRINTK="$(cat /proc/sys/kernel/printk 2>/dev/null || echo '7 4 1 7')"
echo "0 0 0 0" > /proc/sys/kernel/printk 2>/dev/null || true
echo 0 > /sys/class/graphics/fbcon/cursor_blink 2>/dev/null || true
printf '\033[?25l' > /dev/tty0 2>/dev/null || true
for vc in /sys/class/vtconsole/vtcon*; do
    if grep -qi "frame buffer" "$vc/name" 2>/dev/null; then
        echo 0 > "$vc/bind" 2>/dev/null || true
    fi
done

# Refresh /dev/input from devtmpfs right before ScanInputDevice() in case
# ft5406_ts finished deferred I2C probe after pre-init oxygen_setup.sh ran.
for try in 1 2 3 4 5; do
    if [ -d /dev_real/input ]; then
        mkdir -p /dev/input
        cp -a -n /dev_real/input/. /dev/input/ 2>/dev/null || true
        chmod 666 /dev/input/* 2>/dev/null || true
    fi
    ls /dev/input/event* >/dev/null 2>&1 && break
    sleep 1
done

/bin/updater > /tmp/updater_stdio.log 2>&1
RC=$?

# Restore console only if updater exits
for vc in /sys/class/vtconsole/vtcon*; do
    if grep -qi "frame buffer" "$vc/name" 2>/dev/null; then
        echo 1 > "$vc/bind" 2>/dev/null || true
    fi
done
echo "$OLD_PRINTK" > /proc/sys/kernel/printk 2>/dev/null || true
echo "=== [updater/fbdev] exited rc=$RC ===" > /dev/console
cat /tmp/hdi_input_evdev.log > /dev/console 2>/dev/null || true
tail -n 25 /tmp/updater.log > /dev/console 2>/dev/null || true
exit $RC
EOF
chmod 0755 "$WORK/bin/updater_run.sh"

echo "==> Patching /etc/updater_common.cfg (run oxygen_setup.sh + add updater service)"
cat > "$WORK/etc/updater_common.cfg" <<'EOF'
{
    "import" : [
        "/etc/init/hilogd.cfg",
        "/etc/faultloggerd.cfg",
        "/etc/updater_hdcd.cfg"
    ],
    "jobs" : [{
            "name" : "pre-init",
            "cmds" : [
                "symlink /system/bin/ /bin",
                "syncexec /bin/sh /bin/oxygen_setup.sh"
            ]
        }, {
            "name" : "init",
            "cmds" : [
                "mkdir /system",
                "mkdir /vendor",
                "mkdir /tmp",
                "mkdir /data",
                "mkdir /param",
                "mount tmpfs tmpfs /tmp",
                "chown 0 2000 /tmp",
                "chmod 0755 /tmp",
                "chmod 0755 /param",
                "trigger boot"
            ]
        }, {
            "name" : "post-init",
            "cmds" : [
                "trigger post-fs-data",
                "mkdir /sdcard",
                "start updater"
             ]
        }, {
            "name" : "param:startup.service.ctl.updater=5 && param:updater.sdcard.configs=1",
            "condition" : "startup.service.ctl.updater=5 && updater.sdcard.configs=1",
            "cmds" : [
                "chmod 777 /etc/lastword.sh",
                "exec /system/bin/sh /etc/lastword.sh"
            ]
        }
    ],
    "services" : [{
            "name" : "updater",
            "path" : ["/bin/sh", "/bin/updater_run.sh"],
            "uid" : 0,
            "gid" : [0, 1003, 1004, 1007],
            "once" : 1,
            "importance" : 0,
            "sandbox" : 0
        }
    ]
}
EOF

echo "==> Patching /etc/faultloggerd.cfg (avoid EACCES on importance -20)"
if [[ -f "$WORK/etc/faultloggerd.cfg" ]]; then
    python3 - "$WORK/etc/faultloggerd.cfg" <<'PY'
import sys, pathlib
p = pathlib.Path(sys.argv[1])
txt = p.read_text()
txt = txt.replace('"importance" : -20', '"importance" : 0')
txt = txt.replace('"importance": -20', '"importance": 0')
p.write_text(txt)
PY
fi

echo "==> Repacking $OUT_RD"
find "$WORK" -mindepth 1 -printf "%P\n" | sort | \
    cpio -D "$WORK" -H newc -o --quiet | \
    gzip -9 > "$OUT_RD"

ls -lh "$IN_RD" "$OUT_RD"
