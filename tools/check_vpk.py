#!/usr/bin/env python3
"""Rilegge il VPK: ATTRIBUTE2 dev'essere 12 e i PNG a 8 bit con tavolozza, o il sistema lo rifiuta."""
import struct
import sys
import zipfile

z = zipfile.ZipFile(sys.argv[1])
d = z.read("sce_sys/param.sfo")
_, _, k, t, n = struct.unpack("<4sIIII", d[:20])
sfo = {}
for i in range(n):
    ko, f, ln, _, o = struct.unpack("<HHIII", d[20 + 16 * i:36 + 16 * i])
    v = d[t + o:t + o + ln]
    sfo[d[k + ko:].split(b"\0")[0].decode()] = struct.unpack("<I", v)[0] if f == 0x404 else v.rstrip(b"\0").decode()
bad = [m for m in z.namelist() if m.endswith(".png") and z.read(m)[24:26] != b"\x08\x03"]
print({q: sfo[q] for q in ("TITLE", "TITLE_ID", "ATTRIBUTE2") if q in sfo}, "PNG errati:", bad)
sys.exit(sfo.get("ATTRIBUTE2") != 12 or bool(bad))
