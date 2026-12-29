#!/usr/bin/env python3
"""OUT2.CAR: l'indice sta nell'ELF, voci da 28 byte (settore, settori, byte occupati, byte, 0, nome, segno).

archivio.py jap|usa [TESTO]            elenca
archivio.py jap|usa -x NOME CARTELLA   estrae i file il cui nome contiene NOME
"""
import pathlib
import struct
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT), str(ROOT / "tools")]
from dischi import Disc  # noqa: E402
from lanerc.elf import Elf  # noqa: E402

GIOCHI = {"jap": "SLPS_254.40", "usa": "SLUS_213.63"}


def index(ver):
    """{nome: [(settore, settori, byte, indirizzo della voce), ...]}"""
    e, out = Elf(ROOT / "original" / ver / GIOCHI[ver]), {}
    for va, d, _ in e.segments:
        w = struct.unpack(f"<{len(d) // 4}I", d[:len(d) // 4 * 4])
        for i in range(len(w) - 6):
            s, n, room, size, zero, name, _ = w[i:i + 7]
            if zero or not n or room != n * 2048 or not room - 2048 < size <= room or not va <= name < va + len(d):
                continue
            t = d[name - va:].split(b"\0")[0]
            if t.startswith(b"datas"):
                out.setdefault(t.decode(), []).append((s, n, size, va + 4 * i))
    return out


def disc(ver):
    return Disc(ROOT / "original" / ver / "gioco.iso")


def read(d, e):
    return d.part("OUT2.CAR", e[0] * 2048, e[2])


if __name__ == "__main__":
    ix = index(sys.argv[1])
    if "-x" in sys.argv:
        d, out = disc(sys.argv[1]), pathlib.Path(sys.argv[4])
        for n, v in ix.items():
            if sys.argv[3] in n:
                p = out / n
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(read(d, v[0]))
                print(p, v[0][2])
    else:
        t = sys.argv[2] if len(sys.argv) > 2 else ""
        for n, v in sorted(ix.items()):
            if t in n:
                print(f"{v[0][0]:7x} {v[0][2]:9} {len(v)} {n}")
