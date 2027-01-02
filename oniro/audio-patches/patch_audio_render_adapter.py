#!/usr/bin/env python3
"""Patch OpenHarmony/Oniro 7.0 libaudio_render_adapter.z.so for Xiaomi Mi Max 2 (oxygen).

Oniro's generic ALSA render adapter expects desktop-style mixer element names
(`PCM Playback Switch`, `Master Playback Volume`, `Master Playback Switch`).
On xiaomi-oxygen (MSM8953 + dual TI TAS2560 on Quinary MI2S), missing elements
cause RenderInitImpl() to fail (leaking /dev/snd/pcmC0D0p -> EBUSY) and
RenderStartImpl() to return -1 (`write render fail!`).

This script replaces those three NUL-terminated string literals in-place
without changing the binary length.

Usage:
    python3 patch_audio_render_adapter.py libaudio_render_adapter.z.so.orig libaudio_render_adapter.z.so
"""

import sys
from pathlib import Path

PATCHES = [
    (b"PCM Playback Switch", b"Speaker Amp Switch"),
    (b"Master Playback Volume", b"RX1 Digital Volume"),
    (b"Master Playback Switch", b"Speaker Amp Switch"),
]


def patch_str(buf: bytearray, old: bytes, new: bytes) -> None:
    if len(new) > len(old):
        raise ValueError(f"Replacement {new!r} is longer than {old!r}")
    needle = old + b"\x00"
    idx = buf.find(needle)
    if idx < 0:
        raise ValueError(f"String not found: {old!r}")
    repl = new + b"\x00" * (len(needle) - len(new))
    buf[idx : idx + len(needle)] = repl
    print(f"Patched {old!r} -> {new!r} at {idx:#x}")


def main() -> int:
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <input.so> <output.so>", file=sys.stderr)
        return 1
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])
    data = bytearray(src.read_bytes())
    for old, new in PATCHES:
        patch_str(data, old, new)
    dst.write_bytes(data)
    print(f"Wrote {dst} ({len(data)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
