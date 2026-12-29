#!/usr/bin/env python3
"""Minimal dependency-free Android boot image (v0) packer for MSM8953 / lk2nd."""
import argparse
import hashlib
import os
import struct
import sys

BOOT_MAGIC = b"ANDROID!"
BOOT_ARGS_SIZE = 512
BOOT_EXTRA_ARGS_SIZE = 1024
BOOT_NAME_SIZE = 16


def pad_bytes(data: bytes, page_size: int) -> bytes:
    rem = len(data) % page_size
    if rem:
        data += b"\x00" * (page_size - rem)
    return data


def update_sha1(h, data: bytes):
    h.update(data)
    h.update(struct.pack("<I", len(data)))


def main():
    ap = argparse.ArgumentParser(description="Pack Android boot image v0")
    ap.add_argument("--kernel", required=True, help="Path to Image.gz-dtb or Image.gz")
    ap.add_argument("--ramdisk", required=True, help="Path to ramdisk cpio.gz")
    ap.add_argument("--cmdline", default="", help="Kernel command line")
    ap.add_argument("--board", default="", help="Board name (max 15 chars)")
    ap.add_argument("--base", type=lambda x: int(x, 0), default=0x80000000)
    ap.add_argument("--kernel-offset", type=lambda x: int(x, 0), default=0x00008000)
    ap.add_argument("--ramdisk-offset", type=lambda x: int(x, 0), default=0x01000000)
    ap.add_argument("--second-offset", type=lambda x: int(x, 0), default=0x00F00000)
    ap.add_argument("--tags-offset", type=lambda x: int(x, 0), default=0x00000100)
    ap.add_argument("--pagesize", type=int, default=2048)
    ap.add_argument("-o", "--output", required=True, help="Output boot/recovery image")
    args = ap.parse_args()

    kernel = open(args.kernel, "rb").read()
    ramdisk = open(args.ramdisk, "rb").read()
    cmdline_bytes = args.cmdline.encode("ascii")
    if len(cmdline_bytes) >= BOOT_ARGS_SIZE + BOOT_EXTRA_ARGS_SIZE:
        sys.exit("Error: cmdline too long")
    cmd_main = cmdline_bytes[:BOOT_ARGS_SIZE]
    cmd_extra = cmdline_bytes[BOOT_ARGS_SIZE:]
    board = args.board.encode("ascii")[:BOOT_NAME_SIZE - 1]

    h = hashlib.sha1()
    update_sha1(h, kernel)
    update_sha1(h, ramdisk)
    update_sha1(h, b"")  # second stage
    boot_id = h.digest() + b"\x00" * 12  # 32 bytes

    header = struct.pack(
        "<8s10I16s512s32s1024s",
        BOOT_MAGIC,
        len(kernel),
        args.base + args.kernel_offset,
        len(ramdisk),
        args.base + args.ramdisk_offset,
        0,  # second_size
        args.base + args.second_offset,
        args.base + args.tags_offset,
        args.pagesize,
        0,  # header_version (v0)
        0,  # os_version
        board.ljust(BOOT_NAME_SIZE, b"\x00"),
        cmd_main.ljust(BOOT_ARGS_SIZE, b"\x00"),
        boot_id,
        cmd_extra.ljust(BOOT_EXTRA_ARGS_SIZE, b"\x00"),
    )

    out_data = (
        pad_bytes(header, args.pagesize)
        + pad_bytes(kernel, args.pagesize)
        + pad_bytes(ramdisk, args.pagesize)
    )
    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "wb") as f:
        f.write(out_data)

    print(f"Packed {args.output}:")
    print(f"  kernel_size  : {len(kernel)} bytes @ 0x{args.base + args.kernel_offset:08x}")
    print(f"  ramdisk_size : {len(ramdisk)} bytes @ 0x{args.base + args.ramdisk_offset:08x}")
    print(f"  pagesize     : {args.pagesize}")
    print(f"  total_size   : {len(out_data)} bytes ({len(out_data) / (1024*1024):.2f} MiB)")
    print(f"  sha1_id      : {h.hexdigest()}")


if __name__ == "__main__":
    main()
