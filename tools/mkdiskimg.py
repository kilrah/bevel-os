#!/usr/bin/env python3
"""Make the drive image: a wear-levelled FAT partition holding a folder (main/CMakeLists.txt).

    mkdiskimg.py <folder> <out.bin> --partition_size N --sector_size N

ESP-IDF's wl_fatfsgen.py makes the empty filesystem (boot sector, FATs and the wear-levelling state the
firmware's wl_mount expects) and this script writes the files into it. wl_fatfsgen cannot do the files
itself: it upper-cases every path before writing it, then stores a name that fits 8.3 with its case as
given in the short entry (which FatFs on the board then cannot find, "Doom.elf" vs "DOOM.ELF") and a
longer one lower-cased. Here a name keeps its case in a long-name entry, with an upper-case 8.3 alias,
as Windows and FatFs write them.
"""
import argparse
import datetime
import os
import struct
import subprocess
import sys
import tempfile

WL_DUMMY = 4096     # wl_fatfsgen puts one spare sector in front of the FAT volume
SFN_OK = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'()-@^_`{}~")


def fat_datetime(t):
    d = datetime.datetime.fromtimestamp(max(t, 315532800))     # not before 1980
    return (((d.year - 1980) << 9) | (d.month << 5) | d.day,
            (d.hour << 11) | (d.minute << 5) | (d.second // 2))


class Volume:
    def __init__(self, img, base):
        self.img, self.base = img, base
        b = img[base:base + 64]
        self.bps, self.spc, rsvd, self.nfats, self.root_n, tot16, _, self.fatsz = struct.unpack_from("<HBHBHHBH", b, 11)
        tot = tot16 or struct.unpack_from("<I", b, 32)[0]
        self.fat_at = base + rsvd * self.bps
        self.root_at = self.fat_at + self.nfats * self.fatsz * self.bps
        root_secs = (self.root_n * 32 + self.bps - 1) // self.bps
        self.data_at = self.root_at + root_secs * self.bps
        self.csize = self.spc * self.bps
        self.nclus = (tot - (self.data_at - base) // self.bps) // self.spc
        self.fat12 = self.nclus < 4085
        if self.nclus >= 65525:
            sys.exit("mkdiskimg: FAT32 volumes are not handled")
        self.next = 2

    def set_fat(self, n, v):
        for i in range(self.nfats):
            at = self.fat_at + i * self.fatsz * self.bps
            if self.fat12:
                o = at + n * 3 // 2
                w = struct.unpack_from("<H", self.img, o)[0]
                w = (w & 0x000F) | (v << 4) if n & 1 else (w & 0xF000) | v
                struct.pack_into("<H", self.img, o, w)
            else:
                struct.pack_into("<H", self.img, at + n * 2, v)

    def alloc(self, size):
        """A chain of clusters for size bytes (at least one): its first cluster."""
        count = max(1, (size + self.csize - 1) // self.csize)
        first = self.next
        if first + count > self.nclus + 2:
            sys.exit("mkdiskimg: the files do not fit in the partition")
        for c in range(first, first + count):
            self.set_fat(c, c + 1 if c + 1 < first + count else (0xFFF if self.fat12 else 0xFFFF))
        self.next += count
        return first

    def write(self, cluster, data):
        o = self.data_at + (cluster - 2) * self.csize    # chains from alloc() are contiguous
        self.img[o:o + len(data)] = data


def entries_for(name, attr, cluster, size, mtime, taken):
    """The directory entries for one file or folder: long-name entries (if needed) and the 8.3 entry."""
    stem, dot, ext = name.rpartition(".")
    if not dot or not stem:
        stem, ext = name, ""
    date, time = fat_datetime(mtime)
    short_only = (name == name.upper() and len(stem) <= 8 and len(ext) <= 3
                  and all(ch in SFN_OK for ch in stem + ext))
    if short_only:
        sfn = stem.ljust(8) + ext.ljust(3)
    else:
        clean = lambda s: "".join(ch if ch in SFN_OK else "_" for ch in s.upper().replace(" ", "").replace(".", ""))
        base, e = clean(stem) or "_", clean(ext)[:3]
        for i in range(1, 1000000):
            tail = "~%d" % i
            sfn = (base[:8 - len(tail)] + tail).ljust(8) + e.ljust(3)
            if sfn not in taken:
                break
    taken.add(sfn)
    sfn_b = sfn.encode("ascii")
    out = []
    if not short_only:
        csum = 0
        for ch in sfn_b:
            csum = (((csum & 1) << 7) + (csum >> 1) + ch) & 0xFF
        u = list(name.encode("utf-16-le"))
        units = [u[i] | u[i + 1] << 8 for i in range(0, len(u), 2)]
        nent = (len(units) + 12) // 13
        units += [0x0000] if len(units) % 13 else []
        units += [0xFFFF] * (nent * 13 - len(units))
        for k in range(nent, 0, -1):
            p = units[(k - 1) * 13:k * 13]
            out.append(struct.pack("<B5HBBB6HH2H", k | (0x40 if k == nent else 0), *p[0:5], 0x0F, 0, csum,
                                   *p[5:11], 0, *p[11:13]))
    out.append(struct.pack("<11sBBBHHHHHHHI", sfn_b, attr, 0, 0, time, date, date, 0, time, date, cluster, size))
    return out


def add_folder(vol, path, own_cluster, parent_cluster, own_size=0):
    """Write a folder's contents; own_cluster 0 is the root directory."""
    names = sorted(os.listdir(path), key=str.lower)
    taken, plan = set(), []
    for n in names:
        p = os.path.join(path, n)
        is_dir = os.path.isdir(p)
        size = 0 if is_dir else os.path.getsize(p)
        # each folder gets its own clusters now; its entries are written once its children are
        if is_dir:
            nkids = sum(1 + (len(k) + 12) // 13 for k in os.listdir(p)) + 2
            size = (nkids * 32 + vol.csize - 1) // vol.csize * vol.csize
            cl = vol.alloc(size)
        else:
            cl = vol.alloc(size) if size else 0
        plan.append((n, p, is_dir, size, cl))
    ents = []
    if own_cluster:
        st = os.stat(path)
        date, time = fat_datetime(st.st_mtime)
        for dot, cl in ((b".", own_cluster), (b"..", parent_cluster)):
            ents.append(struct.pack("<11sBBBHHHHHHHI", dot.ljust(11), 0x10, 0, 0, time, date, date, 0, time, date, cl, 0))
    for n, p, is_dir, size, cl in plan:
        ents += entries_for(n, 0x10 if is_dir else 0x20, cl, 0 if is_dir else size, os.stat(p).st_mtime, taken)
        if is_dir:
            add_folder(vol, p, cl, own_cluster, size)
        elif size:
            with open(p, "rb") as f:
                vol.write(cl, f.read())
    data = b"".join(ents)
    # the rest of a directory is zeros: a first byte of 0 ends the list (the empty image's free space is not)
    if own_cluster:
        vol.write(own_cluster, data.ljust(own_size, b"\0"))
    else:
        if len(ents) > vol.root_n:
            sys.exit("mkdiskimg: too many entries in the root folder")
        vol.img[vol.root_at:vol.root_at + 32 * vol.root_n] = data.ljust(32 * vol.root_n, b"\0")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("folder")
    ap.add_argument("out")
    ap.add_argument("--partition_size", required=True)
    ap.add_argument("--sector_size", required=True)
    a = ap.parse_args()
    idf = os.environ.get("IDF_PATH")
    if not idf:
        sys.exit("mkdiskimg: IDF_PATH is not set")
    with tempfile.TemporaryDirectory() as empty:
        subprocess.check_call([sys.executable, os.path.join(idf, "components", "fatfs", "wl_fatfsgen.py"), empty,
                               "--partition_size", a.partition_size, "--sector_size", a.sector_size,
                               "--long_name_support", "--output_file", a.out])
    with open(a.out, "rb") as f:
        img = bytearray(f.read())
    if img[WL_DUMMY + 510:WL_DUMMY + 512] != b"\x55\xAA":
        sys.exit("mkdiskimg: no FAT boot sector where wl_fatfsgen used to put it")
    vol = Volume(img, WL_DUMMY)
    if any(img[vol.root_at:vol.root_at + 32 * vol.root_n:32]):
        sys.exit("mkdiskimg: the empty volume's root folder is not empty")
    add_folder(vol, os.path.abspath(a.folder), 0, 0)
    with open(a.out, "wb") as f:
        f.write(img)
    used = (vol.next - 2) * vol.csize
    print("drive image: %d kB of %d kB used" % (used // 1024, vol.nclus * vol.csize // 1024))


if __name__ == "__main__":
    main()
