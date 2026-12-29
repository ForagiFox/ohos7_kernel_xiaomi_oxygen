#!/usr/bin/env python3
"""Generate a 2 MiB raw OpenHarmony 7.0 misc partition image for testing."""
import struct
import sys

MISC_SIZE = 2 * 1024 * 1024
MISC_PARA_OFFSET = 1024 * 1024

# Matches base/update/updater/interfaces/kits/include/misc_info/misc_info.h
UPDATE_MSG_FMT = "<32s32s768s32s32s224s"
UPDATER_PARA_FMT = "<32s32s192s"


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "misc.img"
    buf = bytearray(MISC_SIZE)

    msg = struct.pack(
        UPDATE_MSG_FMT,
        b"boot_updater",
        b"ready",
        b"--update_package=/data/updater/update.zip",
        b"0/1",
        b"",
        b"",
    )
    buf[0:len(msg)] = msg

    para = struct.pack(
        UPDATER_PARA_FMT,
        b"id-ID",
        b"ohos7-oxygen",
        b"",
    )
    buf[MISC_PARA_OFFSET:MISC_PARA_OFFSET + len(para)] = para

    with open(out, "wb") as f:
        f.write(buf)
    print(f"Wrote OpenHarmony 7.0 misc image: {out} ({len(buf)} bytes)")


if __name__ == "__main__":
    main()
