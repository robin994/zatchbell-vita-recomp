"""Da funzione a blocchi base con i delay slot già sciolti.

Un blocco è una lista di passi e un terminatore. Passi:
  ("i", insn)            istruzione semplice
  ("cond", insn)         valuta la condizione nella variabile `cond`
  ("addr", insn)         copia il registro di JR/JALR in `dest`
Terminatori:
  ("br", vero, falso)    ("goto", t)     ("switch", {indirizzo: t})
  ("call", f, t)         ("calli", t)    ("ret",)
  ("tail", f)            ("taili",)      ("stop",)
I bersagli t sono chiavi di blocco: pc, oppure (pc, "d") per i blocchi che contengono
solo il delay slot di un salto likely.
"""
from .decode import COND, JUMPS, LIKELY


class Block:
    __slots__ = ("key", "steps", "term")

    def __init__(self, key):
        self.key, self.steps, self.term = key, [], None

    def succs(self):
        t = self.term
        if t[0] == "br":
            return [t[1], t[2]]
        if t[0] == "goto":
            return [t[1]]
        if t[0] == "switch":
            return sorted(set(t[1].values()), key=str)
        if t[0] == "call":
            return [t[2]] if t[2] is not None else []
        if t[0] == "calli":
            return [t[1]] if t[1] is not None else []
        return []


def lift(prog, f):
    """Blocchi di `f`: {chiave: Block}. Un'uscita dalla funzione è un blocco ("x", pc)."""
    code, funcs = prog.code, prog.funcs
    order_end = prog.limits[f.start]
    leaders = set(f.leaders)
    blocks = {}
    work = [f.start]

    def ref(t):
        if f.start <= t < order_end:
            leaders.add(t)
            k = t
        else:
            k = ("x", t)
        if k not in blocks:
            work.append(k)
        return k

    while work:
        key = work.pop()
        if key in blocks:
            continue
        b = blocks[key] = Block(key)
        if isinstance(key, tuple):
            if key[0] == "x":
                b.term = ("tail", key[1]) if key[1] in funcs else ("stop",)
            else:                              # delay slot di un salto likely
                b.steps.append(("i", code[key[0] + 4]))
                b.term = ("goto", ref(code[key[0]].target))
            continue
        pc = key
        while b.term is None:
            i = code[pc]
            if pc != key and pc in leaders:
                b.term = ("goto", ref(pc))
                break
            if i.op == "ERET":
                b.term = ("stop",)
                break
            if i.op not in JUMPS:
                b.steps.append(("i", i))
                pc += 4
                if pc >= order_end:
                    b.term = ("goto", ref(pc))
                continue
            d = code.get(pc + 4)
            if d is not None and d.op in JUMPS:
                raise ValueError(f"salto nel delay slot a {pc:08x}")
            slot = [] if d is None else [("i", d)]
            if i.op in COND:
                if i.op in LIKELY:
                    b.steps.append(("cond", i))
                    k = (pc, "d")
                    work.append(k)
                    b.term = ("br", k, ref(pc + 8))
                elif i.op == "BEQ" and i.rs == i.rt:
                    b.steps += slot
                    b.term = ("goto", ref(i.target))
                else:
                    b.steps.append(("cond", i))
                    b.steps += slot
                    b.term = ("br", ref(i.target), ref(pc + 8))
            elif i.op == "J":
                b.steps += slot
                b.term = ("goto", ref(i.target))
            elif i.op == "JAL":
                b.steps += slot
                b.term = ("call", i.target, ref(pc + 8))
            elif i.op == "JALR":
                b.steps.append(("addr", i))
                b.steps += slot
                b.term = ("calli", ref(pc + 8))
            elif i.rs == 31:
                b.steps += slot
                b.term = ("ret",)
            else:
                b.steps.append(("addr", i))
                b.steps += slot
                t = f.tables.get(pc)
                b.term = ("switch", {x: ref(x) for x in t}) if t else ("taili",)
    # un capo di blocco scoperto tardi spezza i blocchi già fatti
    again = [k for k, b in blocks.items() if not isinstance(k, tuple)
             and any(s[1].pc in leaders and s[1].pc != k and s[0] == "i" and s[1].pc == k + 4 * n
                     for n, s in enumerate(b.steps))]
    if again and leaders != f.leaders:
        f.leaders = leaders
        return lift(prog, f)
    return blocks
