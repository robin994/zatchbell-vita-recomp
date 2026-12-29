#!/usr/bin/env python3
"""Riferimenti nell'ELF. xref.py ELF [syscalls] [str:TESTO] [to:IND] [func:IND] ..."""
import json
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
from lanerc.discover import Program  # noqa: E402
from lanerc.elf import Elf  # noqa: E402

cfg = pathlib.Path(__file__).resolve().parent.parent / "config" / (pathlib.Path(sys.argv[1]).name + ".json")
e = Elf(sys.argv[1], json.loads(cfg.read_text())["text"] if cfg.exists() else None)
p = Program(e).run()
allf = {**p.funcs, **p.orphans}
owner = {pc: a for a, f in allf.items() for pc in f.insns}


def callers(t):
    return sorted({owner[a] for a, i in p.code.items() if i.op in ("JAL", "J") and i.target == t and a in owner})


def consts(f):
    """Indirizzi formati con LUI/ADDIU/ORI/load dentro la funzione."""
    regs, out = {}, []
    for pc in sorted(f.insns):
        i = f.insns[pc]
        if i.op == "LUI":
            regs[i.rt] = (i.w & 0xFFFF) << 16
        elif i.op in ("ADDIU", "ORI") and i.rs in regs:
            v = regs[i.rs] + (i.imm if i.op == "ADDIU" else i.w & 0xFFFF)
            out.append((pc, v))
            regs[i.rt] = v
        elif i.op[0] in "LS" and i.rs in regs and i.op not in ("SLL", "SRL", "SRA", "SLT", "SLTU", "SUBU"):
            out.append((pc, regs[i.rs] + i.imm))
    return out


def text(a):
    for va, d, _ in e.segments:
        if va <= a < va + len(d):
            s = d[a - va:].split(b"\0")[0]
            if 2 < len(s) < 200 and all(9 <= c < 127 for c in s):
                return s.decode()
    return None


def show(a, f):
    print(f"== {a:08x} n={len(f.insns)} chiamata da {[hex(x) for x in callers(a)][:8]}{' presa' if a in p.taken else ''}")
    for pc in sorted(f.insns):
        i = f.insns[pc]
        if i.op == "JAL":
            print(f"   {pc:08x} -> {i.target:08x}")
    for pc, v in consts(f):
        t = text(v)
        if t and v >= 0x1BEE80:
            print(f"   {pc:08x} \"{t}\"")
        elif v >> 28 == 1:
            print(f"   {pc:08x} hw {v:08x}")


def syscalls():
    for a, i in p.code.items():
        if i.op == "SYSCALL" and a in owner:
            k = p.code[a - 4]
            n = k.imm if k.op == "ADDIU" and k.rt == 3 else None
            c = callers(owner[a])
            if c or owner[a] in p.taken:
                print(f"{owner[a]:08x} n={n} ({len(allf[owner[a]].insns)} istr) da {[hex(x) for x in c][:10]}")


def strings(t0):
    for a, f in sorted(allf.items()):
        for pc, v in consts(f):
            t = text(v)
            if t and t0 in t:
                print(f"{a:08x} @{pc:08x} {v:08x} \"{t[:90]}\"  da {[hex(x) for x in callers(a)][:6]}")


# più domande in una sola analisi: "syscalls", "str:TESTO", "to:IND", "func:IND"
for q in sys.argv[2:]:
    k, _, v = q.partition(":")
    print("--", q)
    if k == "syscalls":
        syscalls()
    elif k == "str":
        strings(v)
    elif k == "to":
        print([hex(x) for x in callers(int(v, 16))])
    elif k == "func":
        show(int(v, 16), allf[int(v, 16)])
