#!/usr/bin/env python3
"""Rapporto sull'eseguibile: funzioni, buchi, salti indiretti, istruzioni ignote."""
import collections
import json
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
from lanerc.cache import program  # noqa: E402

cfg = json.load(open(sys.argv[2])) if len(sys.argv) > 2 else {}
p = program(sys.argv[1], cfg)
cov = set()
unk = collections.Counter()
for f in p.funcs.values():
    cov.update(f.insns)
    for i in f.insns.values():
        if i.op == "UNKNOWN":
            unk[f.start] += 1
rest = [a for a in sorted(p.code) if a not in cov and p.code[a].w]
print("funzioni", len(p.funcs), "indirizzo preso", len(p.taken), "tabelle", sum(len(f.tables) for f in p.funcs.values()))
print("istruzioni", len(cov), "scoperte ma non raggiunte", len(rest), "ignote", dict(unk))
print("jr non risolti", [(hex(a), hex(b)) for a, b in sorted(set(p.unresolved)) if a in p.funcs])
print("tail", sum(1 for f in p.funcs.values() for t in f.tails.values()))
odd = [(hex(f.start), hex(pc), hex(t)) for f in p.funcs.values() for pc, t in f.tails.items() if t and t not in p.funcs]
print("tail verso non-funzioni", odd[:20])
print("morte:", [hex(a) for a in rest][:60])
