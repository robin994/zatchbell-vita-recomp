#!/usr/bin/env python3
"""Builds zatch-english.dat: English text and voices taken from your own USA disc.

    python3 english.py JAPAN.iso USA.iso [zatch-english.dat]

You need your own copies of both games (PS2): Konjiki no Gashbell!! Gekitou! Saikyou no Mamono-tachi (Japan, SLPS-25440)
and Zatch Bell! Mamodo Fury (USA, SLUS-21363). The USA disc is 2 GB, but the game only needs about 280 MB of it:
files that are the same on both discs are read from the Japanese one. Copy the result to ux0:data/zatch/ next to the Japanese ISO.
Python 3 only, nothing to install."""
import hashlib
import os
import struct
import sys

SECTOR = 2048
MAGIC = b"ZBENG01\0"
FROM_JAPAN = 0x80000000                                  # + sector inside OUT2.CAR of the Japanese disc


class Disc:
    """An ISO9660 image, its executable and the index of OUT2.CAR (28-byte entries inside the executable)."""
    def __init__(self, path, elf):
        self.f = open(path, "rb")
        v = self.at(16 * SECTOR, SECTOR)
        if v[1:6] != b"CD001":
            sys.exit(f"{path}: not a disc image (.iso)")
        root = self.at(struct.unpack_from("<I", v, 158)[0] * SECTOR, struct.unpack_from("<I", v, 166)[0])
        files, i = {}, 0
        while i < len(root):
            n = root[i]
            if not n:
                i = (i // SECTOR + 1) * SECTOR
                continue
            e = root[i:i + n]
            i += n
            files[e[33:33 + e[32]].decode("latin1").split(";")[0]] = struct.unpack_from("<I", e, 2) + struct.unpack_from("<I", e, 10)
        if elf not in files or "OUT2.CAR" not in files:
            sys.exit(f"{path}: this is not the expected disc ({elf} is missing)")
        lsn, size = files["OUT2.CAR"]
        if os.path.getsize(path) < lsn * SECTOR + size:
            sys.exit(f"{path}: the image is incomplete")
        self.car = lsn
        self.index = self.read_index(self.at(files[elf][0] * SECTOR, files[elf][1]))
        if len(self.index) < 5000:
            sys.exit(f"{path}: cannot read the file list")

    def at(self, off, n):
        self.f.seek(off)
        b = self.f.read(n)
        if len(b) != n:
            sys.exit("read error: the image is incomplete")
        return b

    @staticmethod
    def read_index(elf):
        """name -> (sector, sectors, bytes). Same rules as runtime/lang.c."""
        out = {}
        table, count = struct.unpack_from("<I", elf, 28)[0], struct.unpack_from("<H", elf, 44)[0]
        for k in range(count):
            kind, off, va, _, size = struct.unpack_from("<5I", elf, table + 32 * k)
            if kind != 1:
                continue
            for o in range(off, off + size - 23, 4):
                at, n, room, used, zero, name = struct.unpack_from("<6I", elf, o)
                if zero or not n or room != n * SECTOR or used > room or used + SECTOR <= room or not va <= name < va + size - 5:
                    continue
                p = off + name - va
                if elf[p:p + 5] == b"datas":
                    out[elf[p:elf.index(b"\0", p)]] = (at, n, used)
        return out

    def data(self, place):
        return self.at((self.car + place[0]) * SECTOR, place[1] * SECTOR)


def wanted(name):
    name = name.lower()
    ext = os.path.splitext(name)[1]
    return ext in (b".vag", b".vgs", b".vo", b".spv", b".spr", b".lpa") or (ext in (b".man", b".mde") and b"/title/" in name)


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    out = sys.argv[3] if len(sys.argv) == 4 else "zatch-english.dat"
    jap, usa = Disc(sys.argv[1], "SLPS_254.40"), Disc(sys.argv[2], "SLUS_213.63")
    names = sorted(n for n in usa.index if wanted(n))
    room = 32 + sum(16 + len(n) + 1 for n in names)
    first = at = (room + SECTOR - 1) // SECTOR
    table, text, seen, same = [], b"", {}, 0
    with open(out + ".part", "wb") as o:
        o.seek(first * SECTOR)
        for k, n in enumerate(names):
            place = usa.index[n]
            d = usa.data(place)
            j = jap.index.get(n)
            if j and j[1:] == place[1:] and jap.data(j) == d:
                where = FROM_JAPAN | j[0]                   # the game reads it from the Japanese disc
                same += 1
            else:
                h = hashlib.sha256(d).digest()
                where = seen.get(h)
                if where is None:
                    where = seen[h] = at
                    o.write(d)
                    at += place[1]
            table.append(struct.pack("<4I", len(text), where, place[1], place[2]))
            text += n + b"\0"
            if k % 250 == 0:
                print(f"\r{k * 100 // len(names)}%", end="", flush=True)
        o.seek(0)
        o.write(MAGIC + struct.pack("<6I", len(names), len(text), first, at, 0, 0) + b"".join(table) + text)
    os.replace(out + ".part", out)
    print(f"\r{out}: {at * SECTOR / 1e6:.0f} MB, {len(names)} files, {same} shared with the Japanese disc")


if __name__ == "__main__":
    main()
