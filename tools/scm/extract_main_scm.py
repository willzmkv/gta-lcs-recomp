#!/usr/bin/env python3
"""Extracts the Android main.scm from the user's data_main.wad into scratch/scm/main.scm.

Read-only on the WAD. The output is a game asset: it stays in scratch/ (git-ignored).

War Drum WADs XOR every byte with the 4-byte key stored at header offset 12 (0x66AF66AF), the
phase following the absolute file offset. The main.scm entry of the 2015 Android WAD was found by
content (it starts with the main script size 0x42f6a and holds 118 missions).

Then: python tools/scm/optable.py (needs capstone) and python tools/scm/dismission.py <mission>.
"""
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
WAD = os.path.join(ROOT, "gtalcs", "gamefiles", "assets", "data_main.wad")
OUT = os.path.join(ROOT, "scratch", "scm", "main.scm")
OFFSET, SIZE = 0xB1E0787, 1348488


def main():
    with open(WAD, "rb") as f:
        key = struct.unpack_from("<I", f.read(16), 12)[0]
        f.seek(OFFSET)
        raw = f.read(SIZE)
    if len(raw) != SIZE:
        sys.exit("data_main.wad is shorter than expected")
    k = struct.pack("<I", key)
    phase = OFFSET & 3
    stream = (k * (SIZE // 4 + 2))[phase:phase + SIZE]
    data = (int.from_bytes(raw, "little") ^ int.from_bytes(stream, "little")).to_bytes(SIZE, "little")
    if struct.unpack_from("<I", data, 0)[0] != 0x42F6A:
        sys.exit("unexpected main.scm header: is this the 2015 Android data_main.wad?")
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, "wb") as f:
        f.write(data)
    print("wrote", OUT, len(data), "bytes")


if __name__ == "__main__":
    main()
