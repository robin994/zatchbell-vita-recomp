"""Un controllo per oggetto invece che per accesso.

Ogni accesso alla memoria del gioco controlla che l'indirizzo sia in RAM: somma, confronto, salto, lettura. Dove un blocco tocca più
campi dello stesso puntatore il controllo si fa una volta sul puntatore, e il blocco esce due volte: con gli accessi diretti e, per
scratchpad e registri, com'era. Le condizioni garantiscono che ogni indirizzo sia davvero in RAM: il risultato non cambia mai.
"""
import re

ACCESS = re.compile(r"\b([RW])(8|16|32U?|64U?|128|F|Q)\((r\d+)(?:\+0x([0-9a-f]+)u)?(?=[,)])")
REACH = 0x8000                       # campi fino a qui oltre il puntatore; di meno: fino a 0x1000 prima
BACK = 0x1000
WIDE = 9000                          # un pezzo più lungo non si raddoppia


def _statements(text):
    """Pezzi di testo che finiscono con un ; o una } fuori da ogni parentesi graffa."""
    out, depth, start = [], 0, 0
    for i, ch in enumerate(text):
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0 and not text.startswith("else", i + 1):
                out.append(text[start:i + 1])
                start = i + 1
        elif ch == ";" and depth == 0:
            out.append(text[start:i + 1])
            start = i + 1
    if start < len(text):
        out.append(text[start:])
    return out


def _off(m):
    v = int(m[4], 16) if m[4] else 0
    return v - (1 << 32) if v >> 31 else v


def _ok(m):
    return m[3] != "r29" and m[3] != "r0" and -BACK <= _off(m) < REACH - 16


def _sets(s):
    return set(re.findall(r"\b(r\d+)=(?!=)", s))


def _emit(part):
    """part: istruzioni di fila; un registro vale come base finché nessuna lo riscrive."""
    text = "".join(part)
    if len(text) > WIDE:
        return text
    count, dead, use = {}, set(), []
    for n, s in enumerate(part):
        hits = [m for m in ACCESS.finditer(s) if _ok(m) and m[3] not in dead]
        if "{" in s and _sets(s):
            hits = [m for m in hits if m[3] not in _sets(s)]
        use.append(hits)
        for m in hits:
            count.setdefault(m[3], []).append(m)
        dead |= _sets(s)
    good = {b for b, ms in count.items() if len(ms) >= 2}
    if sum(len(count[b]) for b in good) < 3 or not good:
        return text
    quad = {b for b in good if sum(m[2] in ("Q", "128") and _off(m) % 16 == 0 for m in count[b]) >= 2}
    cond = []
    for b in sorted(good):
        low = any(_off(m) < 0 for m in count[b])
        cond.append(f"FIELDS{'L' if low else ''}{'Q' if b in quad else ''}({b})")
    fast = []
    for s, hits in zip(part, use):
        o, at = [], 0
        for m in hits:
            if m[3] not in good:
                continue
            kind = m[2] + ("A" if m[2] in ("Q", "128") and m[3] in quad and _off(m) % 16 == 0 else "")
            o.append(s[at:m.start()] + f"{m[1]}{kind}P({m[3]},{_off(m)}")
            at = m.end()
        fast.append("".join(o) + s[at:])
    return f"if(LIKELY({'&&'.join(cond)})){{{''.join(fast)}}}else{{{text}}}"


def fields(line):
    m = re.match(r"L\d+:;", line)
    label, text = (m[0], line[m.end():]) if m else ("", line)
    part, out = [], []
    st = _statements(text)
    for n, s in enumerate(st):
        part.append(s)
        new = _sets(s)
        if not new or n + 1 == len(st):
            continue
        for b in new:                 # un puntatore appena letto e poi usato molto: da qui un pezzo nuovo
            k, uses = n + 1, 0
            while k < len(st):
                uses += sum(m[3] == b and _ok(m) for m in ACCESS.finditer(st[k]))
                if b in _sets(st[k]):
                    break
                k += 1
            if uses >= 3:
                out.append(_emit(part))
                part = []
                break
    if part:
        out.append(_emit(part))
    return label + "".join(out)
