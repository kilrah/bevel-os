#!/usr/bin/env python3
"""Compress a file the firmware carries (a bundled program, a font, a sample file) for main/storage.c.

    pack_bundle.py <in> <out>

The output is the original size (4 bytes, little-endian) and then a zlib stream, which the firmware
inflates with the decompressor in the chip's ROM when it writes the file to the drive.
"""
import os
import struct
import sys
import zlib


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[1], "rb") as f:
        data = f.read()
    packed = struct.pack("<I", len(data)) + zlib.compress(data, 9)
    os.makedirs(os.path.dirname(os.path.abspath(sys.argv[2])), exist_ok=True)
    with open(sys.argv[2], "wb") as f:
        f.write(packed)


if __name__ == "__main__":
    main()
