"""Scoperta delle funzioni e dei loro grafi di controllo in un ELF senza simboli.

Semi: entry point, bersagli di JAL, puntatori a codice nei dati, coppie LUI/ADDIU.
Poi si riempiono i buchi: ogni parola del .text deve finire in una funzione o essere
padding, altrimenti la build fallisce.
"""
import struct

from .decode import COND, JUMPS, Insn


class Func:
    def __init__(self, start):
        self.start = start
        self.insns = {}        # pc -> Insn (solo quelli raggiunti)
        self.leaders = set()
        self.tables = {}       # pc del JR -> lista di bersagli
        self.tails = {}        # pc del J/JR -> bersaglio (None: indiretto)
        self.end = start


class Program:
    def __init__(self, elf, log=print):
        self.elf, self.log = elf, log
        self.ranges = elf.text
        self.lo, self.hi = self.ranges[0][0], self.ranges[-1][1]
        self.code = {a: Insn(a, elf.word(a)) for lo, hi in self.ranges for a in range(lo, hi, 4)}
        self.funcs = {}
        self.taken = set()     # funzioni di cui si prende l'indirizzo: raggiungibili da JALR
        self.unresolved = []

    def in_text(self, a):
        return a in self.code

    def boundary(self, a):
        """Vero se `a` può iniziare una funzione: è un prologo, o prima c'è la fine di
        un'altra. Il compilatore lascia spesso resti di epilogo (`istruzione; nop`)."""
        i, before = self.code[a], self.code.get(a - 4)
        if i.w == 0 or (before and before.op in ("J", "JR", "JAL", "JALR")):
            return False                 # riempitivo o istruzione dopo un salto: un numero nei dati che somiglia a un indirizzo
        if i.op == "ADDIU" and i.rs == 29 and i.rt == 29 and i.imm < 0:
            return True
        p = a - 4
        for _ in range(10):
            while p in self.code and self.code[p].w == 0:
                p -= 4
            if p not in self.code:
                return True
            for q in (p, p - 4, p - 8):
                i = self.code.get(q)
                if i and i.op in ("J", "ERET", "JR"):
                    return True
            if self.code[p + 4].w or p - 4 not in self.code or self.code[p - 4].w:
                return False
            p -= 4
        return False

    def run(self):
        jal = {i.target for i in self.code.values() if i.op == "JAL" and self.in_text(i.target)}
        # 1. tabelle di salto, prima di tutto: i `case` non devono sembrare funzioni
        self.tables, self.table_words, self.table_base = {}, set(), {}
        for a, i in self.code.items():
            if i.op == "JR" and i.rs != 31:
                r = self._table(a, i.rs)
                if r:
                    base, self.tables[a] = r
                    self.table_base[a] = base
                    self.table_words |= {base + 4 * k for k in range(len(self.tables[a]))}
        self._labels(jal)
        cases = {x for t in self.tables.values() for x in t}
        # 2. puntatori a codice nei dati
        for addr, data in self.elf.data_runs():
            for k, (w,) in enumerate(struct.iter_unpack("<I", data[:len(data) // 4 * 4])):
                if addr + 4 * k not in self.table_words and self.in_text(w) and w not in cases:
                    if w in jal or self.boundary(w):
                        self.taken.add(w)
        # 3. coppie LUI/ADDIU che formano un indirizzo di funzione
        for a, i in self.code.items():
            if i.op != "LUI":
                continue
            for k in range(1, 24):
                j = self.code.get(a + 4 * k)
                if j is None or j.op == "JR" or (j.op == "LUI" and j.rt == i.rt):
                    break
                if j.op in ("ADDIU", "ORI") and j.rs == i.rt:
                    v = ((i.w & 0xFFFF) << 16) + (j.imm if j.op == "ADDIU" else j.w & 0xFFFF)
                    if self.in_text(v) and v not in cases and (v in jal or self.boundary(v)):
                        self.taken.add(v)
                    break
        self.solid = jal | {self.elf.entry} | {lo for lo, _ in self.ranges}
        self.starts = set(self.solid)
        # 4. punto fisso: buchi nuovi aggiungono funzioni, salti condizionati fuori le fondono
        merged, walked = set(), {}           # il percorso dipende solo da inizio e limite
        for _ in range(200):
            order = sorted(self.starts | self.taken)
            self.funcs = {}
            for s, lim in zip(order, [self._limit(x, order) for x in order]):
                if (s, lim) not in walked:
                    walked[s, lim] = self._walk(s, order)
                self.funcs[s] = walked[s, lim]
            merge = self._merges(order)
            if merge:
                merged |= merge
                self.starts -= merge
                self.taken -= merge
                continue
            # coda verso un punto che nessuno conosceva: è una funzione vera
            fresh = {t for f in self.funcs.values() for pc, t in f.tails.items()
                     if t is not None and t not in self.funcs and pc in f.insns and f.insns[pc].op == "J" and self.boundary(t)}
            if fresh:
                self.solid |= fresh
                self.starts |= fresh
                continue
            # codice morto in mezzo a una funzione (dopo un salto) resta fuori
            gaps = {g for g in self._gaps() if self.boundary(g) and g not in merged}
            if not gaps - self.starts:
                # dividere una funzione è sempre corretto (chi ci cade dentro fa una coda)
                odd = {t for f in self.funcs.values() for t in f.tails.values()
                       if t is not None and t not in self.funcs}
                if not odd:
                    break
                self.solid |= odd
                self.starts |= odd
                continue
            self.starts |= gaps
        else:
            raise RuntimeError("la scoperta delle funzioni non converge")
        # puntatori costruiti lontano dal loro LUI: valgono se cadono su un inizio noto
        for f in self.funcs.values():
            regs = {}
            for pc in sorted(f.insns):
                i = f.insns[pc]
                if i.op == "LUI":
                    regs[i.rt] = (i.w & 0xFFFF) << 16
                elif i.op in ("ADDIU", "ORI") and i.rs in regs:
                    v = regs[i.rs] + (i.imm if i.op == "ADDIU" else i.w & 0xFFFF)
                    if v in self.funcs and v not in cases:
                        self.taken.add(v)
        # frammenti che nessuno chiama (codice morto lasciato dal compilatore): fuori
        live, work = set(), list({self.elf.entry} | self.taken)
        while work:
            a = work.pop()
            if a in live or a not in self.funcs:
                continue
            live.add(a)
            f = self.funcs[a]
            work += [i.target for i in f.insns.values() if i.op == "JAL"]
            work += [t for t in f.tails.values() if t is not None]
        self.orphans = {a: f for a, f in self.funcs.items() if a not in live}
        self.bounds = sorted(self.funcs)
        self.funcs = {a: f for a, f in self.funcs.items() if a in live}
        self.unresolved = [(f.start, pc) for f in self.funcs.values() for pc, t in f.tails.items() if t is None]
        return self

    def _labels(self, jal):
        """`goto *p` di GCC: le coroutine del gioco (attesa del fotogramma dopo) salvano l'indirizzo di un'etichetta
        della loro stessa funzione. I bersagli sono tutti gli indirizzi di codice interni che la funzione costruisce."""
        import bisect
        starts = sorted(a for a in self.code if a in jal or (self.code[a].op == "ADDIU" and self.code[a].rs == 29 and self.code[a].rt == 29
                                                              and self.code[a].imm < 0 and self.boundary(a)))
        self.goto = {}
        for a, i in self.code.items():
            if i.op != "JR" or i.rs == 31 or a in self.tables:
                continue
            k = bisect.bisect_right(starts, a)
            lo, hi = starts[k - 1], starts[k] if k < len(starts) else self.hi
            if (lo, hi) not in self.goto:
                regs, out = {}, set()
                for pc in range(lo, hi, 4):
                    i = self.code[pc]
                    if i.op == "LUI":
                        regs[i.rt] = (i.w & 0xFFFF) << 16
                    elif i.op == "ADDIU" and i.rs in regs and lo < regs[i.rs] + i.imm < hi and not i.imm & 3:
                        out.add(regs[i.rs] + i.imm)
                self.goto[lo, hi] = sorted(out)
            if self.goto[lo, hi]:
                self.tables[a] = self.goto[lo, hi]

    def _merges(self, order):
        """Confini falsi: una funzione vera non si raggiunge con un ramo da un'altra."""
        import bisect
        out = set()
        solid = sorted(self.solid)
        for f in self.funcs.values():
            for pc, t in f.tails.items():
                if t is None:
                    continue
                a, b = sorted((f.start, t))
                k = bisect.bisect_right(solid, a)
                if k < len(solid) and solid[k] < b:
                    continue             # in mezzo c'è una funzione certa: il salto esce davvero (diventa una coda, vedi `odd`)
                cond = pc in f.insns and f.insns[pc].op in COND
                fall = t == pc + 4 or t == pc + 8
                if t in self.funcs and not cond and not (fall and t not in self.solid):
                    continue             # coda verso una funzione vera
                if fall and t in self.taken and f.start not in self.solid and f.start not in self.taken:
                    continue             # un resto di epilogo cade nella funzione vera
                if pc in f.insns and f.insns[pc].op == "J" and self.boundary(t):
                    continue             # coda verso una funzione ancora ignota (vedi run)
                lo, hi = sorted((f.start, t))
                k = bisect.bisect_right(order, lo)
                while k < len(order) and order[k] <= hi:
                    if order[k] not in self.solid:
                        out.add(order[k])
                    k += 1
        return out

    def _limit(self, start, order):
        import bisect
        k = bisect.bisect_right(order, start)
        end = next(hi for lo, hi in self.ranges if lo <= start < hi)
        return min(order[k], end) if k < len(order) else end

    def _walk(self, start, order):
        f = Func(start)
        limit = self._limit(start, order)
        work = [start]
        seen = set()
        f.leaders.add(start)
        while work:
            pc = work.pop()
            while True:
                if pc in seen:
                    break
                if not (start <= pc < limit):
                    f.tails[pc - 4] = pc     # si cade nella funzione seguente
                    break
                seen.add(pc)
                i = self.code[pc]
                f.insns[pc] = i
                if i.op not in JUMPS:
                    if i.op in ("ERET",):
                        break
                    pc += 4
                    continue
                d = self.code.get(pc + 4)
                f.insns[pc + 4] = d          # delay slot
                if i.op in COND:
                    if start <= i.target < limit:
                        f.leaders.add(i.target)
                        work.append(i.target)
                    else:
                        f.tails[pc] = i.target
                    # BEQ r,r è un salto incondizionato
                    if i.op == "BEQ" and i.rs == i.rt:
                        break
                    f.leaders.add(pc + 8)
                    if pc + 8 < limit:
                        # il delay slot può essere anche bersaglio: lo si ripercorre
                        pc += 8
                        continue
                    f.tails[pc + 4] = pc + 8
                    break
                if i.op == "J":
                    if start <= i.target < limit:
                        f.leaders.add(i.target)
                        work.append(i.target)
                    else:
                        f.tails[pc] = i.target
                    break
                if i.op in ("JAL", "JALR"):
                    f.leaders.add(pc + 8)
                    pc += 8
                    if pc >= limit:
                        break                # chiamata che non ritorna
                    continue
                if i.op == "JR":
                    if i.rs == 31:
                        break
                    t = self.tables.get(pc)
                    if t:
                        f.tables[pc] = t
                        for x in t:
                            if start <= x < limit:
                                f.leaders.add(x)
                                work.append(x)
                            else:
                                f.tails[pc + 1 + t.index(x) * 4] = x
                    else:
                        f.tails[pc] = None
                    break
        # un bersaglio di salto che era già stato visto come delay slot va espanso
        for a in list(f.leaders):
            if a not in f.insns and start <= a < limit:
                f.leaders.discard(a)
        f.end = max(f.insns) + 4
        return f

    def _table(self, pc, reg):
        """Cerca all'indietro  sltiu N / lui+addiu T / sll 2 / addu / lw / jr."""
        bound = base = None
        lo16 = None
        want = None
        index = spare = slot = None             # registro dell'indice; limite letto su un altro registro (ripiego)
        r = reg
        a = pc - 4
        for _ in range(40):
            i = self.code.get(a)
            if i is None or (i.op == "JR" and i.rs == 31):
                break
            if i.op == "LW" and i.rt == r and want is None:
                want, lo16 = {i.rs}, i.imm
            elif want is not None and base is None and i.op == "ADDU" and i.rd in want:
                want = {i.rs, i.rt}
            elif want is not None and base is None and i.op == "ADDIU" and i.rt in want and i.rs != 0:
                lo16 += i.imm
                want = want | {i.rs}
            elif want is not None and base is None and i.op == "LUI" and i.rt in want:
                base = ((i.w & 0xFFFF) << 16) + lo16
            elif want is not None and index is None and i.op == "SLL" and i.sa == 2 and i.rd in want:
                index = i.rt
            elif i.op == "SLTIU" and bound is None:
                if index is None or i.rs == index or slot and self._loads(a, i.rs) == slot:
                    bound = i.imm & 0xFFFF
                elif spare is None:
                    spare = i.imm & 0xFFFF   # un confronto qualsiasi messo in mezzo dal compilatore
            if index is not None and i.op == "LW" and i.rt == index:
                slot, index = (i.rs, i.imm), -1      # indice tenuto in memoria: vale il controllo sulla stessa cella
            if base is not None and bound is not None:
                break
            a -= 4
        if bound is None:
            bound = spare
        if base is None or bound is None:
            return self._far_table(pc, reg)
        out = []
        for k in range(bound):
            w = self.elf.word(base + 4 * k)
            if w is None or not self.in_text(w):
                return None
            out.append(w)
        return base, out

    def _loads(self, a, r):
        """Cella (registro, scostamento) da cui il registro `r` è stato letto poco prima di `a`."""
        for q in range(a - 4, a - 28, -4):
            i = self.code.get(q)
            if i and i.op == "LW" and i.rt == r:
                return i.rs, i.imm
        return None

    def _far_table(self, pc, reg):
        """Limite o base lontani dal salto (cicli srotolati, controlli spostati in alto): la base si cerca
        più indietro e il limite si legge dalla tabella, che finisce al primo valore fuori dalla funzione."""
        a, shifted, want, lo16 = pc - 4, set(), None, 0
        i = self.code.get(a)
        if not i or i.op != "LW" or i.rt != reg:
            return None
        want, lo16 = {i.rs}, i.imm
        i = self.code.get(a - 4)
        if not i or i.op != "ADDU" or i.rd not in want:
            return None
        want = {i.rs, i.rt}
        got = None
        for a in range(pc - 12, pc - 4 * 200, -4):
            i = self.code.get(a)
            if i is None or (i.op == "JR" and i.rs == 31):
                break
            if i.op == "SLL" and i.sa == 2 and i.rd in want and got is None:
                want = want - {i.rd}
            elif i.op == "ADDIU" and i.rt in want and i.rs != 29 and got is None:
                lo16 += i.imm
                got = i.rs
            elif i.op == "LUI" and got is not None and i.rt == got:
                base, out = ((i.w & 0xFFFF) << 16) + lo16, []
                while len(out) < 512:
                    w = self.elf.word(base + 4 * len(out))
                    if w is None or not self.in_text(w) or abs(w - pc) > 0x4000:
                        break
                    out.append(w)
                return (base, out) if len(out) > 1 else None
        return None

    def _gaps(self):
        covered = set()
        for f in self.funcs.values():
            covered.update(f.insns)
        out = set()
        a = self.lo
        prev_cov = True
        while a < self.hi:
            if a not in self.code:
                prev_cov = True
            elif a in covered:
                prev_cov = True
            elif self.code[a].w != 0:
                if prev_cov:
                    out.add(a)
                prev_cov = False
            a += 4
        return out
