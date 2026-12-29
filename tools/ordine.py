#!/usr/bin/env python3
"""ordine.py CHIAMATE... -o vita/ordine.ld --nm "PROGRAMMA nm ELF": mette vicine le funzioni calde del gioco.

Il codice tradotto è 17 MB, ma in gara il tempo sta in poche centinaia di funzioni sparse: cache e TLB della Vita passano da una all'altra.
CHIAMATE sono i file scritti da una build del Mac con -DGUEST_EDGES (EDGES=file EDGES_FROM=vblank): chi chiama chi, quante volte.
Si uniscono i chiamati ai chiamanti più frequenti (C3, come hfsort) e i gruppi si mettono in fila per densità di chiamate."""
import argparse, collections, re, subprocess
ap = argparse.ArgumentParser(); ap.add_argument('edges', nargs='+'); ap.add_argument('-o', required=True); ap.add_argument('--elf', required=True); ap.add_argument('--nm', default='arm-vita-eabi-nm'); ap.add_argument('--page', type=int, default=16384)
a = ap.parse_args()
size = {}
for l in subprocess.run([a.nm, '-S', a.elf], capture_output=True, text=True).stdout.split('\n'):
    m = re.match(r'\w+ (\w+) [tT] f_([0-9a-f]{8})$', l)
    if m: size[int(m[2], 16)] = int(m[1], 16)
edge = collections.Counter(); calls = collections.Counter()
for f in a.edges:
    rows = [l.split() for l in open(f)]
    tot = sum(int(r[2]) for r in rows)
    for x, y, n in rows:                                  # ogni gara pesa uguale
        w = int(n) / tot
        edge[int(x, 16), int(y, 16)] += w; calls[int(y, 16)] += w
hot = [f for f in calls if f in size]
group = {f: [f] for f in hot}; of = {f: f for f in hot}; gs = {f: size[f] for f in hot}; gc = {f: calls[f] for f in hot}
into = collections.defaultdict(list)
for (x, y), w in edge.items(): into[y].append((w, x))
for f in sorted(hot, key=lambda f: -calls[f] / max(size[f], 1)):
    for w, x in sorted(into[f], reverse=True)[:1]:
        if x not in of or w < .1 * calls[f]: continue
        g, h = of[x], of[f]
        if g == h or gs[g] + gs[h] > a.page: continue
        for k in group[h]: of[k] = g
        group[g] += group.pop(h); gs[g] += gs.pop(h); gc[g] += gc.pop(h)
order = [f for g in sorted(group, key=lambda g: -gc[g] / gs[g]) for f in group[g]]
with open(a.o, 'w') as o:
    o.write('.text : {\n' + ''.join('  *(.text.f_%08x)\n' % f for f in order) + '}\n')
c = 0; t = sum(calls[f] for f in hot); b = 0; marks = [.5, .8, .9, .99]
for f in order:
    c += calls[f]; b += size[f]
    while marks and c >= marks[0] * t: print('%d%% delle chiamate nei primi %d KB' % (marks.pop(0) * 100, b >> 10))
print(len(order), 'funzioni,', sum(size[f] for f in order) >> 10, 'KB')
