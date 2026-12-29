"""Generazione del C dalle corsie vive. Ogni funzione EE diventa `void f_XXXXXXXX(Ctx *c)`."""
import re

from .fields import fields
from . import vlive
from .lanes import (ABI_OUT, ACC, F, FC, H, HI0, HI1, HLE_DEF, L, LU, LO0, LO1, LOAD32, MMI_BIN, MMI_MUL, MMI_SHIFT,
                    MMI_UNARY, Q, SA, U, defs, effect, is_move, move_src, pair, sx_step, uses)

RAM_MIN = 3        # da quanti accessi conviene tenere la base della RAM in un registro
HL = {HI0: "hi0", LO0: "lo0", HI1: "hi1", LO1: "lo1"}
LOADS = {"LB": ("(u32)(s32)(s8)R8", 1), "LBU": ("R8", 0), "LH": ("(u32)(s32)(s16)R16", 1), "LHU": ("R16", 0),
         "LW": ("R32", 1)}
VDEST = {8: 0, 4: 1, 2: 2, 1: 3}


def hexs(v):
    return f"0x{v & 0xFFFFFFFF:x}u"


def own_float(fi):
    """La funzione scrive davvero f0 (o finisce in un'altra che lo fa)?"""
    return any(s[0] == "i" and defs(s[1]) & F(0) for b in fi.blocks.values() for s in b.steps) \
        or any(b.term[0] in ("tail", "taili") for b in fi.blocks.values())


class Emitter:
    def __init__(self, prog, lanes, safepoints=True):
        self.p, self.a, self.safe = prog, lanes, safepoints
        self.vlive, self.vedge = vlive.solve(lanes.info)
        self.shift = {}
        self.stats = {"steps": 0, "dead": 0, "w32": 0, "w64": 0, "saved": 0, "idle": 0}

    # -- letture ---------------------------------------------------------------
    @staticmethod
    def lo(n):
        return f"r{n}" if n else "0u"

    @staticmethod
    def up(n, sx):
        if n == 0:
            return "0u"
        return f"SGN(r{n})" if sx >> n & 1 else f"x{n}"

    @staticmethod
    def v64(n, sx):
        if n == 0:
            return "0ull"
        return f"SX(r{n})" if sx >> n & 1 else f"MK(r{n},x{n})"

    def q(self, n, sx):
        return f"QMK({self.v64(n, sx)},h{n})" if n else "QZ"

    def addr(self, i):
        b = self.lo(i.rs)
        return f"{b}+{hexs(i.imm)}" if i.imm else b

    # -- scritture -------------------------------------------------------------
    def set32(self, n, e, live, sign=True):
        """Risultato a 32 bit esteso di segno (o con zeri)."""
        if not n:
            return ""
        if not live & U(n):
            self.stats["w32"] += 1
            return f"r{n}={e};"
        self.stats["w64"] += 1
        return f"r{n}={e};x{n}={f'SGN(r{n})' if sign else '0u'};"

    def set64(self, n, e, live):
        if not n:
            return ""
        if not live & U(n):
            self.stats["w32"] += 1
            return f"r{n}=(u32)({e});"
        self.stats["w64"] += 1
        return f"{{u64 t={e};r{n}=(u32)t;x{n}=(u32)(t>>32);}}"

    def setq(self, n, e, live):
        if not n:
            return ""
        s = f"{{v128 t={e};"
        if live & L(n):
            s += f"r{n}=t.w[0];"
        if live & U(n):
            s += f"x{n}=t.w[1];"
        if live & H(n):
            s += f"h{n}=t.d[1];"
        return s + "}"

    def split(self, n, live):
        """Le corsie intere di un registro tenuto in NEON, solo se qualcuno le legge."""
        return self.setq(n, f"VTOQ(Q{n})", live) if n in self.lanes_too else ""

    def _keep_quad(self, b, plan, n, i):
        """Il risultato a 128 bit del passo n resta in un registro NEON? -> (sì, servono anche le corsie intere).
        Copie e passaggi alla VU0 lo usano intero: spezzarlo in quattro registri ARM costa due attese."""
        reg = i.rd if i.op == "POR" else i.rt
        if not reg or i.op not in ("LQ", "QMFC2", "POR") or (i.op == "POR" and not self._quad_move(i)):
            return False, False
        rem, whole, valid = L(reg) | U(reg) | H(reg), False, True
        for m in range(n + 1, len(b.steps)):
            if m not in plan:
                continue
            kind, j = b.steps[m][:2]
            live, sx = plan[m]
            u = uses(j, live, sx) & rem
            if u:
                quad = kind == "i" and valid and (
                    j.op in ("SQ", "QMTC2") and j.rt == reg and (j.op != "SQ" or j.rs != reg)
                    or j.op == "POR" and (j.rs == 0) != (j.rt == 0) and (j.rs or j.rt) == reg)
                if not quad:
                    return whole or self._later(b, plan, m, reg, valid), True
                whole = True
            if kind == "i" and defs(j) & rem:
                rem &= ~defs(j)
                valid = False
                if not rem:
                    return whole, False
        return whole, bool(rem & plan[max(plan)][0])

    @staticmethod
    def _later(b, plan, m, reg, valid):
        """Da m in poi qualcuno lo usa ancora intero, prima che cambi?"""
        for j in (b.steps[x][1] for x in range(m, len(b.steps)) if valid and x in plan and b.steps[x][0] == "i"):
            if j.op in ("SQ", "QMTC2") and j.rt == reg:
                return True
            if defs(j) & (L(reg) | U(reg) | H(reg)):
                break
        return False

    def _quad_move(self, i):
        return i.rd != 0 and i.rd != (i.rs or i.rt) and (i.rs == 0) != (i.rt == 0) and (i.rs or i.rt) in self.quad

    # -- contesto --------------------------------------------------------------
    def lanes_io(self, mask, store):
        out = []
        for n in range(1, 32):
            for bit, var, field in ((L(n), f"r{n}", f"r[{n}].w[0]"), (U(n), f"x{n}", f"r[{n}].w[1]"),
                                    (H(n), f"h{n}", f"r[{n}].d[1]")):
                if mask & bit:
                    out.append(f"c->{field}={var};" if store else f"{var}=c->{field};")
        for n in range(32):
            if mask & F(n):
                out.append(f"c->f[{n}]=f{n};" if store else f"f{n}=c->f[{n}];")
        for bit, var in list(HL.items()) + [(SA, "sa"), (ACC, "acc"), (FC, "fc")]:
            if mask & bit:
                out.append(f"c->{var}={var};" if store else f"{var}=c->{var};")
        return "".join(out)

    # -- istruzioni ------------------------------------------------------------
    def insn(self, i, live, sx):
        o, rs, rt, rd, sa = i.op, i.rs, i.rt, i.rd, i.sa
        lo, up, v64 = self.lo, self.up, self.v64
        A = self.addr(i)
        if i.pc in self.shift:                                  # posizione che cambia coi testi inglesi
            if o not in ("ADDIU", "ADDU"):
                raise SystemExit(f"shift su {o} a {i.pc:x}")
            e = f"{lo(rs)}+{lo(rt)}" if o == "ADDU" else A if rs else hexs(i.imm)
            return self.set32(rd if o == "ADDU" else rt, f"{e}+LANG_DX({self.shift[i.pc]})", live)
        if o in ("SYNC", "PREF", "CACHE", "VNOP", "VWAITQ", "TLBWI", "TLBWR", "TLBP", "TLBR"):
            return ""
        if o in ("ADDIU", "ADDI"):
            return self.set32(rt, A if rs else hexs(i.imm), live)
        if o == "LUI":
            return self.set32(rt, hexs((i.w & 0xFFFF) << 16), live)
        if o in ("ADDU", "ADD"):
            return self.set32(rd, f"{lo(rs)}+{lo(rt)}", live)
        if o in ("SUBU", "SUB"):
            return self.set32(rd, f"{lo(rs)}-{lo(rt)}", live)
        if o == "SLL":
            return self.set32(rd, f"{lo(rt)}<<{sa}", live)
        if o == "SRL":
            return self.set32(rd, f"{lo(rt)}>>{sa}", live)
        if o == "SRA":
            return self.set32(rd, f"(u32)((s32){lo(rt)}>>{sa})", live)
        if o == "SLLV":
            return self.set32(rd, f"{lo(rt)}<<({lo(rs)}&31)", live)
        if o == "SRLV":
            return self.set32(rd, f"{lo(rt)}>>({lo(rs)}&31)", live)
        if o == "SRAV":
            return self.set32(rd, f"(u32)((s32){lo(rt)}>>({lo(rs)}&31))", live)
        if o in LOADS:
            fn, sign = LOADS[o]
            if not rt:
                return f"(void){fn}({A});"
            return self.set32(rt, f"{fn}({A})", live, True)
        if o == "LWU":
            return self.set32(rt, f"R32({A})", live, False)
        if o == "LD":
            if not rt:
                return f"(void)R64({A});"
            if not live & U(rt):
                return f"r{rt}=(u32)R64({A});"
            return self.set64(rt, f"R64({A})", live)
        if o == "LQ" and rt in self.quad:
            return f"Q{rt}=RQ({A});" + self.split(rt, live)
        if o == "LQ":
            return self.setq(rt, f"R128({A})", live) if rt else f"(void)R128({A});"
        if o == "SB":
            return f"W8({A},{lo(rt)});"
        if o == "SH":
            return f"W16({A},{lo(rt)});"
        if o == "SW":
            return f"W32({A},{lo(rt)});"
        if o == "SD":
            return f"W64({A},{v64(rt, sx)});"
        if o == "SQ" and rt in self.quad:
            return f"WQ({A},Q{rt});"
        if o == "SQ":
            return f"W128({A},{self.q(rt, sx)});"
        if o in ("LWL", "LWR"):
            return self.set32(rt, f"{o.lower()}({A},{lo(rt)})", live)
        if o in ("LDL", "LDR"):
            return self.set64(rt, f"{o.lower()}({A},MK(r{rt},x{rt}))", live)
        if o in ("SWL", "SWR"):
            return f"{o.lower()}({A},{lo(rt)});"
        if o in ("SDL", "SDR"):
            return f"{o.lower()}({A},{v64(rt, sx)});"
        if is_move(i):
            s = move_src(i)
            if not rd:
                return ""
            r = ""
            if live & U(rd):
                r += f"x{rd}={up(s, sx)};"
            if live & L(rd):
                r += f"r{rd}={lo(s)};"
            return r
        if o in ("AND", "OR", "XOR", "NOR"):
            op = {"AND": "&", "OR": "|", "XOR": "^", "NOR": "|"}[o]
            n = "~" if o == "NOR" else ""
            if not rd:
                return ""
            if live & U(rd):
                return f"{{u32 t={n}({up(rs, sx)}{op}{up(rt, sx)});r{rd}={n}({lo(rs)}{op}{lo(rt)});x{rd}=t;}}"
            return f"r{rd}={n}({lo(rs)}{op}{lo(rt)});"
        if o == "ANDI":
            return self.set32(rt, f"{lo(rs)}&{hexs(i.w & 0xFFFF)}", live, False)
        if o in ("ORI", "XORI"):
            op = "|" if o == "ORI" else "^"
            u = f"x{rt}={up(rs, sx)};" if rt and live & U(rt) else ""
            return u + (f"r{rt}={lo(rs)}{op}{hexs(i.w & 0xFFFF)};" if rt else "")
        if o in ("DADDU", "DADD", "DSUBU", "DSUB"):
            op = "+" if o[1] == "A" else "-"
            if not live & U(rd):
                return self.set32(rd, f"{lo(rs)}{op}{lo(rt)}", live)
            return self.set64(rd, f"{v64(rs, sx)}{op}{v64(rt, sx)}", live)
        if o in ("DADDIU", "DADDI"):
            if rs == 0:
                return self.set32(rt, hexs(i.imm), live)
            if not live & U(rt):
                return self.set32(rt, A, live)
            return self.set64(rt, f"{v64(rs, sx)}+(u64)(s64){i.imm}", live)
        if o in ("SLT", "SLTU"):
            t = "s" if o == "SLT" else "u"
            if sx >> rs & 1 and sx >> rt & 1:
                e = f"({t}32){lo(rs)}<({t}32){lo(rt)}"
            else:
                e = f"({t}64){v64(rs, sx)}<({t}64){v64(rt, sx)}"
            return self.set32(rd, f"({e})", live, False)
        if o in ("SLTI", "SLTIU"):
            if sx >> rs & 1:
                e = f"(s32){lo(rs)}<{i.imm}" if o == "SLTI" else f"{lo(rs)}<{hexs(i.imm)}"
            else:
                e = f"(s64){v64(rs, sx)}<{i.imm}ll" if o == "SLTI" else f"{v64(rs, sx)}<(u64)(s64){i.imm}"
            return self.set32(rt, f"({e})", live, False)
        if o in ("MOVZ", "MOVN"):
            if not rd:
                return ""
            z = lo(rt) if sx >> rt & 1 else f"(r{rt}|x{rt})"
            u = f"x{rd}={up(rs, sx)};" if live & U(rd) else ""
            return f"if({z}{'==' if o == 'MOVZ' else '!='}0){{{u}r{rd}={lo(rs)};}}"
        if o == "DSLL32":
            if not rd:
                return ""
            return (f"x{rd}={lo(rt)}<<{sa};" if live & U(rd) else "") + f"r{rd}=0u;"
        if o in ("DSRL32", "DSRA32"):
            e = f"{up(rt, sx)}>>{sa}" if o == "DSRL32" else f"(u32)((s32){up(rt, sx)}>>{sa})"
            return self.set32(rd, e, live, o == "DSRA32")
        if o in ("DSLL", "DSLLV"):
            n = str(sa) if o == "DSLL" else f"({lo(rs)}&63)"
            if o == "DSLL" and not live & U(rd):
                return self.set32(rd, f"{lo(rt)}<<{n}", live)
            return self.set64(rd, f"{v64(rt, sx)}<<{n}", live)
        if o in ("DSRL", "DSRLV"):
            n = str(sa) if o == "DSRL" else f"({lo(rs)}&63)"
            return self.set64(rd, f"{v64(rt, sx)}>>{n}", live)
        if o in ("DSRA", "DSRAV"):
            n = str(sa) if o == "DSRA" else f"({lo(rs)}&63)"
            return self.set64(rd, f"(u64)((s64){v64(rt, sx)}>>{n})", live)
        # moltiplicazioni e divisioni
        if o.rstrip("1") in ("MULT", "MULTU", "MADD", "MADDU"):
            b, k = o.rstrip("1"), "1" if o.endswith("1") else "0"
            H_, L_ = (HI1, LO1) if k == "1" else (HI0, LO0)
            signed = not b.endswith("U")
            if b.startswith("MULT") and not live & (H_ | L_):
                return self.set32(rd, f"{lo(rs)}*{lo(rt)}", live)
            t = "s" if signed else "u"
            e = f"(u64)(({t}64)({t}32){lo(rs)}*({t}32){lo(rt)})"
            if b.startswith("MADD"):
                e = f"{e}+MK((u32)lo{k},(u32)hi{k})"
            return (f"{{u64 t={e};lo{k}=SX((u32)t);hi{k}=SX((u32)(t>>32));"
                    + (self.set32(rd, "(u32)t", live) if rd and live & (L(rd) | U(rd)) else "") + "}")
        if o.rstrip("1") in ("DIV", "DIVU"):
            k = "1" if o.endswith("1") else "0"
            return f"{'divu' if 'U' in o else 'divs'}({lo(rs)},{lo(rt)},&lo{k},&hi{k});"
        if o in ("MFHI", "MFLO", "MFHI1", "MFLO1"):
            v = o[2:4].lower() + ("1" if o.endswith("1") else "0")
            return self.set64(rd, v, live)
        if o in ("MTHI", "MTLO", "MTHI1", "MTLO1"):
            return f"{o[2:4].lower()}{'1' if o.endswith('1') else '0'}={v64(rs, sx)};"
        if o == "MFSA":
            return self.set32(rd, "sa", live)
        if o == "MTSA":
            return f"sa={lo(rs)}&15;"
        if o == "MTSAB":
            return f"sa=({lo(rs)}^{i.imm & 15})&15;"
        if o == "MTSAH":
            return f"sa=(({lo(rs)}^{i.imm & 7})&7)*2;"
        # FPU
        if o == "LWC1":
            return f"f{rt}=RF({A});"
        if o == "SWC1":
            return f"WF({A},f{rt});"
        if o == "MFC1":
            return self.set32(rt, f"F2I(f{rd})", live)
        if o == "MTC1":
            return f"f{rd}=I2F({lo(rt)});"
        if o == "CFC1":
            return self.set32(rt, "(fc?0x00800000u:0u)|0x01000001u" if rd == 31 else "0x2e30u", live)
        if o == "CTC1":
            return f"fc=({lo(rt)}>>23)&1;"
        fs, ft, fd = rd, rt, sa
        if o in ("ADD_S", "SUB_S", "MUL_S"):
            return f"f{fd}=f{fs}{ {'A': '+', 'S': '-', 'M': '*'}[o[0]] }f{ft};"
        if o in ("DIV_S", "MAX_S", "MIN_S", "RSQRT_S"):
            return f"f{fd}=ps2_{o[:-2].lower()}(f{fs},f{ft});"
        if o == "SQRT_S":
            return f"f{fd}=ps2_sqrt(f{ft});"
        if o == "ABS_S":
            return f"f{fd}=I2F(F2I(f{fs})&0x7fffffffu);"
        if o == "NEG_S":
            return f"f{fd}=I2F(F2I(f{fs})^0x80000000u);"
        if o == "MOV_S":
            return f"f{fd}=f{fs};" if fd != fs else ""
        if o == "CVT_W_S":
            return f"f{fd}=I2F((u32)ps2_ftoi(f{fs}));"
        if o == "CVT_S_W":
            return f"f{fd}=(float)(s32)F2I(f{fs});"
        if o in ("ADDA_S", "SUBA_S", "MULA_S"):
            return f"acc=f{fs}{ {'A': '+', 'S': '-', 'M': '*'}[o[0]] }f{ft};"
        if o in ("MADD_S", "MSUB_S", "MADDA_S", "MSUBA_S"):
            d = "acc" if o.endswith("A_S") else f"f{fd}"
            return f"{{float t=f{fs}*f{ft};{d}=acc{'+' if o[1] == 'A' else '-'}t;}}"
        if o == "C_F_S":
            return "fc=0;"
        if o in ("C_EQ_S", "C_LT_S", "C_LE_S"):
            return f"fc=(f{fs}{ {'E': '==', 'T': '<'}[o[3]] if o[2] != 'E' and o[2:4] == 'LT' else ('==' if o[2:4] == 'EQ' else '<=') }f{ft});"
        # MMI
        if o == "PLZCW":
            return self.set64(rd, f"plzcw({v64(rs, sx)})", live)
        if o in MMI_BIN:
            return self.setq(rd, f"{o.lower()}({self.q(rs, sx)},{self.q(rt, sx)})", live)
        if o in MMI_UNARY:
            return self.setq(rd, f"{o.lower()}({self.q(rt, sx)})", live)
        if o in MMI_SHIFT:
            return self.setq(rd, f"{o.lower()}({self.q(rt, sx)},{sa})", live)
        if o == "QFSRV":
            return self.setq(rd, f"qfsrv({self.q(rs, sx)},{self.q(rt, sx)},sa)", live)
        if o == "PMFHI":
            return self.setq(rd, "QMK(hi0,hi1)", live)
        if o == "PMFLO":
            return self.setq(rd, "QMK(lo0,lo1)", live)
        if o.startswith("PMFHL"):
            return self.setq(rd, f"{o.lower()}(QMK(lo0,lo1),QMK(hi0,hi1))", live)
        if o in ("PMTHI", "PMTLO"):
            v = o[3:].lower()
            return f"{{v128 t={self.q(rs, sx)};{v}0=t.d[0];{v}1=t.d[1];}}"
        if o in MMI_MUL:
            return (f"{{v128 lo=QMK(lo0,lo1),hi=QMK(hi0,hi1),d={o.lower()}({self.q(rs, sx)},{self.q(rt, sx)},&lo,&hi);"
                    f"lo0=lo.d[0];lo1=lo.d[1];hi0=hi.d[0];hi1=hi.d[1];(void)d;{self.setq(rd, 'd', live) if rd else ''}}}")
        # sistema
        if o == "MFC0":
            return self.set32(rt, f"cop0_read(c,{rd})", live)
        if o == "MTC0":
            return f"cop0_write(c,{rd},{lo(rt)});"
        if o in ("EI", "DI"):
            return f"cop0_ie(c,{int(o == 'EI')});"
        if o == "BREAK":
            return f"guest_break(c,{hexs(i.pc)});"
        # COP2: trasferimenti
        if o == "LQC2":
            return self.vw(rt, f"RQ({A})") if rt else f"(void)R128({A});"
        if o == "SQC2":
            n, pre = self.vr(rt)
            return f"{pre}WQ({A},{n});"
        if o == "QMFC2":
            n, pre = self.vr(rd)
            if rt in self.quad:
                return pre + f"Q{rt}={n};" + self.split(rt, live)
            return pre + self.setq(rt, f"VTOQ({n})", live)
        if o == "QMTC2":
            return self.vw(rd, f"Q{rt}" if rt in self.quad else f"QTOV({self.q(rt, sx)})") if rd else ""
        if o == "CFC2":
            return self.set32(rt, f"vu0_cfc(c,{rd})", live)
        if o == "CTC2":
            return f"vu0_ctc(c,{rd},{lo(rt)});"
        if o[0] == "V":
            return self.vu0(i)
        raise NotImplementedError(o)

    # I registri vf stanno in variabili NEON per la durata di un blocco: si leggono alla prima lettura e si riscrivono
    # nel contesto alla fine, o prima di un'istruzione che li tocca da sé (vflush).
    def vr(self, n):
        v = f"V{n}"
        if n in self.vknown:
            return v, ""
        self.vknown.add(n)
        return v, f"{v}={'c->vacc' if n == 'A' else f'c->vf[{n}]'}.q;"

    def vw(self, n, e):
        self.vknown.add(n)
        self.vdirty.add(n)
        return f"V{n}={e};"

    def vflush(self, forget=True):
        t = "".join(f"{'c->vacc' if n == 'A' else f'c->vf[{n}]'}.q=V{n};" for n in sorted(self.vdirty, key=str))
        self.vdirty.clear()
        if forget:
            self.vknown.clear()
        return t

    def vfast(self, i):
        """Le operazioni frequenti in NEON; None: resta la versione generica di guest.h."""
        o, m = i.op, i.rs & 15
        ft, fs, fd = i.rt, i.rd, i.sa
        if o in ("VDIV", "VRSQRT", "VSQRT"):
            (b, p1), k = self.vr(ft), (i.rs >> 2) & 3
            if o == "VSQRT":
                return f"{p1}c->q=ps2_sqrt(VLANE({b},{k}));"
            a, p2 = self.vr(fs)
            return f"{p1}{p2}c->q=ps2_{o[1:].lower()}(VLANE({a},{i.rs & 3}),VLANE({b},{k}));"
        if o == "VOPMULA":
            a, p1 = self.vr(fs)
            b, p2 = self.vr(ft)
            _, p3 = self.vr("A")
            return p1 + p2 + p3 + self.vw("A", f"VMASK(14,VOPM({a},{b}),VA)")
        if o == "VOPMSUB":
            a, p1 = self.vr(fs)
            b, p2 = self.vr(ft)
            _, p3 = self.vr("A")
            if not fd:
                return ""
            d, p4 = self.vr(fd)
            return p1 + p2 + p3 + p4 + self.vw(fd, f"VMASK(14,vsubq_f32(VA,VOPM({a},{b})),{d})")
        name, src = o[1:], "V"
        if name[-1] in "xyzw":
            src, name = "xyzw".index(name[-1]), name[:-1]
        elif name[-1] in "qi":
            src, name = name[-1], name[:-1]
        d = fd
        if name.endswith("A") and name != "A":
            d, name = "A", name[:-1]
        if name not in ("ADD", "SUB", "MUL", "MADD", "MSUB", "MAX", "MINI"):
            return None
        if d == 0:
            return ""
        a, pre = self.vr(fs)
        if src in ("q", "i"):
            b, n = f"vdupq_n_f32(c->{src})", None
        else:
            n, p1 = self.vr(ft)
            pre += p1
            b = n if src == "V" else f"VDUP({n},{src})"
        one = src == 3 and ft == 0                       # vf0.w vale 1
        prod = a if one else f"vmulq_f32({a},{b})" if src in ("V", "q", "i") else f"VMULK({a},{n},{src})"
        if name in ("MADD", "MSUB"):
            pre += self.vr("A")[1]
        def acc(plain, fused):
            return f"{plain}(VA,{a})" if one else f"{fused}(VA,{a},{b})" if src in ("V", "q", "i") else f"{fused}K(VA,{a},{n},{src})"
        e = {"ADD": f"vaddq_f32({a},{b})", "SUB": f"vsubq_f32({a},{b})", "MUL": prod, "MADD": acc("vaddq_f32", "VMLA"), "MSUB": acc("vsubq_f32", "VMLS"),
             "MAX": f"VMAXQ({a},{b})", "MINI": f"VMINQ({a},{b})"}[name]
        if m != 15:
            old, p2 = self.vr(d)
            pre += p2
            e = f"VMASK({m},{e},{old})"
        return pre + self.vw(d, e)

    def vu0(self, i):
        o, m = i.op, i.rs & 15
        ft, fs, fd = i.rt, i.rd, i.sa
        e = self.vfast(i)
        if e is not None:
            return e
        if o in ("VCALLMS", "VCALLMSR"):
            return f"vu0_callms(c,{hexs(((i.w >> 6) & 0x7FFF) * 8)});" if o == "VCALLMS" else "vu0_callms(c,c->cmsar0*8);"
        if o in ("VDIV", "VRSQRT"):
            return f"vu0_{o[1:].lower()}(c,{fs},{i.rs & 3},{ft},{(i.rs >> 2) & 3});"
        if o == "VSQRT":
            return f"vu0_sqrt(c,{ft},{(i.rs >> 2) & 3});"
        if o in ("VIADD", "VISUB", "VIAND", "VIOR"):
            op = {"VIADD": "+", "VISUB": "-", "VIAND": "&", "VIOR": "|"}[o]
            return f"c->vi[{fd}]=(u16)(c->vi[{fs}]{op}c->vi[{ft}]);" if fd else ""
        if o == "VIADDI":
            v = fd - 32 if fd & 16 else fd
            return f"c->vi[{ft}]=(u16)(c->vi[{fs}]+({v}));" if ft else ""
        if o == "VMTIR":
            return f"c->vi[{ft}]=(u16)c->vf[{fs}].w[{i.rs & 3}];" if ft else ""
        if o == "VMFIR":
            return f"vu0_mfir(c,{m},{ft},{fs});"
        if o in ("VLQI", "VSQI", "VLQD", "VSQD", "VILWR", "VISWR"):
            return f"vu0_{o[1:].lower()}(c,{m},{ft},{fs});"
        if o in ("VMOVE", "VMR32", "VABS") or o.startswith(("VITOF", "VFTOI")):
            return f"vu0_{o[1:].lower()}(c,{m},{ft},{fs});"
        if o == "VCLIP":
            return f"vu0_clip(c,{fs},{ft});"
        if o == "VOPMULA":
            return f"vu0_opmula(c,{fs},{ft});"
        if o == "VOPMSUB":
            return f"vu0_opmsub(c,{fd},{fs},{ft});"
        if o in ("VRNEXT", "VRGET", "VRINIT", "VRXOR"):
            return f"vu0_{o[1:].lower()}(c,{i.rs},{ft},{fs});"
        name = o[1:]
        src = "V"
        if name[-1] in "xyzw":
            src, name = "xyzw".index(name[-1]), name[:-1]
        elif name[-1] in "qi":
            src, name = {"q": "Q", "i": "I"}[name[-1]], name[:-1]
        acc = name.endswith("A") and name not in ("A",)
        if acc:
            name = name[:-1]
        b = f"VS_V(c,{ft})" if src == "V" else f"VS_B({'c->q' if src == 'Q' else 'c->i'})" if src in ("Q", "I") else f"VS_B(c->vf[{ft}].f[{src}])"
        return f"vu0_{name.lower()}(c,{m},{'&c->vacc' if acc else f'&c->vf[{fd}]'},c->vf[{fs}],{b});" if acc or fd else ""

    def cond(self, i, sx):
        o, rs, rt = i.op.removesuffix("L") if i.op not in ("BLTZAL", "BGEZAL") else i.op, i.rs, i.rt
        if o in ("BEQ", "BNE"):
            op = "==" if o == "BEQ" else "!="
            if sx >> rs & 1 and sx >> rt & 1:
                return f"{self.lo(rs)}{op}{self.lo(rt)}"
            if not rs or not rt:
                n = rs or rt
                return f"(r{n}|x{n}){op}0"
            return f"{self.v64(rs, 0)}{op}{self.v64(rt, 0)}"
        if o in ("BLTZ", "BGEZ"):
            return f"(s32){self.lo(rs) if sx >> rs & 1 else f'x{rs}'}{'<' if o == 'BLTZ' else '>='}0"
        if o in ("BLEZ", "BGTZ"):
            v = f"(s32){self.lo(rs)}" if sx >> rs & 1 else f"(s64){self.v64(rs, sx)}"
            return f"{v}{'<=' if o == 'BLEZ' else '>'}0"
        if o in ("BC1F", "BC1T"):
            return "!fc" if o == "BC1F" else "fc"
        if o in ("BC0F", "BC0T"):
            return "!cop0_dma_cond(c)" if o == "BC0F" else "cop0_dma_cond(c)"
        raise NotImplementedError(i.op)

    # -- funzione --------------------------------------------------------------
    def func(self, a):
        fi = self.a.info[a]
        f = fi.f
        idx = {k: n for n, k in enumerate(fi.order)}
        body, used = [], 0
        referenced = {s for b in fi.blocks.values() for s in b.succs()}
        chain = self._layout(fi)
        for pos, k in enumerate(chain):
            b = fi.blocks[k]
            plan = {}
            self.a.back_block(fi, b, fi.live_out_at[k], lambda n, live, sx: plan.__setitem__(n, (live, sx)))
            out = []
            self.vknown, self.vdirty = set(), set()
            self.quad, self.lanes_too = set(), set()
            sx = fi.sx_at.get(k, 1)
            skip = False
            at, base, dead = self._table_load(fi, b, k)
            for n, s in enumerate(b.steps):
                i = s[1]
                if n == at:                              # la lettura della tabella di salto: basta l'indice
                    out.append(f"jk=({self.addr(i)}-{hexs(base)})>>2;")
                    if dead and n in plan:
                        sx = sx_step(i, plan[n][1])
                        continue
                if n not in plan:
                    self.stats["saved"] += 1
                    continue
                if skip:
                    skip = False
                    sx = sx_step(i, sx)
                    continue
                live, sx = plan[n]
                self.stats["steps"] += 1
                if s[0] == "cond":
                    out.append(f"cnd={self.cond(i, sx)};")
                    continue
                if s[0] == "addr" and at is not None:
                    continue
                if s[0] == "addr":
                    out.append(f"dst={self.lo(i.rs)};")
                    continue
                if i.op == "SYSCALL":
                    io = self._sys(sx)
                    out.append(self.vflush() + io + f"guest_syscall(c,{hexs(i.pc)});r2=c->r[2].w[0];x2=c->r[2].w[1];")
                    continue
                yes, also = self._keep_quad(b, plan, n, i)
                if i.op == "POR" and self._quad_move(i):
                    live, sx = plan[n]
                    s = i.rs or i.rt
                    if yes:
                        (self.lanes_too.add if also else self.lanes_too.discard)(i.rd)
                        self.quad.add(i.rd)
                        out.append(f"Q{i.rd}=Q{s};" + self.split(i.rd, live))
                    else:
                        self.quad.discard(i.rd)
                        out.append(self.setq(i.rd, f"VTOQ(Q{s})", live))
                    continue
                self.quad -= {x for x in self.quad if defs(i) & (L(x) | U(x) | H(x))}
                if yes:
                    self.quad.add(i.rt)
                    (self.lanes_too.add if also else self.lanes_too.discard)(i.rt)
                two = self._pair(b, n, plan, i)
                if two is not None:
                    out.append(two)
                    skip = True
                    continue
                d = defs(i)
                if not d & live and not effect(i):
                    self.stats["dead"] += 1
                    continue
                if d and not d & live and i.op[0] == "L" and i.op != "LQC2" and (i.rt or i.rs == 29) and i.rs == 29:
                    self.stats["dead"] += 1
                    continue
                e = self.insn(i, live, sx)
                if "c->vf" in e.replace(".q;", "") and "=c->vf[" not in e or "vu0_" in e and "_cfc(" not in e:
                    e = self.vflush() + e
                if e:
                    out.append(e)
            end = fi.sx_at.get(k, 1)
            for s in b.steps:
                if s[0] == "i" and s[1].pc not in fi.drop:
                    end = sx_step(s[1], end)
            nxt = chain[pos + 1] if pos + 1 < len(chain) else None
            self.vdirty = {x for x in self.vdirty if self.vlive[a][k] >> 4 * (32 if x == "A" else x) & 15}
            out.append(self.vflush() + self._term(fi, b, k, idx, nxt))
            if k in self.ahead:                              # il nodo dopo si carica mentre si lavora su questo
                r, at, size = self.ahead[k]
                out.insert(0, f"AHEAD({r},{at},{size});")
            if k in self.cut:                                # da qui si scrive solo la lista grafica
                out.insert(0, "if(UNLIKELY(!frame_drawing()))return;")
            label = f"L{idx[k]}:;" if k in referenced else ""
            body.append(label + "".join(out))
        text = re.sub(r"\b([RW](?:8|16|32U?|64U?|128|F|Q))\(r29(?=[+,)])", r"\1S(r29", self._idle("\n".join(body)))
        text = "\n".join(fields(x) for x in text.split("\n"))
        return self._wrap(fi, text)

    def _pair(self, b, n, plan, i):
        """LDL k+7 / LDR k consecutive: un accesso solo, non allineato."""
        two = pair(b.steps, n)
        if two is None or n + 1 not in plan:
            return None
        lo, w = two[1], 7 if i.op[1] == "D" else 3
        live, sx = plan[n + 1]
        A = self.addr(lo)
        if i.op[0] == "L":
            if not defs(i) & live:
                return ""
            return self.set64(i.rt, f"R64U({A})", live) if w == 7 else self.set32(i.rt, f"R32U({A})", live)
        return f"W64U({A},{self.v64(i.rt, sx)});" if w == 7 else f"W32U({A},{self.lo(i.rt)});"

    def _sys(self, sx):
        s = f"c->r[29].w[0]=r29;"
        for n in range(3, 12):
            s += f"c->r[{n}].w[0]=r{n};c->r[{n}].w[1]={self.up(n, sx)};"
        return s

    def _layout(self, fi):
        """Ordine dei blocchi: si segue la caduta naturale."""
        out, seen = [], set()
        stack = [fi.f.start]
        while stack:
            k = stack.pop()
            while k is not None and k not in seen:
                seen.add(k)
                out.append(k)
                b = fi.blocks[k]
                t = b.term
                nxt = None
                if t[0] == "br":
                    stack.append(t[1])
                    nxt = t[2]
                elif t[0] in ("goto",):
                    nxt = t[1]
                elif t[0] in ("call",):
                    nxt = t[2]
                elif t[0] == "calli":
                    nxt = t[1]
                elif t[0] == "switch":
                    stack += [x for x in b.succs()]
                k = nxt
        return out

    def _goto(self, src, t, idx, nxt):
        back = ""
        s = src if not isinstance(src, tuple) else src[0]
        d = t if not isinstance(t, tuple) else t[1] if t[0] == "x" else t[0]
        if self.safe and d <= s:
            back = "SAFEPOINT();"
        if t == nxt:
            return back
        return f"{back}goto L{idx[t]};"

    def _term(self, fi, b, k, idx, nxt):
        t = b.term
        out = self.a.outmask(fi)
        if t[0] == "goto":
            return self._goto(k, t[1], idx, nxt)
        if t[0] == "br":
            g = self._goto(k, t[1], idx, None)
            return f"if(cnd){{{g}}}" + self._goto(k, t[2], idx, nxt)
        if t[0] == "switch":
            if self._table_load(fi, b, k)[0] is not None:
                pc = next(s[1].pc for s in b.steps if s[0] == "addr")
                byslot = {}
                for n, x in enumerate(self.p.tables[pc]):
                    byslot.setdefault(idx[t[1][x]], []).append(n)
                arms = "".join("".join(f"case {n}:" for n in ns) + f"goto L{y};" for y, ns in byslot.items())
                return f"switch(jk){{{arms}default:guest_bad_jump(c,jk);}}return;"
            arms = "".join(f"case {hexs(x)}:goto L{idx[y]};" for x, y in t[1].items())
            return f"switch(dst){{{arms}default:guest_bad_jump(c,dst);}}return;"
        if t[0] == "ret":
            return self.lanes_io(out, True) + "return;"
        if t[0] == "stop":
            return f"guest_stop(c,{hexs(k if not isinstance(k, tuple) else k[0] if k[0] != 'x' else k[1])});return;"
        live = fi.live_out_at[k]
        if t[0] in ("call", "calli"):
            if t[0] == "call":
                li, md, _ = self.a.callee(t[1])
                x = self.a.extra.get(t[1])
                ret = ABI_OUT | (x[1] if x else 0)
                go = f"f_{t[1]:08x}(c);"
            else:
                li, md = self.a.ind_live, self.a.ind_def
                ret = ABI_OUT
                go = "guest_call(c,dst);"
            if fi.gp_kept:
                md &= ~LU(28)                                # gp non cambia mai: la copia locale resta buona
            back = t[2] if t[0] == "call" else t[1]
            pre = self.lanes_io(self.a.passed(fi, k, li), True)
            return pre + go + self.lanes_io(live & md & ret, False) + (self._goto(k, back, idx, nxt) if back is not None else "return;")
        if t[0] == "tail":
            li, md, _ = self.a.callee(t[1])
            return self.lanes_io(self.a.passed(fi, k, li) | out & ~md, True) + f"f_{t[1]:08x}(c);return;"
        return self.lanes_io(self.a.passed(fi, k, self.a.ind_live) | out & ~self.a.ind_def, True) + "guest_call(c,dst);return;"

    def _idle(self, text):
        """Cicli che contano e basta (costruttori vuoti di vettori): si va subito al valore finale."""
        text, n = re.subn(r"^(L\d+):;cnd=(r\d+)!=(?!\2;)(r\d+|0u);\2=\2\+(0x1u|0xffffffffu);if\(cnd\)\{SAFEPOINT\(\);goto \1;\}",
                          r"\1:;\2=\3+\4;", text, flags=re.M)
        text, m = re.subn(r"^(L\d+):;(r\d+)=\2\+(0x1u|0xffffffffu);cnd=\2!=(?!\2;)(r\d+|0u);if\(cnd\)\{SAFEPOINT\(\);goto \1;\}",
                          r"\1:;\2=\4;", text, flags=re.M)
        self.stats["idle"] += n + m
        return text

    def _table_load(self, fi, b, k):
        """In un blocco che finisce con un salto a tabella: (passo della LW, base della tabella, valore letto inutile)."""
        if b.term[0] != "switch":
            return None, 0, False
        j = next(n for n, s in enumerate(b.steps) if s[0] == "addr")
        jr = b.steps[j][1]
        if jr.pc not in self.p.table_base:            # etichette salvate dal programma: si salta per indirizzo
            return None, 0, False
        for n in range(j - 1, -1, -1):
            if b.steps[n][0] == "i" and defs(b.steps[n][1]) & L(jr.rs):
                lw = b.steps[n][1]
                if lw.op != "LW" or lw.rt != jr.rs:
                    break
                again = any(uses(s[1], -1, 0) & L(jr.rs) for m, s in enumerate(b.steps) if m > n and m != j and s[0] == "i")
                return n, self.p.table_base[jr.pc], not again and not fi.live_out_at[k] & (L(jr.rs) | U(jr.rs))
        return None, 0, False

    def _wrap(self, fi, text):
        names = set(re.findall(r"\b(r\d+|x\d+|h\d+|f\d+|hi[01]|lo[01]|sa|acc|fc|cnd|dst|jk)\b", text))
        entry = self.lanes_io(fi.loadin, False)
        names |= set(re.findall(r"\b(r\d+|x\d+|h\d+|f\d+|hi[01]|lo[01]|sa|acc|fc)=", entry))
        names -= {"r0", "x0", "h0"}
        vf = sorted(set(re.findall(r"\b(?:V(?:\d+|A)|Q\d+)\b", text)))
        g = {"u32": [], "u64": [], "float": [], "int": []}
        for n in sorted(names):
            t = "u64" if n[0] == "h" or n in ("lo0", "lo1") else "float" if n == "acc" or (n[0] == "f" and n != "fc") \
                else "int" if n in ("fc", "cnd") else "u32"
            g[t].append(n + "=0")
        decl = "".join(f"{t} {','.join(v)};" for t, v in g.items() if v)
        decl += f"VF {','.join(vf)};" if vf else ""
        first = "RAM_BASE" if len(re.findall(r"\b[RW](?:8|16|32|64|128|F|Q)U?S?\(|SAFEPOINT", text)) >= RAM_MIN else "u8 *const ram = g_ram;"
        return f"void f_{fi.f.start:08x}(Ctx *c){{PROF(0x{fi.f.start:x}){decl}\n{entry}{first}\n{text}\n}}\n"
