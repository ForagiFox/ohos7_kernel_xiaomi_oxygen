#!/usr/bin/env python3
"""Patch Oniro's libdisplay_composer_vendor.z.so so SetDisplayPowerStatus()
turns off the LCD backlight (via DrmConnector::SetBrightness(0)) on screen off
and restores the previous brightness (fallback 102) on screen on.

Target: OHOS::HDI::DISPLAY::DrmDisplay::SetDisplayPowerStatus(DispPowerStatus)
  vaddr:    0x1f670..0x1f794 (292 bytes)
  file_off: 0x1e670..0x1e794
  saved_bl: 0x29200 (zero-initialized RW slot past .bss end 0x29189)
"""
import hashlib
import os
import subprocess
import sys
import tempfile

BASE = 0x1f670
FILE_OFF = 0x1e670
MAX_LEN = 0x1f794 - BASE
ORIG_SHA256 = None

ASM = """
.text
.global _start
_start:
    sub  sp, sp, #0x40
    stp  x29, x30, [sp, #16]
    str  x21, [sp, #32]
    stp  x20, x19, [sp, #48]
    add  x29, sp, #0x10

    mov  w19, w1
    mov  x20, x0
    cmp  w19, #4
    b.hs invalid_status

    add  x21, x20, #0xa8
    mov  x0, x21
    bl   mutex_lock

    ldr  w8, [x20, #0xd0]
    cbz  w19, turn_on

    cbnz w8, done
    mov  x0, x20
    bl   show_black
    ldr  x0, [x20, #0x88]
    cbz  x0, done
    ldr  w9, [x0, #0x78]
    cbz  w9, off_set_zero
    adrp x10, saved_bl
    str  w9, [x10, :lo12:saved_bl]
off_set_zero:
    mov  w1, wzr
    bl   set_brightness
    b    done

turn_on:
    cbz  w8, done
    ldr  x0, [x20, #0x88]
    cbz  x0, done
    adrp x10, saved_bl
    ldr  w1, [x10, :lo12:saved_bl]
    cbnz w1, on_set_bl
    mov  w1, #102
on_set_bl:
    bl   set_brightness

done:
    str  w19, [x20, #0xd0]
    mov  x0, x21
    bl   mutex_unlock
    mov  w0, wzr
    b    epilogue

invalid_status:
    mov  w0, #-3

epilogue:
    ldp  x20, x19, [sp, #48]
    ldp  x29, x30, [sp, #16]
    ldr  x21, [sp, #32]
    add  sp, sp, #0x40
    ret
"""


def main() -> None:
    if len(sys.argv) != 3:
        raise SystemExit(f"Usage: {sys.argv[0]} <in-libdisplay_composer_vendor.z.so> <out.so>")
    src, dst = sys.argv[1], sys.argv[2]

    with tempfile.TemporaryDirectory() as td:
        s_path = os.path.join(td, "p.s")
        o_path = os.path.join(td, "p.o")
        elf_path = os.path.join(td, "p.elf")
        bin_path = os.path.join(td, "p.bin")
        with open(s_path, "w") as f:
            f.write(ASM)
        subprocess.check_call(["aarch64-linux-gnu-as", s_path, "-o", o_path])
        subprocess.check_call([
            "aarch64-linux-gnu-ld",
            "-Ttext", hex(BASE),
            "--defsym", "mutex_lock=0x251a0",
            "--defsym", "mutex_unlock=0x251b0",
            "--defsym", "show_black=0x251c0",
            "--defsym", "set_brightness=0x24c60",
            "--defsym", "saved_bl=0x29200",
            o_path, "-o", elf_path,
        ])
        subprocess.check_call(["aarch64-linux-gnu-objcopy", "-O", "binary", elf_path, bin_path])
        patch = open(bin_path, "rb").read()

    assert len(patch) <= MAX_LEN, f"patch too big: {len(patch)} > {MAX_LEN}"
    data = bytearray(open(src, "rb").read())
    nop = b"\x1f\x20\x03\xd5"
    data[FILE_OFF:FILE_OFF + MAX_LEN] = patch + nop * ((MAX_LEN - len(patch)) // 4)
    open(dst, "wb").write(data)
    print(f"Patched {dst} ({len(patch)} bytes code, sha256={hashlib.sha256(data).hexdigest()})")


if __name__ == "__main__":
    main()
