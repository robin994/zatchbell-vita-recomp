"""Istruzioni in forma leggibile (per fun.py e irx.py)."""
R = "zero at v0 v1 a0 a1 a2 a3 t0 t1 t2 t3 t4 t5 t6 t7 s0 s1 s2 s3 s4 s5 s6 s7 t8 t9 k0 k1 gp sp fp ra".split()
MEM = set("LB LBU LH LHU LW LWU LD LQ SB SH SW SD SQ LWL LWR SWL SWR LDL LDR SDL SDR".split())


def show(i, names=None):
    names = names or (lambda a: f"{a:08x}")
    o, s, t, d = i.op, R[i.rs], R[i.rt], R[i.rd]
    n = o.lower().replace("_", ".")
    if i.w == 0:
        return "nop"
    if o in ("J", "JAL"):
        return f"{n:8}{names(i.target)}"
    if o in ("JR", "JALR"):
        return f"{n:8}{s}"
    if o in ("LWC1", "SWC1"):
        return f"{n:8}f{i.rt},{i.imm}({s})"
    if o in ("LQC2", "SQC2"):
        return f"{n:8}vf{i.rt},{i.imm}({s})"
    if o in MEM:
        return f"{n:8}{t},{i.imm}({s})"
    if o[0] == "B" and o not in ("BREAK",):
        if o.startswith(("BC1", "BC0", "BC2")):
            return f"{n:8}{names(i.target)}"
        two = o.startswith(("BEQ", "BNE"))
        return f"{n:8}{s},{t + ',' if two else ''}{names(i.target)}"
    if o == "LUI":
        return f"{n:8}{t},{i.imm & 0xffff:#x}"
    if o in ("ADDIU", "ADDI", "DADDIU", "SLTI", "SLTIU"):
        return f"{n:8}{t},{s},{i.imm}"
    if o in ("ANDI", "ORI", "XORI"):
        return f"{n:8}{t},{s},{i.w & 0xffff:#x}"
    if o in ("SLL", "SRL", "SRA", "DSLL", "DSRL", "DSRA", "DSLL32", "DSRL32", "DSRA32"):
        return f"{n:8}{d},{t},{i.sa}"
    if o in ("ADDU", "DADDU", "OR") and i.rt == 0:
        return f"move    {d},{s}"
    if o in ("MTC1", "MFC1"):
        return f"{n:8}{t},f{i.rd}"
    if o.endswith(("_S", "_W")):
        return f"{n:8}f{i.sa},f{i.rd},f{i.rt}"
    return f"{n:8}{d},{s},{t}" + (f"  sa={i.sa}" if i.sa else "")
