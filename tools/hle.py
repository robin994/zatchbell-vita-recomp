"""Aggiunge voci alla configurazione: hle.py IND=funzione ... (override con +IND=funzione, radici con r:IND)"""
import json, sys
p = "config/SLPS_254.40.json"; c = json.load(open(p))
for a in sys.argv[1:]:
    if a[:2] == "r:": c["roots"] = sorted({*c["roots"], f"0x{int(a[2:], 16):08x}"}); continue
    k, v = a.lstrip("+").split("=")
    c["override" if a[0] == "+" else "hle"][f"0x{int(k, 16):08x}"] = v
json.dump(c, open(p, "w"), indent=1)
