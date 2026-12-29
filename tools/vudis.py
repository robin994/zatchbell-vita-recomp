"""Microprogrammi VU dell'ELF: vudis.py ELF [immagine [da [quante]]]. L'immagine è una, A."""
import collections, os, struct, sys
sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from lanerc import vu


def images(path):
    """Una sola immagine per la VU1: i pezzi (overlay) stanno in .vudata, ciascuno dopo il suo codice MPG."""
    d = open(path, "rb").read()
    sh, n, sx = struct.unpack_from("<I", d, 32)[0], struct.unpack_from("<H", d, 48)[0], struct.unpack_from("<H", d, 50)[0]
    secs = [struct.unpack_from("<10I", d, sh + 40 * i) for i in range(n)]
    names = d[secs[sx][4]:]
    sec = {names[s[0]:].split(b"\0")[0].decode(): s for s in secs}
    v, t = sec[".vudata"], sec[".DVP.ovlytab"]
    ov = [struct.unpack_from("<III", d, t[4] + 12 * k)[1:] for k in range(t[5] // 12)]
    sizes = [s[5] for k, s in sorted(((s[4], s) for q, s in sec.items() if q.startswith(".DVP.overlay.")))]
    out = b""
    for (lma, vma), size in zip(ov, sizes):
        out = out.ljust(vma, b"\0") + d[v[4] + lma - v[3]:][:size]
    return {"A": out}


if __name__ == "__main__":
    im = images(sys.argv[1])
    if len(sys.argv) > 2:
        c = vu.decode(im[sys.argv[2]])
        a = int(sys.argv[3], 16) if len(sys.argv) > 3 else 0
        for k in range(a, min(len(c), a + (int(sys.argv[4]) if len(sys.argv) > 4 else 9999))):
            u, l, e, i = c[k]
            j = f" ->{k + 1 + l.imm:x}" if l.op in ("B", "BAL") or l.op[:3] in ("IBE", "IBN", "IBL", "IBG") else ""
            print(f"{k:4x} {'E' if e else ' '} {vu.text(u):28} {vu.text(l)}{j}")
    else:
        for n, b in im.items():
            c = vu.decode(b)
            h = collections.Counter()
            for u, l, e, i in c:
                h[u.op + (u.bc if u.bc in "qi" else "")] += 1
                h[l.op] += 1
                h["E"] += e
                h["MDT"] += (u.w >> 27) & 7 != 0
            print(n, len(c), dict(h.most_common()))
