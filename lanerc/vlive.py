"""Quali registri della VU0 servono ancora all'uscita di ogni blocco: gli altri non si riscrivono nel contesto.
Il gioco è C con assembly in linea: quasi nessun registro VU0 passa da una funzione all'altra. L'insieme di quelli che
una funzione qualunque legge prima di scriverli vale come "vivo" a ogni chiamata e a ogni ritorno."""
import re

ACC, ALL = 32, (1 << 33 * 4) - 16                      # 4 bit a registro, uno per corsia (x = 8 ... w = 1); vf0 è fisso
FULL = re.compile(r"V(ADD|SUB|MUL|MADD|MSUB|MAX|MINI)(A?)([xyzwqi]?)$")


def lanes(n, m=15):
    return m << 4 * n if n else 0


def vregs(i, calls=ALL):
    """(corsie lette, corsie scritte). Nel dubbio: lette, non scritte. `calls`: cosa legge un microprogramma."""
    o, m = i.op, i.rs & 15
    ft, fs, fd = i.rt, i.rd, i.sa
    if o == "LQC2":
        return 0, lanes(ft)
    if o == "SQC2":
        return lanes(ft), 0
    if o == "QMFC2":
        return lanes(fs), 0
    if o == "QMTC2":
        return 0, lanes(fs)
    if o[0] != "V" or o in ("VNOP", "VWAITQ"):
        return 0, 0
    if o.startswith("VCALLMS"):
        return calls, 0
    if o == "VOPMULA":
        return lanes(fs, 14) | lanes(ft, 14), lanes(ACC, 14)
    if o == "VOPMSUB":
        return lanes(fs, 14) | lanes(ft, 14) | lanes(ACC, 14), lanes(fd, 14)
    if o in ("VDIV", "VRSQRT"):
        return lanes(fs, 8 >> (i.rs & 3)) | lanes(ft, 8 >> (i.rs >> 2 & 3)), 0
    if o == "VSQRT":
        return lanes(ft, 8 >> (i.rs >> 2 & 3)), 0
    if o in ("VMOVE", "VABS") or o.startswith(("VITOF", "VFTOI")):
        return lanes(fs, m), lanes(ft, m)
    f = FULL.match(o)
    if not f or o in ("VMAXA", "VMINIA"):
        return lanes(ft) | lanes(fs) | lanes(fd) | lanes(ACC), 0
    second = 0 if f[3] and f[3] in "qi" else lanes(ft, 8 >> "xyzw".index(f[3]) if f[3] else m)
    return lanes(fs, m) | second | (lanes(ACC, m) if f[1] in ("MADD", "MSUB") else 0), lanes(ACC if f[2] else fd, m)


def _flow(info, edge, calls):
    out, enter = {}, 0
    for a, fi in info.items():
        sums = {}
        for k, b in fi.blocks.items():
            use = kill = 0
            for s in b.steps:
                if s[0] == "i":
                    u, d = vregs(s[1], calls)
                    use |= u & ~kill
                    kill |= d
            sums[k] = use, kill
        live_in, live_out, change = {}, {}, True
        while change:
            change = False
            for k in reversed(fi.order):
                lo = 0 if fi.blocks[k].term[0] in ("goto", "br", "switch") else edge
                for s in fi.blocks[k].succs():
                    lo |= live_in.get(s, 0)
                n = sums[k][0] | lo & ~sums[k][1]
                live_out[k] = lo
                if n != live_in.get(k):
                    live_in[k], change = n, True
        out[a] = live_out
        enter |= live_in[fi.f.start]
    return out, enter


def solve(info):
    """-> {funzione: {blocco: corsie vive in uscita}}, insieme vivo ai confini.
    Un microprogramma legge ciò che la sua funzione gli prepara: quello che resta dai chiamanti non è un ingresso
    (la prova --vucheck riempie apposta gli altri registri di valori assurdi e la partita non cambia)."""
    edge = 0
    while True:
        enter = _flow(info, edge, 0)[1] | edge
        if enter == edge:
            return _flow(info, edge, ALL)[0], edge
        edge = enter
