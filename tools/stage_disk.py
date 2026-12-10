#!/usr/bin/env python3
"""Lay out the drive's files for one board, for the drive image (main/CMakeLists.txt, `idf.py storage-flash`).

    stage_disk.py <disk dir> <target> <out dir>

disk/ holds the drive as the boards see it, except that the loadable programs are built once per CPU:
disk/Apps/<target>/ holds this board's and goes to /Apps on the drive (a .lib there to /System); the
other targets' folders are left out. <out dir> is emptied and filled again each time.
"""
import os
import shutil
import sys


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    src, target, out = os.path.abspath(sys.argv[1]), sys.argv[2], os.path.abspath(sys.argv[3])
    shutil.rmtree(out, ignore_errors=True)
    for root, dirs, files in os.walk(src):
        parts = [p for p in os.path.relpath(root, src).split(os.sep) if p != "."]
        if parts[:1] == ["Apps"] and len(parts) >= 2 and parts[1].startswith("esp32"):
            if parts[1] != target:
                dirs[:] = []
                continue
            parts = ["Apps"] + parts[2:]     # disk/Apps/esp32p4/Doom.elf -> /Apps/Doom.elf
        here = os.path.join(out, *parts)
        os.makedirs(here, exist_ok=True)
        for f in files:
            # a library the programs load (Web.lib, the page engine) is built next to them but lives in /System
            dst = os.path.join(out, "System") if parts[:1] == ["Apps"] and f.endswith(".lib") else here
            os.makedirs(dst, exist_ok=True)
            shutil.copy2(os.path.join(root, f), os.path.join(dst, f))


if __name__ == "__main__":
    main()
