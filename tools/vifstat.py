"""Statistiche di un dump dei pacchetti grafici (cnk --dump): comandi VIF1, microprogrammi, formati."""
import collections, struct, sys
d = open(sys.argv[1], "rb").read()
parts, p, frames = [], 0, 0
while p + 8 <= len(d):
    ch, n = struct.unpack_from("<II", d, p)
    if ch == 1:
        parts.append(d[p + 8:p + 8 + n])
    p += 8 + n
s = b"".join(parts)
cmds, calls, mpg, fmts, direct = (collections.Counter() for _ in range(5))
p, cl, wl, bad = 0, 1, 1, 0
order = []
while p + 4 <= len(s):
    w = struct.unpack_from("<I", s, p)[0]
    imm, num, cmd = w & 0xFFFF, w >> 16 & 255, w >> 24 & 127
    p += 4
    if cmd == 0:
        continue
    if cmd >= 0x60:
        vn, vl = cmd >> 2 & 3, cmd & 3
        n = num or 256
        per = ((32 >> vl) * (vn + 1)) if not (vl == 3) else 16
        cnt = n if wl <= cl else cl * (n // wl) + min(n % wl, cl)
        fmts[(["S", "V2", "V3", "V4"][vn] + "-" + ["32", "16", "8", "5"][vl], "mask" if cmd & 16 else "", "usn" if imm & 0x4000 else "", "tops" if imm & 0x8000 else "", f"cl{cl}wl{wl}")] += n
        p += (per * cnt + 31) // 32 * 4
        cmds["UNPACK"] += 1
        continue
    name = {1: "STCYCL", 2: "OFFSET", 3: "BASE", 4: "ITOP", 5: "STMOD", 6: "MSKPATH3", 7: "MARK", 0x10: "FLUSHE", 0x11: "FLUSH", 0x13: "FLUSHA",
            0x14: "MSCAL", 0x15: "MSCALF", 0x17: "MSCNT", 0x20: "STMASK", 0x30: "STROW", 0x31: "STCOL", 0x4A: "MPG", 0x50: "DIRECT", 0x51: "DIRECTHL"}.get(cmd)
    if not name:
        bad += 1
        if bad < 5:
            print(f"comando ignoto {w:08x} a {p - 4:x}")
        continue
    cmds[name] += 1
    if name == "STCYCL":
        cl, wl = imm & 255, imm >> 8
    elif name in ("BASE", "OFFSET", "STMOD"):
        cmds[f"{name}={imm:x}"] += 1
    elif name in ("MSCAL", "MSCALF"):
        calls[f"{imm:x}"] += 1
    elif name == "STMASK":
        cmds[f"mask {struct.unpack_from('<I', s, p)[0]:08x}"] += 1
        p += 4
    elif name in ("STROW", "STCOL"):
        p += 16
    elif name == "MPG":
        k = (num or 256) * 8
        mpg[(f"{imm:x}", num or 256, hash(s[p:p + k]) & 0xFFFF)] += 1
        p += k
    elif name[:6] == "DIRECT":
        direct[(imm or 65536) * 16 // 1024] += 1
        p += (imm or 65536) * 16
for t, c in (("comandi", cmds), ("MSCAL", calls), ("MPG", mpg), ("formati", fmts), ("DIRECT KB", direct)):
    print(t, dict(c.most_common(40)))
print("ignoti", bad, "byte", len(s))
