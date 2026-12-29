#!/usr/bin/env python3
"""Disassemblato di un modulo IOP con i simboli: irx.py FILE [NOME ...]"""
import pathlib
import struct
import sys

sys.path[:0] = [str(pathlib.Path(__file__).resolve().parent.parent), str(pathlib.Path(__file__).resolve().parent)]
from lanerc.decode import Insn  # noqa: E402
from mips import show  # noqa: E402

d = open(sys.argv[1], "rb").read()
sh, n, sx = struct.unpack_from("<I", d, 32)[0], *struct.unpack_from("<HH", d, 48)
S = [struct.unpack_from("<10I", d, sh + 40 * i) for i in range(n)]
nm = lambda o: d[o:].split(b"\0")[0].decode("latin1")
sec = {nm(S[sx][4] + s[0]): (k, s) for k, s in enumerate(S)}
syms, st = [], S[sec[".symtab"][1][6]][4]
for k in range(sec[".symtab"][1][5] // 16):
    a, v, z, info, _, ix = struct.unpack_from("<IIIBBH", d, sec[".symtab"][1][4] + 16 * k)
    syms.append((nm(st + a), v, z, info, ix))
tx, t = sec[".text"]
rel = {}
for name in (".rel.text",):
    s = sec[name][1]
    for k in range(s[5] // 8):
        o, i = struct.unpack_from("<II", d, s[4] + 8 * k)
        rel[o] = (syms[i >> 8], i & 255)
fn = sorted((v - (t[3] if v >= t[3] and t[3] else 0), q) for q, v, z, info, ix in syms if ix == tx and q and (info & 15) in (0, 2) and not q.startswith((".", "gcc2", "__gnu", "$L")))
at = {v: q for v, q in fn}
base = [(s[3], q, s) for q, (k, s) in sec.items() if s[2] & 2]
def text(a):
    for b, q, s in base:
        if b <= a < b + s[5] and s[1] != 8:
            r = d[s[4] + a - b:].split(b"\0")[0]
            if len(r) > 2 and all(9 <= c < 127 for c in r):
                return repr(r.decode())
    v = [q for q, x, z, info, ix in syms if x == a and q and ix != tx]
    return v[0] if v else ""
if len(sys.argv) < 3:
    for v, q in fn:
        print(f"{v:6x} {q}")
    for q, v, z, info, ix in syms:
        if ix != tx and q and z:
            print(f"   dato {v:6x} {z:5} {q}")
    sys.exit()
for want in sys.argv[2:]:
    a = next(v for v, q in fn if q == want)
    e = min([v for v, q in fn if v > a] + [t[5]])
    print(f"== {want}")
    hi = {}
    for pc in range(a, e, 4):
        i, c = Insn(pc, struct.unpack_from("<I", d, t[4] + pc)[0]), ""
        r = rel.get(pc)
        if i.op == "LUI":
            hi[i.rt] = (i.w & 0xFFFF) << 16
        elif i.rs in hi and (i.op == "ADDIU" or i.op[0] in "LS") and i.op not in ("SLL", "SLT", "SLTU", "SRL", "SRA", "SUBU"):
            v = hi[i.rs] + i.imm
            if i.op == "ADDIU":
                hi[i.rt] = v
            c = f"  ; {v:x} {text(v)}"
        if r and not c and i.op != "LUI" and i.op != "JAL":
            c = f"  ; {r[0][0]}"
        s = show(i, lambda x: at.get(x, f"{x:x}"))
        if i.op == "JAL" and r and r[0][0]:
            s = f"jal     {r[0][0]}"
        print(f"{pc:5x} {s}{c}")
