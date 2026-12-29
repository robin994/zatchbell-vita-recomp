"""Decodificatore dei microprogrammi VU (coppie da 64 bit: parola bassa = lower, alta = upper)."""
from collections import namedtuple

Op = namedtuple("Op", "op d fs ft fd bc imm w")     # d: maschera x=8 y=4 z=2 w=1

_BC = "xyzw"
UP = {}
for _b, _n in ((0, "ADD"), (4, "SUB"), (8, "MADD"), (12, "MSUB"), (16, "MAX"), (20, "MINI"), (24, "MUL")):
    for _k in range(4):
        UP[_b + _k] = (_n, _BC[_k])
UP.update({0x1C: ("MUL", "q"), 0x1D: ("MAX", "i"), 0x1E: ("MUL", "i"), 0x1F: ("MINI", "i"), 0x20: ("ADD", "q"), 0x21: ("MADD", "q"),
           0x22: ("ADD", "i"), 0x23: ("MADD", "i"), 0x24: ("SUB", "q"), 0x25: ("MSUB", "q"), 0x26: ("SUB", "i"), 0x27: ("MSUB", "i"),
           0x28: ("ADD", ""), 0x29: ("MADD", ""), 0x2A: ("MUL", ""), 0x2B: ("MAX", ""), 0x2C: ("SUB", ""), 0x2D: ("MSUB", ""),
           0x2E: ("OPMSUB", ""), 0x2F: ("MINI", "")})
UPS = {}
for _b, _n in ((0, "ADDA"), (4, "SUBA"), (8, "MADDA"), (12, "MSUBA"), (24, "MULA")):
    for _k in range(4):
        UPS[_b + _k] = (_n, _BC[_k])
for _k, _n in enumerate(("0", "4", "12", "15")):
    UPS[16 + _k] = ("ITOF" + _n, "")
    UPS[20 + _k] = ("FTOI" + _n, "")
UPS.update({0x1C: ("MULA", "q"), 0x1D: ("ABS", ""), 0x1E: ("MULA", "i"), 0x1F: ("CLIP", ""), 0x20: ("ADDA", "q"), 0x21: ("MADDA", "q"),
            0x22: ("ADDA", "i"), 0x23: ("MADDA", "i"), 0x24: ("SUBA", "q"), 0x25: ("MSUBA", "q"), 0x26: ("SUBA", "i"), 0x27: ("MSUBA", "i"),
            0x28: ("ADDA", ""), 0x29: ("MADDA", ""), 0x2A: ("MULA", ""), 0x2C: ("SUBA", ""), 0x2D: ("MSUBA", ""), 0x2E: ("OPMULA", ""),
            0x2F: ("NOP", "")})
LO = {0: "LQ", 1: "SQ", 4: "ILW", 5: "ISW", 8: "IADDIU", 9: "ISUBIU", 0x10: "FCEQ", 0x11: "FCSET", 0x12: "FCAND", 0x13: "FCOR",
      0x14: "FSEQ", 0x15: "FSSET", 0x16: "FSAND", 0x17: "FSOR", 0x18: "FMEQ", 0x1A: "FMAND", 0x1B: "FMOR", 0x1C: "FCGET",
      0x20: "B", 0x21: "BAL", 0x24: "JR", 0x25: "JALR", 0x28: "IBEQ", 0x29: "IBNE", 0x2C: "IBLTZ", 0x2D: "IBGTZ", 0x2E: "IBLEZ", 0x2F: "IBGEZ"}
LOA = {0x30: "IADD", 0x31: "ISUB", 0x32: "IADDI", 0x34: "IAND", 0x35: "IOR"}
LOS = {0x30: "MOVE", 0x31: "MR32", 0x34: "LQI", 0x35: "SQI", 0x36: "LQD", 0x37: "SQD", 0x38: "DIV", 0x39: "SQRT", 0x3A: "RSQRT", 0x3B: "WAITQ",
       0x3C: "MTIR", 0x3D: "MFIR", 0x3E: "ILWR", 0x3F: "ISWR", 0x40: "RNEXT", 0x41: "RGET", 0x42: "RINIT", 0x43: "RXOR", 0x64: "MFP",
       0x68: "XTOP", 0x69: "XITOP", 0x6C: "XGKICK", 0x70: "ESADD", 0x71: "ERSADD", 0x72: "ELENG", 0x73: "ERLENG", 0x74: "EATANxy",
       0x75: "EATANxz", 0x76: "ESUM", 0x78: "ESQRT", 0x79: "ERSQRT", 0x7A: "ERCPR", 0x7B: "WAITP", 0x7C: "ESIN", 0x7D: "EATAN", 0x7E: "EEXP"}


def upper(w):
    k = w & 63
    n, bc = UPS.get(w >> 4 & 0x7C | w & 3, ("UNKNOWN", "")) if k >= 0x3C else UP.get(k, ("UNKNOWN", ""))
    return Op(n, w >> 21 & 15, w >> 11 & 31, w >> 16 & 31, w >> 6 & 31, bc, 0, w)


def lower(w):
    k = w >> 25
    d, t, s, fd = w >> 21 & 15, w >> 16 & 31, w >> 11 & 31, w >> 6 & 31
    imm = (w & 0x7FF) - ((w & 0x400) << 1)
    if k == 0x40:
        j = w & 63
        if w == 0x8000033C:
            return Op("NOP", 0, 0, 0, 0, "", 0, w)
        if j < 0x3C:
            f = fd - ((fd & 16) << 1)
            return Op(LOA.get(j, "UNKNOWN"), d, s, t, fd, "", f, w)
        return Op(LOS.get(w >> 4 & 0x7C | w & 3, "UNKNOWN"), d, s, t, fd, "", 0, w)
    n = LO.get(k, "UNKNOWN")
    if n in ("IADDIU", "ISUBIU"):
        imm = w & 0x7FF | w >> 10 & 0x7800
    elif n[:2] == "FC":
        imm = w & 0xFFFFFF
    elif n[:2] == "FS":
        imm = w & 0x7FF | w >> 10 & 0x800
    return Op(n, d, s, t, fd, "", imm, w)


def decode(code):
    """byte -> [(upper, lower, bit E, bit I)]"""
    import struct
    out = []
    for k in range(0, len(code) & ~7, 8):
        lo, up = struct.unpack_from("<II", code, k)
        i = up >> 31
        out.append((upper(up), Op("LOI", 0, 0, 0, 0, "", lo, lo) if i else lower(lo), up >> 30 & 1, i))
    return out


def text(op):
    if op.op == "NOP":
        return "-"
    m = "".join(c for k, c in enumerate("xyzw") if op.d >> (3 - k) & 1)
    return f"{op.op}{op.bc}.{m} {op.fd},{op.fs},{op.ft} {op.imm:#x}"
