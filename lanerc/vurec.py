"""Ricompilazione statica dei microprogrammi VU in C con intrinseci NEON.

Un nodo è (PC, stato della pipeline). Le attese, il ritardo di Q, dei flag MAC e CLIP e il
valore vecchio dei VI nei salti si risolvono qui: nel C restano solo copie tra variabili, e
solo dove qualcuno le legge. Dove nessun lettore è vicino lo stato si dimentica, così i nodi
non si moltiplicano. La vita dei valori si segue componente per componente."""
import os
import sys
from . import vu

COND = {"IBEQ": "(u16){s} == (u16){t}", "IBNE": "(u16){s} != (u16){t}", "IBLTZ": "(s16){s} < 0", "IBGTZ": "(s16){s} > 0",
        "IBLEZ": "(s16){s} <= 0", "IBGEZ": "(s16){s} >= 0"}
CLIPR = ("FCAND", "FCOR", "FCEQ", "FCGET")
MACR = ("FMAND", "FMOR", "FMEQ", "FSAND")               # FSAND: i bit Z e S vengono dagli stessi flag
EFU3 = {"ESADD": 11, "ERSADD": 18, "ELENG": 18, "ERLENG": 24, "EATANxy": 54, "EATANxz": 54, "ESUM": 12}
EFU1 = {"ESQRT": 12, "ERSQRT": 18, "ERCPR": 12, "ESIN": 29, "EATAN": 54, "EEXP": 44}
FAR = 14                                                # oltre la latenza più lunga
FMAC = ("ADD", "SUB", "MADD", "MSUB", "MUL", "OPMSUB", "OPMULA", "ADDA", "SUBA", "MADDA", "MSUBA", "MULA")


def comps(d):
    return [k for k in range(4) if d >> (3 - k) & 1]


class Program:
    """Un'immagine intera caricata a 0, o (`reloc`) un kernel che può stare ovunque: allora gli
    indirizzi sono relativi a `base` e un JR verso fuori esce col PC del kernel successivo."""
    def __init__(self, name, code, entries, all_live, reloc=False):
        self.reloc = reloc
        self.name, self.code, self.all_live = name, vu.decode(code), all_live
        self.raw = code
        self.n = len(self.code)
        # tabella di salti in testa all'immagine: le voci sono a indirizzi pari, con qualche buco
        table = [pc for pc in range(0, min(self.n, 0x80), 2) if self.code[pc][1].op == "B"] if self.n > 512 and not reloc else []
        back = [pc + 2 for pc in range(self.n) if self.code[pc][1].op == "JALR"] if reloc else []      # il kernel chiamato torna qui
        self.entries = sorted(set(table) | set(entries) | set(back))
        self.targets = {}
        for pc, (_, l, _, _) in enumerate(self.code):
            if l.op == "IADDIU" and l.fs & 15 == 0 and l.imm < self.n and not reloc:
                self.targets.setdefault(l.ft & 15, set()).add(l.imm)
            elif l.op in ("BAL", "JALR"):
                self.targets.setdefault(l.ft & 15, set()).add(pc + 2)
        # il registro di ritorno può passare da un altro o dalla memoria: ogni JR vede tutte le costanti
        every = set().union(*self.targets.values()) if self.targets else set()
        self.targets = {r: every for r in range(16)}
        bad = {l.op for u, l, _, _ in self.code if l.op in ("FSEQ", "FSOR") or l.op == "UNKNOWN" or l.op == "FSAND" and l.imm & 0xfcc}
        if bad:
            raise SystemExit(f"VU {name}: istruzioni non previste {bad}")
        self.lookahead()

    def goes(self, pc):
        """Dove porta il salto a pc: (condizionato, destinazioni)."""
        l = self.code[pc][1]
        if l.op in ("B", "BAL"):
            return False, [pc + 1 + l.imm]
        if l.op in ("JR", "JALR"):
            return False, sorted(self.targets.get(l.fs & 15, ()))
        if l.op in COND:
            return True, [pc + 1 + l.imm]
        return None, []

    def lookahead(self):
        """near[pc]: tra quante istruzioni, al minimo, qualcuno legge Q, MAC o CLIP."""
        def reads(pc):
            u, l, _, _ = self.code[pc]
            return u.bc == "q" or l.op in CLIPR or l.op in MACR
        near = [0 if reads(pc) else FAR for pc in range(self.n)]
        succ = []
        for pc in range(self.n):
            s = [pc + 1]
            if pc and self.goes(pc - 1)[0] is not None:
                s = s + self.goes(pc - 1)[1]            # pc + 1 resta: ci si può arrivare anche saltando
            succ.append([x for x in s if x < self.n])
        for _ in range(FAR):
            for pc in range(self.n):
                near[pc] = min([near[pc]] + [near[s] + 1 for s in succ[pc]])
        self.near = near

    # --- pipeline ------------------------------------------------------------------
    def step(self, pc, st):
        """Il nodo (pc, st): cosa si vede, quanto si aspetta, dove si va."""
        q, mac, clip, vf, vi, old, br, stop, pq = st
        u, l, ebit, ibit = self.code[pc]
        vfr, vir = dict(vf), dict(vi)
        wait = 0

        def want(reg, ks):
            nonlocal wait
            for k in ks:
                wait = max(wait, vfr.get(reg * 4 + k, 0))
        n = u.op
        if n != "NOP":
            if n in ("OPMULA", "OPMSUB"):
                want(u.fs, range(3)); want(u.ft, range(3))
            elif n == "CLIP":
                want(u.fs, range(3)); want(u.ft, [3])
            else:
                want(u.fs, comps(u.d))
                if not u.bc and n[:4] not in ("ITOF", "FTOI") and n != "ABS":
                    want(u.ft, comps(u.d))
            if u.bc and u.bc in "xyzw":
                want(u.ft, ["xyzw".index(u.bc)])
        o = l.op
        fsf, ftf = l.d & 3, l.d >> 2
        if o in ("SQ", "MOVE", "SQI", "SQD"):
            want(l.fs, comps(l.d))
        if o == "MR32":
            want(l.fs, [(k + 1) & 3 for k in comps(l.d)])
        if o in ("DIV", "RSQRT", "MTIR"):
            want(l.fs, [fsf])
        if o in ("DIV", "SQRT", "RSQRT"):
            want(l.ft, [ftf])
        if o in ("DIV", "SQRT", "RSQRT", "WAITQ"):
            wait = max(wait, q or 0)
        if o in EFU3:
            want(l.fs, comps(l.d))
        if o in EFU1:
            want(l.fs, [fsf])
        if o in EFU3 or o in EFU1:
            wait = max(wait, pq or 0)
        if o == "WAITP" and pq:
            wait = max(wait, pq - 1)
        s, t = l.fs & 15, l.ft & 15
        if o not in ("LOI", "NOP", "SQ", "MOVE", "MR32", "MFP", "WAITP") and o not in EFU3 and o not in EFU1:
            wait = max(wait, vir.get(s, 0))
        if o in ("SQ", "ISW", "IBEQ", "IBNE", "ISWR", "SQI", "SQD") or o in ("IADD", "ISUB", "IADDI", "IAND", "IOR"):
            wait = max(wait, vir.get(t, 0))
        act = dict(q=q is not None and q <= wait, p=pq is not None and pq <= wait, mac=[p for r, p in mac if r <= wait], clip=[p for r, p in clip if r <= wait])
        if act["q"]:
            q = None
        if act["p"]:
            pq = None
        dt = wait + 1
        pq = None if pq is None else pq - dt
        q = None if q is None else q - dt
        mac = [(r - dt, p) for r, p in mac if r > wait]
        clip = [(r - dt, p) for r, p in clip if r > wait]
        vfr = {a: r - dt for a, r in vfr.items() if r > dt}
        vir = {a: r - dt for a, r in vir.items() if r > dt}
        if o in ("DIV", "SQRT"):
            q = 6
        elif o == "RSQRT":
            q = 12
        if o in EFU3 or o in EFU1:
            pq = (EFU3.get(o) or EFU1[o]) - 1
        if n in FMAC:
            mac.append((3, pc))
        if o == "FCSET":
            clip.append((3, pc))
        if n == "CLIP":
            clip.append((3, pc))
        for lst in (mac, clip):
            if len({p for _, p in lst}) != len(lst):
                raise SystemExit(f"VU {self.name}: {pc:x} si accavalla con se stessa")
        if n not in ("NOP", "CLIP") and n[-1] != "A":
            reg = u.ft if n[:4] in ("ITOF", "FTOI") or n == "ABS" else u.fd
            for k in comps(u.d):
                vfr[reg * 4 + k] = 3
        w = self.lower_vf(pc)
        if w:
            for k in comps(l.d):
                vfr[w * 4 + k] = 3
        if o in ("ILW", "ILWR") and t:
            vir[t] = 3
        # --- dove si va ---
        nold = 0
        if o in ("IADDIU", "ISUBIU", "IADDI", "SQI", "SQD"):
            nold = t
        elif o in ("IADD", "ISUB", "IAND", "IOR"):
            nold = l.fd & 15
        elif o in ("LQI", "LQD"):
            nold = s
        cond, tg = self.goes(pc)
        nbr = None
        if cond is not None:
            nbr = ("r", l.fs & 15) if o in ("JR", "JALR") else ("c" if cond else "u", tg[0])
        if br and nbr and br[0] != "u":              # la variabile del salto è una sola
            raise SystemExit(f"VU {self.name}: salto nel ritardo di un altro a {pc:x}")
        outs = [pc + 1] if not br else [br[1], pc + 1] if br[0] == "c" else [br[1]] if br[0] == "u" else sorted(self.targets.get(br[1], ()))
        if stop:
            return act, [], outs, wait
        succ = []
        for x in outs:
            if x >= self.n:
                raise SystemExit(f"VU {self.name}: si esce dall'immagine da {pc:x}")
            far = self.near[x] + 1 >= FAR
            nx = self.code[x][1]
            keep = nold if nx.op in COND and nold in (nx.fs & 15, nx.ft & 15 if nx.op in ("IBEQ", "IBNE") else -1) else 0
            if far:
                ns = (None, (), (), (), (), keep, nbr, bool(ebit), pq)
            else:
                ns = (q, tuple(mac), tuple(clip), tuple(sorted(vfr.items())), tuple(sorted(vir.items())), keep, nbr, bool(ebit), pq)
            succ.append((x, ns, (q is not None, [p for _, p in mac], [p for _, p in clip]) if far else None))
        return act, succ, outs, wait

    def lower_vf(self, pc):
        u, l, _, _ = self.code[pc]
        if l.op not in ("LQ", "LQI", "LQD", "MOVE", "MR32", "MFIR", "MFP"):
            return 0
        n = u.op
        if n not in ("NOP", "CLIP") and n[-1] != "A" and (u.ft if n[:4] in ("ITOF", "FTOI") or n == "ABS" else u.fd) == l.ft:
            return 0                                    # vince l'upper
        return l.ft

    def explore(self):
        zero = (None, (), (), (), (), 0, None, False, None)
        self.nodes, todo = {}, [(e, zero) for e in self.entries]
        seen = set(self.entries)
        while todo:
            key = todo.pop()
            if key in self.nodes:
                continue
            act, succ, outs, wait = self.step(*key)
            self.nodes[key] = (act, succ, outs, wait)
            todo += [(x, s) for x, s, _ in succ]
            if key[1][7]:                               # fine: da qui riprende MSCNT
                for x in outs:
                    if x < self.n and x not in seen and (not self.reloc or any(c[1].op in ("B", "JR") for c in self.code[x:])):   # dopo l'ultimo E c'è solo riempimento
                        seen.add(x); todo.append((x, zero))
        self.entries = sorted(seen)
        self.zero = zero
        self.order = sorted(self.nodes, key=lambda k: (k[0], repr(k[1])))
        self.ids = {k: i for i, k in enumerate(self.order)}

    # --- vita dei valori -------------------------------------------------------------
    # bit 0-127 VF, 128-131 ACC, 132-147 VI, poi i, q, qn, mac, clip, cn, old e i valori in volo
    VI, I, Q, QN, MAC, CLIP, CN, OLD, BR, JT, P, PN = 132, 148, 149, 150, 151, 152, 153, 154, 155, 156, 157, 158

    def fly(self, kind, pc):
        return 160 + 2 * pc + kind

    def effects(self, key):
        """Passi del nodo in ordine: (scrive, legge)."""
        pc, st = key
        u, l, ebit, ibit = self.code[pc]
        act, succ, _, _ = self.nodes[key]
        V = lambda r, ks: sum(1 << (r * 4 + k) for k in ks) if r else 0
        B = lambda b: 1 << b
        I = lambda r: 1 << (self.VI + (r & 15)) if r & 15 else 0
        steps = []
        if act["q"]:
            steps.append((B(self.Q), B(self.QN), None))
        if act["p"]:
            steps.append((B(self.P), B(self.PN), None))
        for p in act["mac"][-1:]:
            steps.append((B(self.MAC), B(self.fly(0, p)), None))
        for p in act["clip"][-1:]:
            steps.append((B(self.CLIP), B(self.fly(1, p)), None))
        w = r = 0
        side = False
        n, d = u.op, comps(u.d)
        uw = ur = 0
        if n != "NOP":
            if n in ("OPMULA", "OPMSUB"):
                ur = V(u.fs, range(3)) | V(u.ft, range(3))
                d = [0, 1, 2]
            elif n == "CLIP":
                ur = V(u.fs, range(3)) | V(u.ft, [3]) | B(self.CN)
            else:
                ur = V(u.fs, d)
                if u.bc == "q":
                    ur |= B(self.Q)
                elif u.bc == "i":
                    ur |= B(self.I)
                elif u.bc:
                    ur |= V(u.ft, ["xyzw".index(u.bc)])
                elif n[:4] not in ("ITOF", "FTOI") and n != "ABS":
                    ur |= V(u.ft, d)
            if n in ("MADD", "MSUB", "MADDA", "MSUBA", "OPMSUB"):
                ur |= sum(1 << (128 + k) for k in d)
            if n == "CLIP":
                uw = B(self.CN) | B(self.fly(1, pc))
            elif n[-1] == "A":
                uw = sum(1 << (128 + k) for k in d)
            else:
                uw = V(u.ft if n[:4] in ("ITOF", "FTOI") or n == "ABS" else u.fd, d)
        o, s, t = l.op, l.fs, l.ft
        ld = comps(l.d)
        lw = lr = 0
        if o in ("LQ", "LQI", "LQD"):
            lr = I(s)
        elif o in ("SQ", "SQI", "SQD"):
            lr = V(s, ld) | I(t); side = True
        elif o in ("ILW", "ILWR"):
            lr = I(s); lw = I(t)
        elif o in ("ISW", "ISWR"):
            lr = I(s) | I(t); side = True
        elif o in ("IADDIU", "ISUBIU", "IADDI"):
            lr = I(s); lw = I(t)
        elif o in ("IADD", "ISUB", "IAND", "IOR"):
            lr = I(s) | I(t); lw = I(l.fd)
        elif o in ("FCEQ", "FCAND", "FCOR"):
            lr = B(self.CLIP); lw = I(1)
        elif o == "FCGET":
            lr = B(self.CLIP); lw = I(t)
        elif o == "FCSET":
            lw = B(self.CN) | B(self.fly(1, pc))
        elif o in MACR:
            lr = B(self.MAC) | (I(s) if o != "FSAND" else 0); lw = I(t)
        elif o in COND:
            lr = I(s) | (I(t) if o in ("IBEQ", "IBNE") else 0) | (B(self.OLD) if st[5] else 0); lw = B(self.BR)
        elif o in ("BAL",):
            lw = I(t)
        elif o in ("JR", "JALR"):
            lr = I(s); lw = B(self.JT) | (I(t) if o == "JALR" else 0)
        elif o in ("MOVE",):
            lr = V(s, ld)
        elif o == "MR32":
            lr = V(s, [(k + 1) & 3 for k in ld])
        elif o in ("DIV", "RSQRT"):
            lr = V(s, [l.d & 3]) | V(t, [l.d >> 2]); lw = B(self.QN)
        elif o == "SQRT":
            lr = V(t, [l.d >> 2]); lw = B(self.QN)
        elif o == "MTIR":
            lr = V(s, [l.d & 3]); lw = I(t)
        elif o == "MFIR":
            lr = I(s)
        elif o in EFU3 or o in EFU1:
            lr = V(s, ld if o in EFU3 else [l.d & 3]); lw = B(self.PN)
        elif o == "MFP":
            lr = B(self.P)
        elif o in ("XTOP", "XITOP"):
            lw = I(t)
        elif o == "XGKICK":
            lr = I(s); side = True
        elif o == "LOI":
            lw = B(self.I)
        if o in ("LQI", "LQD"):
            lw |= I(s)
        if o in ("SQI", "SQD"):
            lw |= I(t)
        if self.lower_vf(pc):
            lw |= V(self.lower_vf(pc), ld)
        steps.append(((uw, lw), (ur, lr), side))
        flag = n in FMAC
        return steps, flag

    def analyse(self, live=0):
        self.eff = {k: self.effects(k) for k in self.order}
        full = (1 << 149) - 1 | 1 << self.Q | 1 << self.CN | 1 << self.MAC | 1 << self.P
        # forse scritti da qui indietro
        self.may = {k: 0 for k in self.order}
        todo = list(self.order)
        while todo:
            k = todo.pop()
            w = self.may[k]
            for a in self.eff[k][0]:
                w |= a[0][0] | a[0][1] if isinstance(a[0], tuple) else a[0]
            if self.eff[k][1]:
                w |= 1 << self.MAC
            for x, s, _ in self.nodes[k][1]:
                if w & ~self.may[(x, s)]:
                    self.may[(x, s)] |= w
                    todo.append((x, s))
        self.exit_live = full if self.all_live else live
        self.preds = {k: set() for k in self.order}
        for k in self.order:
            for x, s, _ in self.nodes[k][1]:
                self.preds[(x, s)].add(k)
        self.live = {k: 0 for k in self.order}
        while True:
            todo = list(self.order)
            while todo:
                k = todo.pop()
                b = self.before(k, self.after(k))
                if b != self.live[k]:
                    self.live[k] = b
                    todo += self.preds[k]
            u = self.exit_live
            for e in self.entries:
                u |= self.live[(e, self.zero)]
            for now, new in ((self.Q, self.QN), (self.P, self.PN), (self.CN, self.CLIP)):       # entrando valgono lo stesso
                if u >> new & 1:
                    u |= 1 << now
            u &= full
            if u == self.exit_live:
                break
            self.exit_live = u

    def exits(self, k):
        st = k[1]
        return st[7] or st[6] is not None and st[6][0] == "r"

    def out_set(self, k):
        """Quello che si salva uscendo da k."""
        w = self.may[k]
        for a in self.eff[k][0]:
            w |= a[0][0] | a[0][1] if isinstance(a[0], tuple) else a[0]
        if self.eff[k][1]:
            w |= 1 << self.MAC
        if w >> self.QN & 1:
            w |= 1 << self.Q
        if w >> self.PN & 1:
            w |= 1 << self.P
        return w & self.exit_live

    def pend_at_exit(self, k):
        """Valore finale di MAC all'uscita: l'ultimo prodotto, se ancora in volo."""
        pc, st = k
        if self.eff[k][1]:
            return pc
        act = self.nodes[k][0]
        left = [p for _, p in st[1] if p not in act["mac"]]
        return left[-1] if left else None

    def after(self, k):
        """Vivi dopo il nodo."""
        v = 0
        if self.exits(k):
            v |= self.out_set(k)
            if v >> self.Q & 1:
                v |= 1 << self.QN
            if v >> self.P & 1:
                v |= 1 << self.PN
            if v >> self.MAC & 1 and self.pend_at_exit(k) is not None:
                v = v & ~(1 << self.MAC) | 1 << self.fly(0, self.pend_at_exit(k))
        for x, s, commit in self.nodes[k][1]:
            a = self.live[(x, s)]
            if commit:
                a = self.committed(a, commit)
            v |= a
        br = k[1][6]
        if br and br[0] == "c":
            v |= 1 << self.BR
        if br and br[0] == "r":
            v |= 1 << self.JT
        return v

    def committed(self, a, commit):
        q, mac, clip = commit
        if q and a >> self.Q & 1:
            a = a & ~(1 << self.Q) | 1 << self.QN
        if mac and a >> self.MAC & 1:
            a = a & ~(1 << self.MAC) | 1 << self.fly(0, mac[-1])
        if clip and a >> self.CLIP & 1:
            a = a & ~(1 << self.CLIP) | 1 << self.fly(1, clip[-1])
        return a

    def before(self, k, a):
        steps, flag = self.eff[k]
        for w, r, side in reversed(steps):
            if isinstance(w, tuple):
                need = 0
                m = 1 << self.fly(0, k[0])
                if flag and a & m:                      # i flag leggono tutto l'upper
                    a &= ~m
                    need |= r[0]
                old = 1 << self.OLD
                if a & old:
                    a &= ~old
                    need |= w[1] >> self.VI & 0xffff and w[1] & 0xffff << self.VI
                if w[0] & a:
                    need |= self.upper_reads(k[0], w[0] & a, r[0])
                if w[1] & a or side:
                    need |= r[1]
                a = a & ~(w[0] | w[1]) | need
            elif w & a:
                a = a & ~w | r
        return a

    def upper_reads(self, pc, w, r):
        """Le sole componenti che servono a quelle scritte."""
        u = self.code[pc][0]
        if u.op in ("CLIP", "OPMULA", "OPMSUB"):
            return r
        dest = w >> 128 & 15 if u.op[-1] == "A" else w >> 4 * (u.ft if u.op[:4] in ("ITOF", "FTOI") or u.op == "ABS" else u.fd) & 15
        ks = [c for c in range(4) if dest >> c & 1]
        out = r & ~((1 << 132) - 1)
        if u.fs:
            out |= sum(1 << (u.fs * 4 + c) for c in ks)
        if u.op in ("MADD", "MSUB", "MADDA", "MSUBA"):
            out |= sum(1 << (128 + c) for c in ks)
        if u.ft and u.bc and u.bc in "xyzw":
            out |= 1 << (u.ft * 4 + "xyzw".index(u.bc))
        elif u.ft and not u.bc and u.op[:4] not in ("ITOF", "FTOI") and u.op != "ABS":
            out |= sum(1 << (u.ft * 4 + c) for c in ks)
        return out

    # --- C -----------------------------------------------------------------------------
    def assign(self, reg, bits_live, d, expr):
        """Scrive le componenti d (lista) di reg; le altre si conservano solo se vive."""
        base = 128 if reg == "acc" else int(reg[2:]) * 4
        alive = [k for k in range(4) if bits_live >> (base + k) & 1]
        want = [k for k in d if k in alive]
        keep = [k for k in alive if k not in d]
        if not want:
            return None
        if not keep:
            return f"{reg} = {expr};"
        if len(keep) == 1:
            return f"{reg} = SETL({expr}, {reg}, {keep[0]});"
        if len(want) == 1:
            return f"{reg} = SETL({reg}, {expr}, {want[0]});"
        if want == [0, 1]:
            return f"{reg} = LOHI({expr}, {reg});"
        if want == [2, 3]:
            return f"{reg} = LOHI({reg}, {expr});"
        return f"{reg} = BLEND({sum(8 >> k for k in want)}, {expr}, {reg});"

    def emit_node(self, k, out):
        pc, st = k
        u, l, ebit, ibit = self.code[pc]
        act, succ, outs, _ = self.nodes[k]
        aft = self.after(k)
        L = lambda b: aft >> b & 1
        steps, flag = self.eff[k]
        # vivi subito dopo i commit
        mid = self.before_main(k, aft)
        if act["q"] and mid >> self.Q & 1:
            out.append("q = qn;")
        if act["p"] and mid >> self.P & 1:
            out.append("p = pn;")
        if act["mac"] and mid >> self.MAC & 1:
            out.append(f"mac = mq{act['mac'][-1]:x};")
        if act["clip"] and mid >> self.CLIP & 1:
            out.append(f"clip = cq{act['clip'][-1]:x};")
        V = lambda r: f"vf{r}"
        I = lambda r: f"vi{r & 15}" if r & 15 else "0u"
        o, s, t = l.op, l.fs, l.ft
        pre, post = [], []
        w = self.lower_vf(pc)
        wl = w and aft >> (w * 4) & 15 and any(aft >> (w * 4 + c) & 1 for c in comps(l.d))
        n = u.op
        up_dest = None
        if n not in ("NOP", "CLIP"):
            up_dest = "acc" if n[-1] == "A" else V(u.ft if n[:4] in ("ITOF", "FTOI") or n == "ABS" else u.fd)
        tmp = lambda reg: up_dest == reg                # l'upper sta per scrivere quello che il lower legge
        src = lambda r: (pre.append(f"const VF ls = {V(r)};") or "ls") if tmp(V(r)) and r else V(r)
        addr = lambda r, imm: f"M[({I(r)} + {imm & 0xffffffff:#x}u) & MASK]" if imm else f"M[{I(r)} & MASK]"
        wi = None                                       # (registro, espressione)
        if o == "LQ" and wl:
            post.append(self.assign(V(w), aft, comps(l.d), f"LD({addr(s, l.imm)})"))
        elif o == "LQI":
            if wl:
                post.append(self.assign(V(w), aft, comps(l.d), f"LD({addr(s, 0)})"))
            wi = (s, f"({I(s)} + 1) & 0xffff")
        elif o == "LQD":
            if wl:
                post.append(self.assign(V(w), aft, comps(l.d), f"LD({addr(s, -1)})"))
            wi = (s, f"({I(s)} - 1) & 0xffff")
        elif o in ("SQ", "SQI", "SQD"):
            a = addr(t, l.imm if o == "SQ" else 0 if o == "SQI" else -1)
            pre.append(f"ST{'' if l.d == 15 else 'M'}({a}, {V(s)}{'' if l.d == 15 else f', {l.d}'});")
            if o != "SQ":
                wi = (t, f"({I(t)} {'+' if o == 'SQI' else '-'} 1) & 0xffff")
        elif o in ("ILW", "ILWR"):
            wi = (t, f"(u16){addr(s, l.imm if o == 'ILW' else 0)}.w[{comps(l.d)[-1] if l.d else 0}]")
        elif o in ("ISW", "ISWR"):
            pre += [f"{addr(s, l.imm if o == 'ISW' else 0)}.w[{c}] = {I(t)};" for c in comps(l.d)]
        elif o == "IADDIU":
            wi = (t, f"({I(s)} + {l.imm:#x}u) & 0xffff" if s & 15 else f"{l.imm:#x}u")
        elif o == "ISUBIU":
            wi = (t, f"({I(s)} - {l.imm:#x}u) & 0xffff")
        elif o == "IADDI":
            wi = (t, f"({I(s)} + {l.imm & 0xffffffff:#x}u) & 0xffff")
        elif o in ("IADD", "ISUB"):
            wi = (l.fd, f"({I(s)} {'+' if o == 'IADD' else '-'} {I(t)}) & 0xffff")
        elif o in ("IAND", "IOR"):
            wi = (l.fd, f"{I(s)} {'&' if o == 'IAND' else '|'} {I(t)}")
        elif o == "FCEQ":
            wi = (1, f"clip == {l.imm:#x}u")
        elif o == "FCAND":
            wi = (1, f"(clip & {l.imm:#x}u) != 0")
        elif o == "FCOR":
            wi = (1, f"(clip | {l.imm:#x}u) == 0xffffffu")
        elif o == "FCGET":
            wi = (t, "clip & 0xfff")
        elif o == "FCSET":
            if L(self.CN):
                pre.append(f"cn = {l.imm:#x}u;")
            if L(self.fly(1, pc)):
                pre.append(f"cq{pc:x} = {l.imm:#x}u;")
        elif o in MACR:
            wi = (t, {"FMAND": f"mac & {I(s)}", "FMOR": f"mac | {I(s)}", "FMEQ": f"mac == {I(s)}",
                      "FSAND": f"(((mac & 15) != 0) | ((mac & 0xf0) != 0) << 1) & {l.imm:#x}u"}[o])
        elif o in COND:
            old = st[5]
            pre.append("br = " + COND[o].format(s="old" if old and old == s & 15 else I(s), t="old" if old and old == t & 15 else I(t)) + ";")
        elif o in ("BAL", "JALR"):
            wi = (t, f"base + {pc + 2:#x}u" if self.reloc else f"{pc + 2:#x}u")
        if o in ("JR", "JALR"):
            pre.append(f"jt = {I(s)};")
        if o == "MOVE" and wl:
            x = src(s)
            post.append(self.assign(V(w), aft, comps(l.d), x))
        elif o == "MR32" and wl:
            x = src(s)
            post.append(self.assign(V(w), aft, comps(l.d), f"vextq_f32({x}, {x}, 1)"))
        elif o in ("DIV", "RSQRT") and L(self.QN):
            pre.append(f"qn = {'ps2_div' if o == 'DIV' else 'ps2_rsqrt'}(LANE({V(s)}, {l.d & 3}), LANE({V(t)}, {l.d >> 2}));")
        elif o == "SQRT" and L(self.QN):
            pre.append(f"qn = ps2_sqrt(LANE({V(t)}, {l.d >> 2}));")
        elif o == "MTIR":
            wi = (t, f"F2U({V(s)}, {l.d & 3}) & 0xffff")
        elif o == "MFIR" and wl:
            post.append(self.assign(V(w), aft, comps(l.d), f"FROMI({I(s)})"))
        elif (o in EFU3 or o in EFU1) and L(self.PN):
            pre.append(f"pn = {o}({V(s)}, {l.d & 3 if o in EFU1 else l.d});")
        elif o == "MFP" and wl:
            post.append(self.assign(V(w), aft, comps(l.d), "vdupq_n_f32(p)"))
        elif o in ("XTOP", "XITOP"):
            wi = (t, "v->top" if o == "XTOP" else "v->itop")
        elif o == "XGKICK":
            post.append(f"v->kick(v, {I(s)} & MASK);")
        elif o == "LOI" and L(self.I):
            post.append(f"i = I2F({l.imm:#x}u);")
        if wi and wi[0] & 15:
            r = wi[0] & 15
            if L(self.OLD):
                pre.append(f"old = {I(r)};")
            if L(self.VI + r):
                if o in ("MTIR",) and tmp(V(s)):
                    pre.append(f"const u32 lw = {wi[1]};")
                    post.append(f"{I(r)} = lw;")
                else:
                    post.append(f"{I(r)} = {wi[1]};")
        # il lower che carica dalla memoria legge prima, ma l'upper non tocca né memoria né VI
        up = []
        if n == "CLIP":
            if L(self.CN) or L(self.fly(1, pc)):
                up.append(f"cn = (cn << 6 | CLIP({V(u.fs)}, {V(u.ft)})) & 0xffffff;")
            if L(self.fly(1, pc)):
                up.append(f"cq{pc:x} = cn;")
        elif n != "NOP":
            fm = L(self.fly(0, pc)) and flag
            e = self.upper_expr(u)
            d = comps(u.d) if n not in ("OPMULA", "OPMSUB") else [0, 1, 2]
            a = self.assign(up_dest, aft, d, "r" if fm else e) if up_dest != "vf0" else None
            if fm:
                up.append(f"const VF r = {e};")
                up.append(f"mq{pc:x} = MACF(r, {sum(8 >> c for c in d)});")
            if a:
                up.append(a)
        body = pre + up + [p for p in post if p]
        if any(b.startswith("const ") for b in body):
            body = ["{"] + body + ["}"]
        out += body
        # --- uscita e salti
        br = st[6]
        if st[7]:
            self.emit_exit(k, out, outs, br)
            return
        def go(x, s, commit):
            r = []
            a = self.live[(x, s)]
            if commit:
                q, mac, clip = commit
                if q and a >> self.Q & 1:
                    r.append("q = qn;")
                if mac and a >> self.MAC & 1:
                    r.append(f"mac = mq{mac[-1]:x};")
                if clip and a >> self.CLIP & 1:
                    r.append(f"clip = cq{clip[-1]:x};")
            return " ".join(r + [f"goto n{self.ids[(x, s)]};"])
        self.used.update(self.ids[(x, s)] for x, s, _ in succ)
        if br and br[0] == "c":
            out.append(f"if (br) {{ {go(*succ[0])} }}")
            out.append(go(*succ[1]))
        elif br and br[0] == "r":
            if succ:
                out.append("switch ((jt - base) & 0x7ff) {" if self.reloc else "switch (jt) {")
                for x in succ:
                    out.append(f"case {x[0]:#x}: {go(*x)}")
                out.append("}")
            self.emit_exit(k, out, outs, ("bail",))
        else:
            out.append(go(*succ[0]))

    def before_main(self, k, a):
        steps, flag = self.eff[k]
        keep = self.eff[k]
        self.eff[k] = (steps[-1:], flag)
        r = self.before(k, a)
        self.eff[k] = keep
        return r

    def upper_expr(self, u):
        a, b, n = f"vf{u.fs}", f"vf{u.ft}", u.op
        if n[:4] == "ITOF":
            return f"ITOF({a}, {n[4:]})"
        if n[:4] == "FTOI":
            return f"FTOI({a}, {n[4:]})"
        if n == "ABS":
            return f"VABS({a})"
        if n in ("OPMULA", "OPMSUB"):
            x = f"vmulq_f32(ROT1({a}), ROT2({b}))"
            return x if n == "OPMULA" else f"vsubq_f32(acc, {x})"
        base = n[:-1] if n in ("ADDA", "SUBA", "MADDA", "MSUBA", "MULA") else n
        if u.bc in ("q", "i"):
            x = u.bc
            return {"MUL": f"vmulq_n_f32({a}, {x})", "MADD": f"MLAN(acc, {a}, {x})", "MSUB": f"MLSN(acc, {a}, {x})",
                    "ADD": f"vaddq_f32({a}, vdupq_n_f32({x}))", "SUB": f"vsubq_f32({a}, vdupq_n_f32({x}))",
                    "MAX": f"VMAX({a}, vdupq_n_f32({x}))", "MINI": f"VMIN({a}, vdupq_n_f32({x}))"}[base]
        pos = "P" if u.ft == 0 else ""                  # VF0 non è mai negativo
        if u.bc:
            c = "xyzw".index(u.bc)
            return {"MUL": f"MULL({a}, {b}, {c})", "MADD": f"MLAL(acc, {a}, {b}, {c})", "MSUB": f"MLSL(acc, {a}, {b}, {c})",
                    "ADD": f"vaddq_f32({a}, DUP({b}, {c}))", "SUB": f"vsubq_f32({a}, DUP({b}, {c}))",
                    "MAX": f"VMAX{pos}({a}, DUP({b}, {c}))", "MINI": f"VMIN{pos}({a}, DUP({b}, {c}))"}[base]
        return {"MUL": f"vmulq_f32({a}, {b})", "MADD": f"MLA(acc, {a}, {b})", "MSUB": f"MLS(acc, {a}, {b})", "ADD": f"vaddq_f32({a}, {b})",
                "SUB": f"vsubq_f32({a}, {b})", "MAX": a if u.fs == u.ft else f"VMAX{pos}({a}, {b})", "MINI": a if u.fs == u.ft else f"VMIN{pos}({a}, {b})"}[base]

    def emit_exit(self, k, out, outs, br):
        w = self.out_set(k)
        for r in range(1, 32):
            self.save(out, f"v->vf[{r}]", f"vf{r}", w >> 4 * r & 15, self.exit_live >> 4 * r & 15)
        self.save(out, "v->acc", "acc", w >> 128 & 15, self.exit_live >> 128 & 15)
        for r in range(1, 16):
            if w >> (self.VI + r) & 1:
                out.append(f"v->vi[{r}] = (u16)vi{r};")
        if w >> self.I & 1:
            out.append("v->i = i;")
        if w >> self.Q & 1:
            out.append("v->q = qn;")
        if w >> self.P & 1:
            out.append("v->p = pn;")
        if w >> self.CN & 1:
            out.append("v->clip = cn;")
        if w >> self.MAC & 1:
            p = self.pend_at_exit(k)
            out.append("v->mac = " + ("mac;" if p is None else f"mq{p:x};"))
        b, end = ("base + ", "return 1;") if self.reloc else ("", "return;")
        if br == ("bail",):
            out.append("v->pc = jt & 0x7ff; return 0;" if self.reloc else "vu_bail(v, jt); return;")
        elif br and br[0] == "c":
            out.append(f"v->pc = {b}(br ? {outs[0]:#x} : {outs[1]:#x}); {end}")
        elif br and br[0] == "r":
            out.append(f"v->pc = jt; {end}")
        else:
            out.append(f"v->pc = {b}{outs[0]:#x}; {end}")

    @staticmethod
    def save(out, where, reg, written, live):
        if written and not live & ~written:
            out.append(f"ST({where}, {reg});")
        elif written:                                   # le altre componenti vive restano quelle di prima
            out.append(f"STM({where}, {reg}, {sum(8 >> k for k in range(4) if written >> k & 1)});")

    def emit(self):
        self.used = set()
        body = []
        for i, k in enumerate(self.order):
            lines = []
            self.emit_node(k, lines)
            body.append((i, k, lines))
        for e in self.entries:
            self.used.add(self.ids[(e, self.zero)])
        out = [f"/* Generato da lanerc/vurec.py: immagine {self.name}, {self.n} istruzioni, {len(self.order)} nodi. */",
               '#include "vu_neon.h"', f"int vk_{self.name}(Vu *v, u32 base, u32 pc) {{" if self.reloc else f"void vu_run_{self.name}(Vu *v, u32 pc) {{", "v128 *const M = v->mem; const u32 MASK = v->mem_mask;"]
        text = "\n".join("\n".join(b[2]) for b in body)
        import re
        for r in sorted({int(x) for x in re.findall(r"\bvf(\d+)\b", text)} - {0}):
            out.append(f"VF vf{r} = VZERO;")
        out.append("const VF vf0 = VF0; VF acc = VZERO;")
        for r in sorted({int(x) for x in re.findall(r"\bvi(\d+)\b", text)}):
            out.append(f"u32 vi{r} = 0;")
        fl = sorted(set(re.findall(r"\b[mc]q[0-9a-f]+\b(?= =)", text)))
        out.append("float q = 0, qn = v->q, p = 0, pn = v->p, i = 0; u32 mac = 0, clip = 0, cn = v->clip, old = 0, jt = 0; int br = 0;" + (" u32 " + ", ".join(f"{x} = 0" for x in fl) + ";" if fl else ""))
        out.append("(void)vf0; (void)p; (void)pn; (void)q; (void)i; (void)mac; (void)clip; (void)old; (void)jt; (void)br; (void)cn; (void)qn; (void)acc;")
        out.append("switch (pc) {")
        for e in self.entries:
            lv = self.live[(e, self.zero)]
            s = [f"case {e:#x}:"]
            for r in range(1, 32):
                if lv >> (4 * r) & 15:
                    s.append(f"vf{r} = LD(v->vf[{r}]);")
            if lv >> 128 & 15:
                s.append("acc = LD(v->acc);")
            for r in range(1, 16):
                if lv >> (self.VI + r) & 1:
                    s.append(f"vi{r} = v->vi[{r}];")
            if lv >> self.I & 1:
                s.append("i = v->i;")
            if lv >> self.Q & 1:
                s.append("q = v->q;")
            if lv >> self.P & 1:
                s.append("p = v->p;")
            if lv >> self.MAC & 1:
                s.append("mac = v->mac;")
            if lv >> self.CLIP & 1:
                s.append("clip = v->clip;")
            s.append(f"goto n{self.ids[(e, self.zero)]};")
            out.append(" ".join(s))
        out.append("default: return -1;\n}" if self.reloc else "default: vu_bail(v, pc); return;\n}")
        for pos, (i, k, lines) in enumerate(body):
            if i in self.used:
                out.append(f"n{i}: /* {k[0]:x} */;")
            nxt = f"goto n{body[pos + 1][0]};" if pos + 1 < len(body) else None
            if lines and lines[-1] == nxt:
                lines = lines[:-1]
            out += lines
        out.append("}")
        return "\n".join(out) + "\n"


def fnv(code):
    import struct
    h = 0x811C9DC5
    for (w,) in struct.iter_unpack("<I", code[:len(code) & ~7]):
        h = (h ^ w) * 0x01000193 & 0xFFFFFFFF
    return h


HAND = {}


def main(images, entries, outdir):
    table = []
    for name, code in images.items():
        p = Program(name, code, [int(x, 16) for x in entries.get(name, [])] + HAND.get(name, []), name in "012")
        p.explore()
        p.analyse()
        with open(os.path.join(outdir, f"vu_{name}.c"), "w") as f:
            f.write(p.emit())
        lv = p.exit_live
        table.append((name, p.n, fnv(code), lv))
        print(f"VU {name}: {p.n} istruzioni, {len({k[0] for k in p.order})} raggiunte, {len(p.order)} nodi, {len(p.entries)} ingressi")
    with open(os.path.join(outdir, "vu_table.c"), "w") as f:
        f.write('#include "vu_neon.h"\n')
        for n, *_ in table:
            f.write(f"void vu_run_{n}(Vu *, u32);\n")
        f.write("const VuImage g_vu_images[] = {\n")
        for n, size, h, lv in table:
            vf = ", ".join(f"{lv >> 32 * k & 0xffffffff:#x}u" for k in range(4))
            f.write(f'{{ "{n}", {size}, {h:#x}u, {int(n in "012")}, vu_run_{n}, {{ {vf} }}, {lv >> 128 & 15}, {lv >> 132 & 0xffff:#x} }},\n')
        f.write("{ 0 } };\nconst VuKernel g_vu_kernels[] = { { 0 } };\nconst VuImage g_vu_kernel_image = { 0 };\n")


if __name__ == "__main__":
    import json
    sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
    from vudis import images
    cfg = json.load(open(sys.argv[2]))
    main(images(sys.argv[1]), cfg.get("vu_entries", {}), sys.argv[3])
