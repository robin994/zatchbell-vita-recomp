"""Lettore minimo di ELF32 little endian: solo ciò che serve al recompiler."""
import struct
from dataclasses import dataclass


@dataclass
class Section:
    name: str
    addr: int
    size: int
    data: bytes


class Elf:
    def __init__(self, path, text=None):
        """`text`: intervalli di codice, per gli ELF le cui sezioni non hanno un nome (CodeWarrior)."""
        raw = open(path, "rb").read()
        if raw[:4] != b"\x7fELF" or raw[4] != 1 or raw[5] != 1:
            raise ValueError("non è un ELF32 little endian")
        self.entry, phoff, shoff = struct.unpack_from("<III", raw, 24)
        phentsize, phnum, shentsize, shnum, shstrndx = struct.unpack_from("<HHHHH", raw, 42)
        self.segments = []  # (vaddr, dati, memsz)
        for i in range(phnum):
            t, off, va, _, fsz, msz, _, _ = struct.unpack_from("<8I", raw, phoff + i * phentsize)
            if t == 1:
                self.segments.append((va, raw[off:off + fsz], msz))
        heads = [struct.unpack_from("<10I", raw, shoff + i * shentsize) for i in range(shnum)]
        names = raw[heads[shstrndx][4]:][:heads[shstrndx][5]] if shnum else b""
        self.sections = {}
        for h in heads:
            name = names[h[0]:].split(b"\0")[0].decode("ascii", "replace")
            data = b"" if h[1] == 8 else raw[h[4]:h[4] + h[5]]
            self.sections.setdefault(name, Section(name, h[3], h[5], data))

        self.text = [(int(a, 16), int(b, 16)) for a, b in text or []]
        if self.text:
            self.sections = {}
        elif ".text" not in self.sections:
            raise ValueError("ELF senza sezioni con nome: servono gli intervalli `text` nella configurazione")
        else:
            t = self.sections[".text"]
            self.text = [(t.addr, t.addr + t.size // 4 * 4)]

    def data_runs(self):
        """(indirizzo, byte) di tutto ciò che è caricato e non è codice."""
        for va, data, _ in self.segments:
            a = va
            for lo, hi in self.text + [(va + len(data), 0)]:
                if va <= lo <= va + len(data):
                    if lo > a:
                        yield a, data[a - va:lo - va]
                    a = hi

    def word(self, addr):
        for va, data, _ in self.segments:
            if va <= addr and addr + 4 <= va + len(data):
                return struct.unpack_from("<I", data, addr - va)[0]
        return None
