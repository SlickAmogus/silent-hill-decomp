#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Packs the port's own hi-res textures and material maps into gamedata/hires.dat.

    python pack_builtin_hires.py <source folder> <output hires.dat>

The source folder is laid out like gamedata/load: BG/HP1F012/0_160_47_255.png
with its _n / _r / _m / _orm / _h maps beside it. Only .png and .dds files are
taken, and a name with a space in it (an editor's "x - Copy.png") is left out.
The reader is pc_port/src/pc_builtin_hires.c; the two must change together.
"""
import os
import struct
import sys
import zlib

KEY_LEN = 4093


def mask(data: bytes, seed: int) -> bytes:
    x = ((seed * 2654435761) & 0xFFFFFFFF) ^ 0x5348A17E
    if x == 0:
        x = 0x5348A17E
    key = bytearray(KEY_LEN)
    for i in range(KEY_LEN):
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= x >> 17
        x ^= (x << 5) & 0xFFFFFFFF
        key[i] = (x >> 11) & 0xFF
    reps = len(data) // KEY_LEN + 1
    stream = (bytes(key) * reps)[: len(data)]
    return (int.from_bytes(data, "little") ^ int.from_bytes(stream, "little")).to_bytes(len(data), "little")


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    src, out = sys.argv[1], sys.argv[2]
    files = []
    for root, _dirs, names in os.walk(src):
        for n in sorted(names):
            if " " in n or not n.lower().endswith((".png", ".dds")):
                continue
            full = os.path.join(root, n)
            files.append((os.path.relpath(full, src).replace(os.sep, "/"), full))
    files.sort()
    if not files:
        print("no .png or .dds files under", src)
        return 1

    blobs = [(name, open(full, "rb").read()) for name, full in files]
    packed = [zlib.compress(raw, 9) for _n, raw in blobs]

    def table(offsets):
        t = bytearray()
        for (name, raw), off, p in zip(blobs, offsets, packed):
            nb = name.encode("utf-8")
            t += struct.pack("<H", len(nb)) + nb + struct.pack("<III", off, len(p), len(raw))
        return bytes(t)

    # The table's packed size depends on the offsets in it, so settle them
    # against a table of the final length first.
    raw_len = len(table([0] * len(blobs)))
    guess = len(zlib.compress(table([0xFFFFFFF] * len(blobs)), 9)) + 64
    while True:
        pos = 20 + guess
        offsets = []
        for p in packed:
            offsets.append(pos)
            pos += len(p)
        tz = zlib.compress(table(offsets), 9)
        if len(tz) <= guess:
            break
        guess = len(tz) + 64
    tz += b"\0" * (guess - len(tz))

    with open(out, "wb") as f:
        f.write(b"SHHR\x01\0\0\0" + struct.pack("<III", len(blobs), len(tz), raw_len))
        f.write(mask(tz, 20))
        for off, p in zip(offsets, packed):
            assert f.tell() == off
            f.write(mask(p, off))
    print("%s: %d files, %d bytes" % (out, len(blobs), os.path.getsize(out)))
    for name, raw in blobs:
        print("  %-48s %d" % (name, len(raw)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
