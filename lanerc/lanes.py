"""Il metodo: liveness interprocedurale per corsie.

Ogni GPR a 128 bit della EE è diviso in tre corsie, trattate come risorse distinte:
    L bit 0-31    U bit 32-63    H bit 64-127
Due analisi su tutto il programma:
 1. in avanti, `sx`: dove si sa che U è solo l'estensione di segno di L. Lì chi legge
    U legge L, e la corsia U non esiste;
 2. all'indietro, la liveness: ciò che una funzione legge (`livein`), può scrivere
    (`maydef`) e deve lasciare a chi la chiama (`liveout`).
Il risultato: il codice C calcola e passa in memoria solo le corsie che qualcuno
leggerà davvero. Sulla EE quasi tutto è a 64 bit, su ARMv7 quasi nulla deve esserlo.
"""
from .decode import COND

M64 = (1 << 64) - 1


def L(n):
    return 1 << n if n else 0


def U(n):
    return 1 << (32 + n) if n else 0


def H(n):
    return 1 << (64 + n) if n else 0


def LU(n):
    return L(n) | U(n)


def Q(n):
    return L(n) | U(n) | H(n)


def F(n):
    return 1 << (96 + n)


HI0, LO0, HI1, LO1, SA, ACC, FC = (1 << (128 + k) for k in range(7))
RA = 31
RA_MASK = LU(RA) | H(RA)

ALU32 = {"ADDU", "SUBU", "ADD", "SUB"}
SH32 = {"SLL", "SRL", "SRA"}
SHV32 = {"SLLV", "SRLV", "SRAV"}
SH64 = {"DSLL", "DSRL", "DSRA", "DSLL32", "DSRL32", "DSRA32"}
SHV64 = {"DSLLV", "DSRLV", "DSRAV"}
LOGIC = {"AND", "OR", "XOR", "NOR"}
LOAD32 = {"LB", "LH", "LW", "LBU", "LHU"}
STORE32 = {"SB", "SH", "SW", "SWL", "SWR"}
MULS = {"MULT", "MULTU", "MADD", "MADDU"}
MULS1 = {"MULT1", "MULTU1", "MADD1", "MADDU1"}
F2 = {"ADD_S", "SUB_S", "MUL_S", "DIV_S", "MAX_S", "MIN_S", "RSQRT_S"}
F1 = {"ABS_S", "MOV_S", "NEG_S", "CVT_W_S", "CVT_S_W"}
FACC = {"ADDA_S", "SUBA_S", "MULA_S", "MADDA_S", "MSUBA_S"}
MMI_SHIFT = {"PSLLH", "PSRLH", "PSRAH", "PSLLW", "PSRLW", "PSRAW"}
MMI_UNARY = {"PABSW", "PABSH", "PEXT5", "PPAC5", "PEXEH", "PREVH", "PEXEW", "PROT3W", "PEXCH", "PCPYH", "PEXCW"}
MMI_BIN = {
    "PADDW", "PSUBW", "PCGTW", "PMAXW", "PADDH", "PSUBH", "PCGTH", "PMAXH", "PADDB", "PSUBB", "PCGTB",
    "PADDSW", "PSUBSW", "PEXTLW", "PPACW", "PADDSH", "PSUBSH", "PEXTLH", "PPACH", "PADDSB", "PSUBSB",
    "PEXTLB", "PPACB", "PCEQW", "PMINW", "PADSBH", "PCEQH", "PMINH", "PCEQB", "PADDUW", "PSUBUW",
    "PEXTUW", "PADDUH", "PSUBUH", "PEXTUH", "PADDUB", "PSUBUB", "PEXTUB", "PSLLVW", "PSRLVW", "PSRAVW",
    "PINTH", "PINTEH", "PCPYLD", "PCPYUD", "PAND", "PXOR", "POR", "PNOR",
}
MMI_MUL = {"PMADDW", "PMSUBW", "PMULTW", "PDIVW", "PMADDH", "PHMADH", "PMSUBH", "PHMSBH", "PMULTH",
           "PDIVBW", "PMADDUW", "PMULTUW", "PDIVUW"}
MMI_ACC = {"PMADDW", "PMSUBW", "PMADDH", "PMSUBH", "PMADDUW"}
HILO = HI0 | LO0 | HI1 | LO1


def is_move(i):
    return i.op in ("DADDU", "OR", "DADD") and (i.rt == 0 or i.rs == 0)


def move_src(i):
    return i.rs if i.rt == 0 else i.rt


def defs(i):
    """Risorse scritte (sempre: una MOVZ dichiara rd e lo legge)."""
    o = i.op
    if o in ("ADDIU", "ADDI", "SLTI", "SLTIU", "ANDI", "ORI", "XORI", "LUI", "DADDIU", "DADDI", "LWU", "LD",
             "LDL", "LDR", "LWL", "LWR", "MFC1", "CFC1", "MFC0", "CFC2") or o in LOAD32:
        return LU(i.rt)
    if o in ALU32 or o in SH32 or o in SHV32 or o in SH64 or o in SHV64 or o in LOGIC or o in (
            "DADDU", "DSUBU", "DADD", "DSUB", "SLT", "SLTU", "MOVZ", "MOVN", "MFHI", "MFLO", "MFHI1", "MFLO1", "MFSA"):
        return LU(i.rd)
    if o in MULS:
        return LU(i.rd) | HI0 | LO0
    if o in MULS1:
        return LU(i.rd) | HI1 | LO1
    if o in ("DIV", "DIVU"):
        return HI0 | LO0
    if o in ("DIV1", "DIVU1"):
        return HI1 | LO1
    if o == "MTHI":
        return HI0
    if o == "MTLO":
        return LO0
    if o == "MTHI1":
        return HI1
    if o == "MTLO1":
        return LO1
    if o in ("MTSA", "MTSAB", "MTSAH"):
        return SA
    if o == "LQ" or o == "QMFC2":
        return Q(i.rt)
    if o == "LWC1" :
        return F(i.rt)
    if o == "MTC1":
        return F(i.rd)
    if o in F2 or o in F1 or o in ("SQRT_S", "MADD_S", "MSUB_S"):
        return F(i.sa)
    if o in FACC:
        return ACC
    if o.startswith("C_") and o.endswith("_S"):
        return FC
    if o == "CTC1":
        return FC
    if o in MMI_BIN or o in MMI_UNARY or o in MMI_SHIFT or o == "QFSRV" or o == "PMFHI" or o == "PMFLO" or o.startswith("PMFHL"):
        return Q(i.rd)
    if o == "PLZCW":
        return LU(i.rd)
    if o in MMI_MUL:
        return (0 if o in ("PDIVW", "PDIVUW", "PDIVBW") else Q(i.rd)) | HILO
    if o == "PMTHI":
        return HI0 | HI1
    if o == "PMTLO":
        return LO0 | LO1
    if o == "PMTHL_LW":
        return HILO
    if o == "SYSCALL":
        return LU(2)
    return 0


def rd64(n, sx):
    """Leggere il valore a 64 bit di un registro: con `sx` basta L."""
    return L(n) if sx >> n & 1 else LU(n)


def uses(i, live, sx):
    """Risorse lette, dato cosa serve dopo (`live`) e cosa è esteso di segno (`sx`)."""
    o, rs, rt, rd = i.op, i.rs, i.rt, i.rd
    if o in ("NOP", "SYNC", "PREF", "CACHE", "BREAK", "LUI", "MFC0", "EI", "DI", "TLBR", "TLBWI", "TLBWR",
             "TLBP", "MFSA", "VNOP", "VWAITQ"):
        return SA if o == "MFSA" else 0
    if o in ("ADDIU", "ADDI") or o in LOAD32 or o in ("LWU", "LD", "LQ", "LWC1", "LQC2"):
        return L(rs)
    if o in ALU32:
        return L(rs) | L(rt)
    if o in SH32:
        return L(rt)
    if o in SHV32:
        return L(rs) | L(rt)
    if is_move(i):
        s = move_src(i)
        r = 0
        if live & L(rd):
            r |= L(s)
        if live & U(rd):
            r |= rd64(s, sx) & (U(s) | (L(s) if sx >> s & 1 else 0))
        return r
    if o in LOGIC:
        r = 0
        if live & L(rd):
            r |= L(rs) | L(rt)
        if live & U(rd):
            for s in (rs, rt):
                r |= L(s) if sx >> s & 1 else U(s)
        return r
    if o in ("DADDU", "DSUBU", "DADD", "DSUB"):
        return rd64(rs, sx) | rd64(rt, sx) if live & U(rd) else L(rs) | L(rt)
    if o in ("DADDIU", "DADDI"):
        return rd64(rs, sx) if live & U(rt) else L(rs)
    if o == "ANDI":
        return L(rs)
    if o in ("ORI", "XORI"):
        r = L(rs)
        if live & U(rt):
            r |= rd64(rs, sx)
        return r
    if o in ("SLTI", "SLTIU"):
        return rd64(rs, sx)
    if o in ("SLT", "SLTU"):
        return rd64(rs, sx) | rd64(rt, sx)
    if o in ("MOVZ", "MOVN"):
        return rd64(rt, sx) | LU(rd) & live | (rd64(rs, sx) if live & U(rd) else L(rs))
    if o in SH64:
        if o == "DSLL32":
            return L(rt)
        if o in ("DSRL32", "DSRA32"):
            return L(rt) if sx >> rt & 1 else U(rt)
        if o == "DSLL" and not live & U(rd):
            return L(rt)
        return rd64(rt, sx)
    if o in SHV64:
        return L(rs) | rd64(rt, sx)
    if o in ("SB", "SH", "SW", "SWL", "SWR"):
        return L(rs) | L(rt)
    if o in ("SD", "SDL", "SDR"):
        return L(rs) | rd64(rt, sx)
    if o == "SQ":
        return L(rs) | rd64(rt, sx) | H(rt)
    if o in ("LDL", "LDR", "LWL", "LWR"):
        return L(rs) | LU(rt)
    if o in ("MULT", "MULTU", "MULT1", "MULTU1", "DIV", "DIVU", "DIV1", "DIVU1"):
        return L(rs) | L(rt)
    if o in ("MADD", "MADDU"):
        return L(rs) | L(rt) | HI0 | LO0
    if o in ("MADD1", "MADDU1"):
        return L(rs) | L(rt) | HI1 | LO1
    if o in ("MFHI", "MFLO", "MFHI1", "MFLO1"):
        return {"MFHI": HI0, "MFLO": LO0, "MFHI1": HI1, "MFLO1": LO1}[o]
    if o in ("MTHI", "MTLO", "MTHI1", "MTLO1"):
        return rd64(rs, sx)
    if o in ("MTSA", "MTSAB", "MTSAH"):
        return L(rs)
    if o == "SWC1":
        return L(rs) | F(rt)
    if o == "SQC2":
        return L(rs)
    if o == "MFC1":
        return F(rd)
    if o == "CFC1":
        return FC
    if o in ("MTC1", "CTC1", "CTC2", "MTC0"):
        return L(rt)
    if o == "CFC2":
        return 0
    if o == "QMTC2":
        return rd64(rt, sx) | H(rt)
    if o == "QMFC2":
        return 0
    if o in F2:
        return F(rd) | F(rt)
    if o in F1:
        return F(rd)
    if o == "SQRT_S":
        return F(rt)
    if o in ("MADD_S", "MSUB_S", "MADDA_S", "MSUBA_S"):
        return F(rd) | F(rt) | ACC
    if o in ("ADDA_S", "SUBA_S", "MULA_S"):
        return F(rd) | F(rt)
    if o.startswith("C_") and o.endswith("_S"):
        return F(rd) | F(rt)
    q = lambda n: rd64(n, sx) | H(n)  # noqa: E731
    if o == "PCPYLD":
        return rd64(rs, sx) | rd64(rt, sx)
    if o == "PCPYUD":
        return H(rs) | H(rt)
    if o in MMI_BIN:
        return q(rs) | q(rt)
    if o in MMI_UNARY or o in MMI_SHIFT:
        return q(rt)
    if o == "PLZCW":
        return rd64(rs, sx)
    if o == "QFSRV":
        return q(rs) | q(rt) | SA
    if o in MMI_MUL:
        return q(rs) | q(rt) | (HILO if o in MMI_ACC else 0)
    if o == "PMFHI":
        return HI0 | HI1
    if o == "PMFLO":
        return LO0 | LO1
    if o.startswith("PMFHL"):
        return HILO
    if o in ("PMTHI", "PMTLO"):
        return q(rs)
    if o == "PMTHL_LW":
        return q(rs) | HILO
    if o == "SYSCALL":
        r = L(29)
        for n in (3, 4, 5, 6, 7, 8, 9, 10, 11):
            r |= rd64(n, sx)
        return r
    if o in COND:
        if o.startswith("BC1"):
            return FC
        if o.startswith("BC"):
            return 0
        if o in ("BEQ", "BNE", "BEQL", "BNEL"):
            if sx >> rs & 1 and sx >> rt & 1:
                return L(rs) | L(rt)
            return LU(rs) | LU(rt)
        if o in ("BLTZ", "BGEZ", "BLTZL", "BGEZL", "BLTZAL", "BGEZAL") and not sx >> rs & 1:
            return U(rs)
        return rd64(rs, sx)
    if o in ("JR", "JALR"):
        return L(rs)
    if o.startswith("V") or o == "ERET":
        return 0                    # VU0 macro: stato sempre nel contesto
    raise NotImplementedError(o)


def sx_step(i, sx):
    """Stato `sx` dopo l'istruzione."""
    d = defs(i)
    o = i.op
    regs = (d | d >> 32) & 0xFFFFFFFF
    if not regs:
        return sx
    ok = False
    if o in ("ADDIU", "ADDI", "SLTI", "SLTIU", "ANDI", "LUI", "LWL", "LWR", "MFC1", "CFC1", "MFC0", "CFC2",
             "SLT", "SLTU", "MFHI", "MFLO", "MFHI1", "MFLO1", "MFSA", "PLZCW", "DSRA32", "SYSCALL"):
        ok = o != "PLZCW"
    elif o in LOAD32 or o in ALU32 or o in SH32 or o in SHV32 or o in MULS or o in MULS1:
        ok = True
    elif is_move(i):
        ok = bool(sx >> move_src(i) & 1)
    elif o in LOGIC:
        ok = bool(sx >> i.rs & 1 and sx >> i.rt & 1)
    elif o in ("ORI", "XORI"):
        ok = bool(sx >> i.rs & 1)
    elif o in ("DADDIU", "DADDI"):
        ok = i.rs == 0
    elif o in ("MOVZ", "MOVN"):
        ok = bool(sx >> i.rs & 1 and sx >> i.rd & 1)
    elif o in ("DSRA", "DSRAV"):
        ok = bool(sx >> i.rt & 1)
    return (sx | regs if ok else sx & ~regs) | 1


class FuncInfo:
    def __init__(self, f, blocks):
        self.f, self.blocks = f, blocks
        self.order = list(blocks)
        self.preds = {k: [] for k in blocks}
        for k, b in blocks.items():
            for s in b.succs():
                self.preds[s].append(k)
        self.drop = set()            # salvataggi e ripristini tolti (id del passo)
        self.kept = 0                # registri che la funzione restituisce intatti
        self.maydef = 0
        self.sx_in, self.sx_out = 0xFFFFFFFF, 0xFFFFFFFF
        self.livein = self.liveout = self.loadin = 0
        self.sx_at = {}              # stato all'ingresso di ogni blocco
        self.live_out_at = {}        # liveness all'uscita di ogni blocco


ARGS = 0
for _n in range(4, 12):
    ARGS |= LU(_n)
for _n in range(12, 20):
    ARGS |= F(_n)
ARGS_H = ARGS
for _n in range(4, 12):
    ARGS_H |= H(_n)


def _args(n, floats=0):
    m = L(29)
    for k in range(n):
        m |= LU(4 + k)
    for k in range(floats):
        m |= F(12 + k)
    return m


# Argomenti letti dalle funzioni rifatte a mano: (interi, float)
HLE_ARGS = {"hle_sif_call": (8, 0), "hle_printf": (8, 0)}
HLE_IN = _args(4)
# Convenzione eabi64: cosa può attraversare un confine di funzione. s0-s7, fp e f20-f31
# sono restituiti intatti da chiunque: restano variabili locali di chi li usa e non
# passano mai dal contesto. Le routine a mano che fanno altro vanno in `extra`.
SAVED = Q(30)
for _n in range(16, 24):
    SAVED |= Q(_n)
for _n in range(20, 32):
    SAVED |= F(_n)
ABI_IN = ARGS | LU(28) | LU(29)
ABI_OUT = LU(2) | LU(3) | F(0) | F(1) | LU(28) | LU(29)
HLE_DEF = LU(2) | LU(3) | F(0)


class Lanes:
    def __init__(self, prog, blocks, hle=(), aggressive=True, extra=None):
        self.extra = extra or {}      # funzione -> (ingressi, uscite) fuori convenzione
        self.odd = {}
        self.prog = prog
        self.hle = {a: _args(*HLE_ARGS.get(n, (4, 0))) for a, n in dict(hle).items()}
        self.info = {a: FuncInfo(prog.funcs[a], b) for a, b in blocks.items()}
        self.aggressive = aggressive
        self.taken = [a for a in prog.taken if a in self.info]
        for fi in self.info.values():
            if aggressive:
                self._saved(fi)
            self._sp(fi)

    # -- registri salvati ----------------------------------------------------
    def _saved(self, fi):
        """Prologo/epilogo: `sq s0,x(sp)` ... `lq s0,x(sp)`. Se è l'unico uso dello slot,
        il registro diventa una variabile C e lo slot non si scrive più."""
        entry = fi.blocks[fi.f.start]
        frame = None
        dirty = 0
        slots = {}
        first = entry.steps if not fi.preds[fi.f.start] else []
        for s in first:
            i = s[1]
            if s[0] != "i":
                continue
            if i.op == "ADDIU" and i.rt == 29 and i.rs == 29:
                if frame is not None or i.imm >= 0:
                    return
                frame = -i.imm
                continue
            if frame is not None and i.op in ("SQ", "SD", "SWC1") and i.rs == 29:
                r = (F(i.rt) if i.op == "SWC1" else Q(i.rt))
                saved = (16 <= i.rt <= 23 or i.rt in (30, 31)) if i.op != "SWC1" else i.rt >= 20
                if saved and not dirty & r and r not in slots:
                    slots[r] = (i.op, i.imm, i.pc)
            dirty |= defs(i)
        if frame is None or not slots:
            return
        # tutti gli accessi [sp+x] e tutti i ripristini
        size = {"SQ": 16, "LQ": 16, "SD": 8, "LD": 8, "SWC1": 4, "LWC1": 4, "SW": 4, "LW": 4, "LWU": 4,
                "SQC2": 16, "LQC2": 16}
        load = {"SQ": "LQ", "SD": "LD", "SWC1": "LWC1"}
        other = []
        restores = {r: set() for r in slots}
        for b in fi.blocks.values():
            for s in b.steps:
                i = s[1]
                if s[0] != "i" or i.rs != 29:
                    continue
                if i.op[0] in "LS" and i.op not in ("SLL", "SLT", "SLTU", "SUBU", "SRL", "SRA", "SLLV", "SLTI", "SLTIU", "LUI") \
                        or i.op in ("LQC2", "SQC2"):
                    for r, (op, off, pc) in slots.items():
                        if i.pc == pc:
                            break
                        reg = F(i.rt) if i.op == "LWC1" else Q(i.rt)
                        if i.op == load[op] and i.imm == off and reg == r:
                            restores[r].add(i.pc)
                            break
                    else:
                        other.append((i.imm, i.imm + size.get(i.op, 8)))
        for r, (op, off, pc) in slots.items():
            end = off + size[op]
            if any(a < end and off < z for a, z in other) or not restores[r]:
                continue
            # ogni uscita deve passare da un ripristino, dopo il quale r non cambia
            if self._always_restored(fi, r, restores[r]):
                fi.kept |= r
                fi.drop.add(pc)
                fi.drop |= restores[r]

    def _always_restored(self, fi, r, pcs):
        for b in fi.blocks.values():
            if b.term[0] not in ("ret", "tail", "taili"):
                continue
            stack, seen = [b.key], set()
            while stack:
                k = stack.pop()
                if k in seen:
                    continue
                seen.add(k)
                bb = fi.blocks[k]
                hit = False
                for s in reversed(bb.steps):
                    if s[0] == "i" and s[1].pc in pcs:
                        hit = True
                        break
                    if s[0] == "i" and defs(s[1]) & r and r != Q(RA):
                        return False
                if hit:
                    continue
                if bb.term[0] in ("call", "calli") and k != b.key and r == Q(RA):
                    return False
                if k == fi.f.start:
                    # si arriva all'ingresso senza ripristino: il registro deve essere intatto
                    return False
                stack += fi.preds[k]
        return True

    def _sp(self, fi):
        """sp è intatto se lo spostamento a ogni uscita è zero (o se si usa fp: ABI)."""
        delta = {fi.f.start: 0}
        work = [fi.f.start]
        ok = True
        while work and ok:
            k = work.pop()
            d = delta[k]
            b = fi.blocks[k]
            for s in b.steps:
                i = s[1]
                if s[0] == "i" and defs(i) & L(29):
                    if i.op == "ADDIU" and i.rs == 29 and d is not None:
                        d += i.imm
                    elif is_move(i) and move_src(i) == 30:
                        d = None
                    else:
                        ok = False
            if b.term[0] in ("ret", "tail", "taili") and d not in (0, None):
                ok = False
            for s in b.succs():
                if s not in delta:
                    delta[s] = d
                    work.append(s)
        if ok:
            fi.kept |= Q(29)

    def _wide_args(self, fi):
        """Argomenti a 128 bit: li si riconosce da una MMI che ne legge la corsia H prima
        di ogni scrittura, nel primo blocco (un `sq` nello stack è solo un salvataggio)."""
        seen, wide, t9 = 0, 0, 0
        for s in fi.blocks[fi.f.start].steps:
            i = s[1]
            if s[0] != "i":
                continue
            if i.op in MMI_BIN or i.op in MMI_UNARY or i.op in MMI_SHIFT or i.op in ("QFSRV", "QMTC2"):
                wide |= uses(i, -1, 0) & ~seen
            elif uses(i, -1, 0) & ~seen & L(25):
                t9 = LU(25)          # __ptmf_scall di CodeWarrior: t9 punta al puntatore a membro
            seen |= defs(i)
        wide = wide & ARGS_H & ~ARGS | t9
        if wide:
            x = self.extra.get(fi.f.start, (0, 0))
            self.extra[fi.f.start] = (x[0] | wide, x[1])

    # -- riassunti -----------------------------------------------------------
    def callee(self, t):
        """Riassunto (livein, maydef, sx_out) di una funzione chiamata per nome."""
        if t in self.hle or t not in self.info:
            return self.hle.get(t, HLE_IN), HLE_DEF, 0xFFFFFFFF
        c = self.info[t]
        return c.livein, c.maydef & ~Q(29), c.sx_out      # sp torna sempre com'era: il contesto tiene quello del chiamato

    def run(self):
        info = self.info
        own = {}
        for a, fi in info.items():
            d = 0
            for b in fi.blocks.values():
                for s in b.steps:
                    if s[0] == "i" and s[1].pc not in fi.drop:
                        d |= defs(s[1])
            own[a] = d
            fi.kept |= SAVED                 # la convenzione vale sempre; `aggressive` toglie anche gli slot nello stack
            fi.maydef = d & ~fi.kept
            self._wide_args(fi)
        calls = {a: [b.term for b in fi.blocks.values() if b.term[0] in ("call", "calli", "tail", "taili")]
                 for a, fi in info.items()}
        change = True
        self.ind_def = HLE_DEF
        while change:
            change = False
            for a, fi in info.items():
                d = fi.maydef
                for t in calls[a]:
                    d |= self.callee(t[1])[1] if t[0] in ("call", "tail") else self.ind_def
                d = (own[a] | d) & ~fi.kept
                if d != fi.maydef:
                    fi.maydef, change = d, True
            u = HLE_DEF
            for a in self.taken:
                u |= info[a].maydef & ~Q(29)
            if u != self.ind_def:
                self.ind_def, change = u, True
        for fi in info.values():
            self._defined(fi)
        self._forward()
        self._backward()
        return self

    def _defined(self, fi):
        """Argomenti che possono contenere un valore alla fine di ogni blocco. Una chiamata
        li distrugge tutti: finché non vengono riscritti, passarli non ha senso.
        `own_at`: quelli che può aver scritto la funzione stessa. Gli altri sono ancora nel contesto dove li ha messi il chiamante:
        passarli avanti non costa né una lettura né una scrittura."""
        fi.def_at = self._reach(fi, ARGS, 0)
        fi.own_at = self._reach(fi, 0, LU(29))               # dopo una chiamata nel contesto c'è lo sp del chiamato: il proprio va riscritto
        fi.gp_kept = not any(s[0] == "i" and defs(s[1]) & LU(28) for b in fi.blocks.values() for s in b.steps)

    def _reach(self, fi, first, after):
        st = {fi.f.start: first}
        todo = [fi.f.start]
        at = {}
        while todo:
            k = todo.pop()
            b = fi.blocks[k]
            d = st[k]
            for s in b.steps:
                if s[0] == "i":
                    d |= defs(s[1])
            at[k] = d
            if b.term[0] in ("call", "calli"):
                d = d & ~ARGS_H | after
            for x in b.succs():
                n = st.get(x, 0) | d
                if x not in st or n != st[x]:
                    st[x] = n
                    todo.append(x)
        return at

    def passed(self, fi, k, li):
        """Le corsie di `li` da scrivere prima della chiamata che chiude il blocco `k`."""
        own = fi.own_at.get(k, ARGS_H | LU(29))
        return li & ~(ARGS_H & ~(fi.def_at.get(k, ARGS_H) & own) | LU(29) & ~own | (LU(28) if fi.gp_kept else 0))

    def through(self, fi, k, li):
        """Quelle che la chiamata trova già nel contesto, com'erano all'ingresso."""
        own = fi.own_at.get(k, ARGS_H | LU(29))
        return li & (ARGS_H & fi.def_at.get(k, 0) & ~own | LU(29) & ~own | (LU(28) if fi.gp_kept else 0))

    def _apply_call(self, sx, maydef, out):
        regs = (maydef | maydef >> 32) & 0xFFFFFFFF
        return sx & ~regs | out & regs | 1

    def _forward(self):
        info = self.info
        self.ind_in = self.ind_out = 0xFFFFFFFF
        for a in self.prog.roots:
            if a in info:
                info[a].sx_in = 0xFFFFFFFF
        work = set(info)
        callers = {}
        for a, fi in info.items():
            for b in fi.blocks.values():
                if b.term[0] in ("call", "tail") and b.term[1] in info:
                    callers.setdefault(b.term[1], set()).add(a)
        icallers = {a for a, fi in info.items() if any(b.term[0] in ("calli", "taili") for b in fi.blocks.values())}
        taken = set(self.taken)
        while work:
            a = work.pop()
            fi = info[a]
            st = {fi.f.start: fi.sx_in}
            out = 0xFFFFFFFF
            todo = [fi.f.start]
            while todo:
                k = todo.pop()
                sx = st[k]
                b = fi.blocks[k]
                for s in b.steps:
                    if s[0] == "i":
                        sx = sx_step(s[1], sx) if s[1].pc not in fi.drop else sx
                t = b.term
                if t[0] in ("call", "tail"):
                    if t[1] in info and t[1] not in self.hle:
                        c = info[t[1]]
                        n = c.sx_in & sx
                        if n != c.sx_in:
                            c.sx_in = n
                            work.add(t[1])
                    _, md, so = self.callee(t[1])
                    sx = self._apply_call(sx, md, so)
                elif t[0] in ("calli", "taili"):
                    n = self.ind_in & sx
                    if n != self.ind_in:
                        self.ind_in = n
                        for x in taken:
                            m = info[x].sx_in & n
                            if m != info[x].sx_in:
                                info[x].sx_in = m
                                work.add(x)
                    sx = self._apply_call(sx, self.ind_def, self.ind_out)
                if t[0] in ("ret", "tail", "taili"):
                    out &= sx
                for s in b.succs():
                    n = st.get(s)
                    m = sx if n is None else n & sx
                    if m != n:
                        st[s] = m
                        todo.append(s)
            fi.sx_at = st
            if out != fi.sx_out:
                fi.sx_out &= out
                work |= callers.get(a, set())
                if a in taken and self.ind_out & out != self.ind_out:
                    self.ind_out &= out
                    work |= icallers

    def back_block(self, fi, b, live, visit=None):
        """Liveness all'indietro lungo un blocco; `visit(passo, live_dopo, sx_prima)`."""
        t = b.term
        sxs = []
        sx = fi.sx_at.get(b.key, 0)
        for s in b.steps:
            sxs.append(sx)
            if s[0] == "i" and s[1].pc not in fi.drop:
                sx = sx_step(s[1], sx)
        out = self.outmask(fi)
        gp = LU(28) if fi.gp_kept else 0                     # la copia locale di gp attraversa le chiamate
        if t[0] == "ret":
            live = out
        elif t[0] == "stop":
            live = 0
        elif t[0] in ("call", "tail"):
            li, md, _ = self.callee(t[1])
            live = (out if t[0] == "tail" else live) & ~(md & ~gp) | self.passed(fi, b.key, li)
        elif t[0] in ("calli", "taili"):
            live = (out if t[0] == "taili" else live) & ~(self.ind_def & ~gp) | self.passed(fi, b.key, self.ind_live)
        for n in range(len(b.steps) - 1, -1, -1):
            s = b.steps[n]
            i = s[1]
            if s[0] == "i":
                if i.pc in fi.drop:
                    continue
                if visit:
                    visit(n, live, sxs[n])
                d = defs(i)
                if d and not d & live and not effect(i):
                    continue
                if d and i.op[:3] in ("LDL", "LDR", "LWL", "LWR") and pair(b.steps, n - 1):
                    live = live & ~d | L(i.rs)       # la coppia riscrive tutto il registro
                    continue
                live = live & ~d | uses(i, live, sxs[n])
            else:
                if visit:
                    visit(n, live, sxs[n])
                live |= uses(i, live, sxs[n])
        return live & ~RA_MASK

    def outmask(self, fi):
        x = self.extra.get(fi.f.start)
        return fi.liveout & fi.maydef & (ABI_OUT | (x[1] if x else 0)) & ~(LU(28) if fi.gp_kept else 0)      # gp mai toccato: nel contesto è già giusto

    def _backward(self):
        info = self.info
        self.ind_live = HLE_IN
        self.ind_after = LU(2) | F(0)
        for a in self.taken:
            info[a].liveout |= self.ind_after
        callers = {}
        for a, fi in info.items():
            for b in fi.blocks.values():
                if b.term[0] in ("call", "tail") and b.term[1] in info:
                    callers.setdefault(b.term[1], set()).add(a)
        icallers = {a for a, fi in info.items() if any(b.term[0] in ("calli", "taili") for b in fi.blocks.values())}
        taken = set(self.taken)
        work = set(info)
        while work:
            a = work.pop()
            fi = info[a]
            inn = {}
            todo = list(fi.order)
            pend = set(todo)
            while todo:
                k = todo.pop()
                pend.discard(k)
                b = fi.blocks[k]
                live = 0
                for s in b.succs():
                    live |= inn.get(s, 0)
                fi.live_out_at[k] = live
                n = self.back_block(fi, b, live)
                if n != inn.get(k):
                    inn[k] = n
                    for p in fi.preds[k]:
                        if p not in pend:
                            pend.add(p)
                            todo.append(p)
            for k, b in fi.blocks.items():
                t = b.term
                after = fi.liveout if t[0] in ("tail", "taili") else fi.live_out_at[k]
                if t[0] in ("call", "tail") and t[1] in info:
                    c = info[t[1]]
                    if after & ~c.liveout & c.maydef:
                        c.liveout |= after
                        work.add(t[1])
                    else:
                        c.liveout |= after
                elif t[0] in ("calli", "taili"):
                    if after & ~self.ind_after:
                        self.ind_after |= after
                        for x in taken:
                            if self.ind_after & ~info[x].liveout & info[x].maydef:
                                work.add(x)
                            info[x].liveout |= self.ind_after
            li = inn[fi.f.start] & ~(fi.kept & ~Q(29))
            for k, b in fi.blocks.items():
                t = b.term
                if t[0] in ("call", "tail"):
                    li |= self.through(fi, k, self.callee(t[1])[0])
                elif t[0] in ("calli", "taili"):
                    li |= self.through(fi, k, self.ind_live)
            x = self.extra.get(a)
            ok = ABI_IN | (x[0] if x else 0)
            if li & ~ok:
                self.odd[a] = li & ~ok
            li &= ok
            fi.loadin = inn[fi.f.start] & li                 # da leggere all'ingresso; il resto di livein resta nel contesto
            if li & ~fi.livein:
                fi.livein |= li
                work |= callers.get(a, set())
                if a in taken and fi.livein & ~self.ind_live:
                    self.ind_live |= fi.livein
                    work |= icallers


def pair(steps, n):
    """I passi n e n+1 sono una coppia LDL k+7 / LDR k (o LWL, SDL, SWL)? -> (alto, basso)"""
    if n < 0 or n + 1 >= len(steps):
        return None
    (ki, i), (kj, j) = steps[n][:2], steps[n + 1][:2]
    if ki != "i" or kj != "i" or i.op not in ("LDL", "LDR", "LWL", "LWR", "SDL", "SDR", "SWL", "SWR") \
            or {i.op[2], j.op[2:3]} != {"L", "R"} or i.op[:2] != j.op[:2] or i.rt != j.rt or i.rs != j.rs:
        return None
    hi, lo = (i, j) if i.op[2] == "L" else (j, i)
    if hi.imm - lo.imm != (7 if i.op[1] == "D" else 3) or (i.op[0] == "L" and i.rt == i.rs):
        return None
    return hi, lo


def effect(i):
    """Istruzioni da tenere anche se nessuno legge il risultato."""
    o = i.op
    if o[0] == "S" and o in ("SB", "SH", "SW", "SD", "SQ", "SWL", "SWR", "SDL", "SDR", "SWC1", "SQC2", "SYSCALL", "SYNC"):
        return True
    if o[0] == "V" or o in ("LQC2", "QMTC2", "CTC2", "MTC0", "BREAK", "EI", "DI", "CACHE", "TLBWI", "TLBWR", "ERET"):
        return True
    return o in LOAD32 or o in ("LWU", "LD", "LQ")     # le letture possono toccare l'hardware
