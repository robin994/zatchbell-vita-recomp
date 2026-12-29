#!/usr/bin/env python3
"""Controllo della scoperta: parole nei dati e costanti nel codice che cadono nel .text
ma non sono state prese per funzioni. Ognuna è un possibile salto indiretto ignoto."""
import json
import pathlib
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
from lanerc.cache import program  # noqa: E402

cfg = json.load(open(sys.argv[2])) if len(sys.argv) > 2 else {}
p = program(sys.argv[1], cfg)
cases = {x for t in p.tables.values() for x in t}
allf = {**p.funcs, **p.orphans}
bad = {}
for addr, data in p.elf.data_runs():
    for k, (w,) in enumerate(struct.iter_unpack("<I", data[:len(data) // 4 * 4])):
        if addr + 4 * k not in p.table_words and p.in_text(w) and w not in p.funcs and p.code[w].w:
            bad.setdefault(w, []).append(f"dato {addr + 4 * k:08x}")
for f in p.funcs.values():
    regs = {}
    for pc in sorted(f.insns):
        i = f.insns[pc]
        if i.op == "LUI":
            regs[i.rt] = (i.w & 0xFFFF) << 16
        elif i.op in ("ADDIU", "ORI") and i.rs in regs:
            v = regs[i.rs] + (i.imm if i.op == "ADDIU" else i.w & 0xFFFF)
            if p.in_text(v) and v not in p.funcs and v not in cases and p.code[v].w and i.rt != 0:
                bad.setdefault(v, []).append(f"codice {pc:08x}")
for a, why in sorted(bad.items()):
    print(f"{a:08x} {'frammento' if a in allf else '':9} {why[:3]}  prima: {p.code[a - 8].op if a - 8 in p.code else ''} "
          f"{p.code[a - 4].op if a - 4 in p.code else ''} | {p.code[a]!r}")
print(len(bad), "sospetti;", len(p.funcs), "funzioni")
