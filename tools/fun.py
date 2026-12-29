#!/usr/bin/env python3
"""Disassemblato di una funzione con stringhe e riferimenti: fun.py ELF [IND ...] [str:TESTO] [chi:IND]"""
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from lanerc.cache import program  # noqa: E402
from mips import show  # noqa: E402

p = program(sys.argv[1], {})
allf = {**p.funcs, **p.orphans}


def text(a):
    for va, d, _ in p.elf.segments:
        if va <= a < va + len(d):
            s = d[a - va:].split(b"\0")[0]
            if 2 < len(s) < 200 and all(9 <= c < 127 for c in s):
                return s.decode()


def walk(f):
    regs = {}
    for pc in sorted(f.insns):
        i, v = f.insns[pc], None
        if i.op == "LUI":
            regs[i.rt] = (i.w & 0xFFFF) << 16
        elif i.op in ("ADDIU", "ORI") and i.rs in regs:
            v = regs[i.rt] = (regs[i.rs] + (i.imm if i.op == "ADDIU" else i.w & 0xFFFF)) & 0xFFFFFFFF
        elif i.op in ("LW", "SW", "LB", "LBU", "LH", "LHU", "SB", "SH", "LD", "SD", "LWC1", "SWC1", "LQ", "SQ") and i.rs in regs:
            v = regs[i.rs] + i.imm
            if i.op[0] == "L" and i.op != "LWC1":
                regs.pop(i.rt, None)
        yield pc, i, v


def callers(t):
    return sorted({a for a, f in allf.items() for i in f.insns.values() if i.op in ("J", "JAL") and i.target == t})


for q in sys.argv[2:]:
    k, _, v = q.partition(":")
    if k == "str":
        for a, f in sorted(allf.items()):
            for pc, i, x in walk(f):
                if x and v in (text(x) or ""):
                    print(f"{a:08x} @{pc:08x} {x:08x} {text(x)!r}")
    elif k == "dato":
        for a, f in sorted(allf.items()):
            for pc, i, x in walk(f):
                if x == int(v, 16):
                    print(f"{a:08x} @{pc:08x} {i.op}")
    elif k == "chi":
        print(v, [hex(x) for x in callers(int(v, 16))])
    else:
        a = int(q, 16)
        if a not in allf:
            a = max(x for x in allf if x <= a)
        f = allf[a]
        print(f"== {a:08x} n={len(f.insns)} da {[hex(x) for x in callers(a)][:12]}{' presa' if a in p.taken else ''}")
        for pc, i, x in walk(f):
            s = f"  {x:08x} {text(x)!r}" if x is not None else ""
            print(f"{'>' if pc in f.leaders else ' '}{pc:06x} {show(i)}{s}")
