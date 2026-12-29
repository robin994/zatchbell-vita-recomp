"""Accesso ai file dei due dischi senza estrarli."""
import struct


class Disc:
    def __init__(self, path):
        self.f = open(path, "rb")
        r = self.read(16 * 2048 + 156, 34)
        self.files = {}
        self._dir(*struct.unpack("<I4xI", r[2:14]), "")

    def _dir(self, lba, size, base):
        d, p = self.read(lba * 2048, size), 0
        while p < len(d):
            n = d[p]
            if not n:
                p = (p // 2048 + 1) * 2048
                continue
            a, z = struct.unpack_from("<I4xI", d, p + 2)
            name = d[p + 33:p + 33 + d[p + 32]]
            if name not in (b"\0", b"\1"):
                name = base + name.decode().split(";")[0]
                if d[p + 25] & 2:
                    self._dir(a, z, name + "/")
                else:
                    self.files[name] = (a * 2048, z)
            p += n

    def read(self, off, n):
        self.f.seek(off)
        return self.f.read(n)

    def part(self, name, off, n):
        a, z = self.files[name]
        return self.read(a + off, min(n, z - off))
