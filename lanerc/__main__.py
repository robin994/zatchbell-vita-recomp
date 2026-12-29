"""python3 -m lanerc ELF -o gen/  [--config config/x.json] [--conservative]"""
import argparse
import json
import multiprocessing
import os
import pathlib
import re
import time

from .cache import program
from .emit import Emitter, own_float
from .lanes import F, H, L, Lanes, U
from .lift import lift


JOBS = int(os.environ.get("LANERC_JOBS", 4))


def _part_call(n):
    return _part(n)


def build(elf_path, out, config=None, aggressive=True, per_file=90, safepoints=True, log=print):
    t0 = time.time()
    cfg = json.load(open(config)) if config else {}
    hle = {int(k, 16): v for k, v in cfg.get("hle", {}).items()}
    frame = {int(k, 16) for k in cfg.get("frame", [])}          # il ciclo principale: ogni sua chiamata passa da frame_call
    over = {int(k, 16): v for k, v in cfg.get("override", {}).items()}      # riscritte a mano: l'originale resta come o_xxxxxxxx
    prog = program(elf_path, cfg)
    order = sorted(prog.funcs)
    prog.limits = dict(zip(prog.bounds, prog.bounds[1:] + [prog.hi]))
    prog.roots = {prog.elf.entry} | {int(x, 16) for x in cfg.get("roots", [])}
    prog.taken |= prog.roots & set(prog.funcs)
    missing = [hex(a) for a in hle if a not in prog.funcs]
    if missing:
        raise SystemExit(f"funzioni HLE che non esistono: {missing}")
    bad = [i for f in prog.funcs.values() for i in f.insns.values() if i.op == "UNKNOWN"]
    if bad:
        raise SystemExit(f"istruzioni ignote raggiungibili: {bad[:10]}")
    blocks = {a: lift(prog, f) for a, f in prog.funcs.items()}
    lanes = Lanes(prog, blocks, hle, aggressive).run()
    em = Emitter(prog, lanes, safepoints)
    em.cut = {int(k, 16) for k in cfg.get("cut", [])}          # blocchi oltre i quali una funzione disegna e basta: nei passi senza immagine ci si ferma
    em.ahead = {int(k, 16): v for k, v in cfg.get("ahead", {}).items()}   # blocchi che aprono il nodo di una lista: [registro, posto del puntatore al prossimo, byte]
    em.shift = {int(k, 16): v for k, v in cfg.get("shift", {}).items()}     # somme (ADDIU, ADDU) che coi testi inglesi valgono tanto di più: le posizioni dell'eseguibile americano
    out = pathlib.Path(out)
    out.mkdir(parents=True, exist_ok=True)
    made = set()

    def func(a):
        t = em.func(a)
        if a in frame:
            t = re.sub(r"\bf_([0-9a-f]{8})\(c\);", r"frame_call(c,0x\1u);", t).replace("guest_call(c,dst);", "frame_call(c,dst);")
        if a in over:
            t = t.replace(f"void f_{a:08x}(Ctx *c)", f"void o_{a:08x}(Ctx *c)", 1)
        return t

    def put(name, text):
        """Scrive solo se cambia: la compilazione riparte solo da lì."""
        made.add(name)
        p = out / name
        if not p.exists() or p.read_text() != text:
            p.write_text(text)

    todo = [a for a in order if a not in hle]
    parts = [todo[k:k + per_file] for k in range(0, len(todo), per_file)]
    files = len(parts)
    global _part                                             # i figli (fork) ereditano analisi e funzioni senza copiarle

    def _part(n):
        em.stats = {k: 0 for k in em.stats}
        put(f"code_{n:03d}.c", '#include "guest.h"\n#include "funcs.h"\n#undef RAMB\n#define RAMB ram\n' + "".join(func(a) for a in parts[n]))
        return f"code_{n:03d}.c", dict(em.stats)
    with multiprocessing.get_context("fork").Pool(JOBS) as pool:
        for name, st in pool.imap_unordered(_part_call, range(files), 4):
            made.add(name)
            for k, v in st.items():
                em.stats[k] = em.stats.get(k, 0) + v
    put("funcs.h", "#pragma once\nvoid frame_call(Ctx *c, u32 addr);\nint frame_drawing(void);\n" + "".join(f"void f_{a:08x}(Ctx *c);\n" for a in order))
    put("table.c", 
        '#include "guest.h"\n#include "funcs.h"\nconst GuestEntry guest_entries[]={\n'
        + "".join(f"{{0x{a:08x}u,f_{a:08x}}},\n" for a in order) + f"}};\nconst u32 guest_entry_count={len(order)};\n"
        f"const u32 guest_text_lo=0x{prog.lo:x}u,guest_text_hi=0x{prog.hi:x}u,guest_entry_point=0x{prog.elf.entry:x}u;\n")
    put("hle.c", 
        '#include "guest.h"\n' + "".join(f"void {n}(Ctx *c);void f_{a:08x}(Ctx *c){{{n}(c);}}\n" for a, n in sorted({**hle, **over}.items()))
        + "const GuestEntry hle_entries[]={" + "".join(f"{{0x{a:08x}u,{n}}}," for a, n in sorted(hle.items()))
        + f"{{0,0}}}};\nconst u32 hle_entry_count={len(hle)};\n")
    masks = []
    for a in order:
        fi, m = lanes.info[a], 0
        if a not in hle:
            o = lanes.outmask(fi) & ~lanes.odd.get(a, 0)     # v0 non sempre scritto: non è un ritorno
            if not own_float(fi):
                o &= ~F(0)
            m = sum(bool(o & b) << k for k, b in enumerate((L(2), U(2), L(3), U(3), F(0))))
        masks.append(str(m))
    put("masks.c", '#include "guest.h"\nconst u32 guest_out_masks[]={' + ",".join(masks) + "};\n")
    for old in out.glob("*.c"):
        if old.name not in made and not old.name.startswith("vu_"):
            old.unlink()
    um = sum(bin(fi.livein & sum(U(n) | H(n) for n in range(1, 32))).count("1") for fi in lanes.info.values())
    s = em.stats
    log(f"{len(order)} funzioni, {len(prog.orphans)} frammenti morti ({len(hle)} HLE), {files} file, {time.time() - t0:.1f} s")
    log(f"passi {s['steps']}, morti {s['dead']}, salvataggi tolti {s['saved']}, cicli vuoti tolti {s['idle']}, risultati a 32 bit {s['w32']}, a 64 bit {s['w64']}, "
        f"corsie alte in ingresso {um}")
    odd = {}
    for a, m in lanes.odd.items():
        # conta solo ciò che si legge prima di qualunque chiamata, nel primo blocco
        first, seen = lanes.info[a].blocks[a], 0
        for st in first.steps:
            if st[0] == "i":
                from .lanes import defs, uses
                if uses(st[1], -1, 0) & m & ~seen:
                    odd[a] = uses(st[1], -1, 0) & m & ~seen
                seen |= defs(st[1])
    log(f"funzioni che leggono registri fuori convenzione nel primo blocco: {len(odd)} "
        + " ".join(f"{a:08x}:{m:x}" for a, m in sorted(odd.items())[:60]))
    return prog, lanes


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("elf")
    ap.add_argument("-o", default="gen")
    ap.add_argument("--config")
    ap.add_argument("--conservative", action="store_true", help="senza togliere i salvataggi dei registri")
    a = ap.parse_args()
    build(a.elf, a.o, a.config, not a.conservative)
