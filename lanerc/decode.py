"""Decoder R5900: da una parola a un'istruzione con nome e campi.

I nomi sono quelli dei manuali; ciò che non è riconosciuto diventa "UNKNOWN" e
la build si ferma se è raggiungibile: nessuna istruzione viene saltata in silenzio.
"""

SPECIAL = {
    0: "SLL", 2: "SRL", 3: "SRA", 4: "SLLV", 6: "SRLV", 7: "SRAV", 8: "JR", 9: "JALR",
    10: "MOVZ", 11: "MOVN", 12: "SYSCALL", 13: "BREAK", 15: "SYNC", 16: "MFHI", 17: "MTHI",
    18: "MFLO", 19: "MTLO", 20: "DSLLV", 22: "DSRLV", 23: "DSRAV", 24: "MULT", 25: "MULTU",
    26: "DIV", 27: "DIVU", 32: "ADD", 33: "ADDU", 34: "SUB", 35: "SUBU", 36: "AND", 37: "OR",
    38: "XOR", 39: "NOR", 40: "MFSA", 41: "MTSA", 42: "SLT", 43: "SLTU", 44: "DADD", 45: "DADDU",
    46: "DSUB", 47: "DSUBU", 48: "TGE", 49: "TGEU", 50: "TLT", 51: "TLTU", 52: "TEQ", 54: "TNE",
    56: "DSLL", 58: "DSRL", 59: "DSRA", 60: "DSLL32", 62: "DSRL32", 63: "DSRA32",
}
REGIMM = {
    0: "BLTZ", 1: "BGEZ", 2: "BLTZL", 3: "BGEZL", 16: "BLTZAL", 17: "BGEZAL", 18: "BLTZALL",
    19: "BGEZALL", 24: "MTSAB", 25: "MTSAH",
}
PRIMARY = {
    2: "J", 3: "JAL", 4: "BEQ", 5: "BNE", 6: "BLEZ", 7: "BGTZ", 8: "ADDI", 9: "ADDIU", 10: "SLTI",
    11: "SLTIU", 12: "ANDI", 13: "ORI", 14: "XORI", 15: "LUI", 20: "BEQL", 21: "BNEL", 22: "BLEZL",
    23: "BGTZL", 24: "DADDI", 25: "DADDIU", 26: "LDL", 27: "LDR", 30: "LQ", 31: "SQ", 32: "LB",
    33: "LH", 34: "LWL", 35: "LW", 36: "LBU", 37: "LHU", 38: "LWR", 39: "LWU", 40: "SB", 41: "SH",
    42: "SWL", 43: "SW", 44: "SDL", 45: "SDR", 46: "SWR", 47: "CACHE", 49: "LWC1", 51: "PREF",
    54: "LQC2", 55: "LD", 57: "SWC1", 62: "SQC2", 63: "SD",
}
MMI = {
    0: "MADD", 1: "MADDU", 4: "PLZCW", 16: "MFHI1", 17: "MTHI1", 18: "MFLO1", 19: "MTLO1",
    24: "MULT1", 25: "MULTU1", 26: "DIV1", 27: "DIVU1", 32: "MADD1", 33: "MADDU1",
    52: "PSLLH", 54: "PSRLH", 55: "PSRAH", 60: "PSLLW", 62: "PSRLW", 63: "PSRAW",
}
MMI0 = {
    0: "PADDW", 1: "PSUBW", 2: "PCGTW", 3: "PMAXW", 4: "PADDH", 5: "PSUBH", 6: "PCGTH", 7: "PMAXH",
    8: "PADDB", 9: "PSUBB", 10: "PCGTB", 16: "PADDSW", 17: "PSUBSW", 18: "PEXTLW", 19: "PPACW",
    20: "PADDSH", 21: "PSUBSH", 22: "PEXTLH", 23: "PPACH", 24: "PADDSB", 25: "PSUBSB",
    26: "PEXTLB", 27: "PPACB", 30: "PEXT5", 31: "PPAC5",
}
MMI1 = {
    1: "PABSW", 2: "PCEQW", 3: "PMINW", 4: "PADSBH", 5: "PABSH", 6: "PCEQH", 7: "PMINH",
    10: "PCEQB", 16: "PADDUW", 17: "PSUBUW", 18: "PEXTUW", 20: "PADDUH", 21: "PSUBUH",
    22: "PEXTUH", 24: "PADDUB", 25: "PSUBUB", 26: "PEXTUB", 27: "QFSRV",
}
MMI2 = {
    0: "PMADDW", 2: "PSLLVW", 3: "PSRLVW", 4: "PMSUBW", 8: "PMFHI", 9: "PMFLO", 10: "PINTH",
    12: "PMULTW", 13: "PDIVW", 14: "PCPYLD", 16: "PMADDH", 17: "PHMADH", 18: "PAND", 19: "PXOR",
    20: "PMSUBH", 21: "PHMSBH", 26: "PEXEH", 27: "PREVH", 28: "PMULTH", 29: "PDIVBW",
    30: "PEXEW", 31: "PROT3W",
}
MMI3 = {
    0: "PMADDUW", 3: "PSRAVW", 8: "PMTHI", 9: "PMTLO", 10: "PINTEH", 12: "PMULTUW", 13: "PDIVUW",
    14: "PCPYUD", 18: "POR", 19: "PNOR", 26: "PEXCH", 27: "PCPYH", 30: "PEXCW",
}
FPU_S = {
    0: "ADD_S", 1: "SUB_S", 2: "MUL_S", 3: "DIV_S", 4: "SQRT_S", 5: "ABS_S", 6: "MOV_S", 7: "NEG_S",
    22: "RSQRT_S", 24: "ADDA_S", 25: "SUBA_S", 26: "MULA_S", 28: "MADD_S", 29: "MSUB_S",
    30: "MADDA_S", 31: "MSUBA_S", 36: "CVT_W_S", 40: "MAX_S", 41: "MIN_S",
    48: "C_F_S", 50: "C_EQ_S", 52: "C_LT_S", 54: "C_LE_S",
}

BC = "xyzw"
VU_S1 = {}
for base, stem in ((0, "VADD"), (4, "VSUB"), (8, "VMADD"), (12, "VMSUB"), (16, "VMAX"), (20, "VMINI"), (24, "VMUL")):
    for k in range(4):
        VU_S1[base + k] = stem + BC[k]
VU_S1.update({
    28: "VMULq", 29: "VMAXi", 30: "VMULi", 31: "VMINIi", 32: "VADDq", 33: "VMADDq", 34: "VADDi",
    35: "VMADDi", 36: "VSUBq", 37: "VMSUBq", 38: "VSUBi", 39: "VMSUBi", 40: "VADD", 41: "VMADD",
    42: "VMUL", 43: "VMAX", 44: "VSUB", 45: "VMSUB", 46: "VOPMSUB", 47: "VMINI", 48: "VIADD",
    49: "VISUB", 50: "VIADDI", 52: "VIAND", 53: "VIOR", 56: "VCALLMS", 57: "VCALLMSR",
})
VU_S2 = {}
for base, stem in ((0, "VADDA"), (4, "VSUBA"), (8, "VMADDA"), (12, "VMSUBA"), (24, "VMULA")):
    for k in range(4):
        VU_S2[base + k] = stem + BC[k]
VU_S2.update({
    16: "VITOF0", 17: "VITOF4", 18: "VITOF12", 19: "VITOF15", 20: "VFTOI0", 21: "VFTOI4",
    22: "VFTOI12", 23: "VFTOI15", 28: "VMULAq", 29: "VABS", 30: "VMULAi", 31: "VCLIP",
    32: "VADDAq", 33: "VMADDAq", 34: "VADDAi", 35: "VMADDAi", 36: "VSUBAq", 37: "VMSUBAq",
    38: "VSUBAi", 39: "VMSUBAi", 40: "VADDA", 41: "VMADDA", 42: "VMULA", 44: "VSUBA", 45: "VMSUBA",
    46: "VOPMULA", 47: "VNOP", 48: "VMOVE", 49: "VMR32", 52: "VLQI", 53: "VSQI", 54: "VLQD",
    55: "VSQD", 56: "VDIV", 57: "VSQRT", 58: "VRSQRT", 59: "VWAITQ", 60: "VMTIR", 61: "VMFIR",
    62: "VILWR", 63: "VISWR", 64: "VRNEXT", 65: "VRGET", 66: "VRINIT", 67: "VRXOR",
})


class Insn:
    __slots__ = ("pc", "w", "op", "rs", "rt", "rd", "sa", "imm", "target")

    def __init__(self, pc, w):
        self.pc, self.w = pc, w
        self.rs, self.rt, self.rd, self.sa = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
        self.imm = (w & 0xFFFF) - ((w & 0x8000) << 1)
        self.target = None
        self.op = self._name()
        if self.op in ("J", "JAL"):
            self.target = ((pc + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2)
        elif self.op in COND:
            self.target = (pc + 4 + self.imm * 4) & 0xFFFFFFFF

    def _name(self):
        w, p, f = self.w, self.w >> 26, self.w & 63
        if p == 0:
            return SPECIAL.get(f, "UNKNOWN")
        if p == 1:
            return REGIMM.get(self.rt, "UNKNOWN")
        if p == 28:
            table = {8: MMI0, 40: MMI1, 9: MMI2, 41: MMI3}.get(f)
            if table:
                return table.get(self.sa, "UNKNOWN")
            if f == 48:
                return {0: "PMFHL_LW", 1: "PMFHL_UW", 2: "PMFHL_SLW", 3: "PMFHL_LH", 4: "PMFHL_SH"}.get(self.sa, "UNKNOWN")
            if f == 49:
                return "PMTHL_LW" if self.sa == 0 else "UNKNOWN"
            return MMI.get(f, "UNKNOWN")
        if p == 16:
            if self.rs == 0:
                return "MFC0"
            if self.rs == 4:
                return "MTC0"
            if self.rs == 8:
                return {0: "BC0F", 1: "BC0T", 2: "BC0FL", 3: "BC0TL"}.get(self.rt, "UNKNOWN")
            if self.rs == 16:
                return {1: "TLBR", 2: "TLBWI", 6: "TLBWR", 8: "TLBP", 24: "ERET", 56: "EI", 57: "DI"}.get(f, "UNKNOWN")
            return "UNKNOWN"
        if p == 17:
            if self.rs == 16:
                return FPU_S.get(f, "UNKNOWN")
            if self.rs == 20:
                return "CVT_S_W" if f == 32 else "UNKNOWN"
            if self.rs == 8:
                return {0: "BC1F", 1: "BC1T", 2: "BC1FL", 3: "BC1TL"}.get(self.rt, "UNKNOWN")
            return {0: "MFC1", 2: "CFC1", 4: "MTC1", 6: "CTC1"}.get(self.rs, "UNKNOWN")
        if p == 18:
            if self.rs >= 16:
                if f >= 60:
                    return VU_S2.get((w & 3) | ((w >> 4) & 0x7C), "UNKNOWN")
                return VU_S1.get(f, "UNKNOWN")
            if self.rs == 8:
                return {0: "BC2F", 1: "BC2T", 2: "BC2FL", 3: "BC2TL"}.get(self.rt, "UNKNOWN")
            return {1: "QMFC2", 2: "CFC2", 5: "QMTC2", 6: "CTC2"}.get(self.rs, "UNKNOWN")
        return PRIMARY.get(p, "UNKNOWN")

    def __repr__(self):
        return f"{self.pc:08x} {self.op} rs{self.rs} rt{self.rt} rd{self.rd} sa{self.sa} imm{self.imm}" + (
            f" ->{self.target:08x}" if self.target is not None else "")


COND = {
    "BEQ", "BNE", "BLEZ", "BGTZ", "BEQL", "BNEL", "BLEZL", "BGTZL", "BLTZ", "BGEZ", "BLTZL", "BGEZL",
    "BLTZAL", "BGEZAL", "BLTZALL", "BGEZALL", "BC1F", "BC1T", "BC1FL", "BC1TL", "BC0F", "BC0T",
    "BC0FL", "BC0TL", "BC2F", "BC2T", "BC2FL", "BC2TL",
}
LIKELY = {x for x in COND if x.endswith("L") and x not in ("BLTZAL", "BGEZAL")}
JUMPS = COND | {"J", "JAL", "JR", "JALR"}
