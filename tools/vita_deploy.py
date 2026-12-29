#!/usr/bin/env python3
"""Copia, avvia e rilegge il gioco su una Vita con VitaCompanion (FTP 1337, comandi 1338).
Tocca solo ux0:data/zatch e il titolo GASHV0001 (nelle prove il gioco scrive anche ur0:data/zatch-log.txt). La prima volta passa da ux0:data/zatch-installa.

    python3 -I tools/vita_deploy.py --host IP check
    python3 -I tools/vita_deploy.py --host IP iso FILE [--nome inglese]          # riprende se si interrompe
    python3 -I tools/vita_deploy.py --host IP install            # il VPK la prima volta (o con --intero), poi solo eboot.bin
    python3 -I tools/vita_deploy.py --host IP run [--secondi 60] [--tasti 700+60:X] [--vblank N] [--foto 300]
    python3 -I tools/vita_deploy.py --host IP log
"""
import argparse
import ftplib
import io
import ipaddress
import os
import socket
import sys
import time
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VPK = os.path.join(ROOT, os.environ.get("ZATCH_BUILD", "build-vita").lstrip("/"), "zatch.vpk")
DATA, TITLE = "ux0:data/zatch", "GASHV0001"


def connect(host):
    f = ftplib.FTP()
    f.set_debuglevel(int(os.environ.get("FTP_DEBUG", "0")))
    f.connect(host, 1337, timeout=30)
    f.login()
    f.voidcmd("TYPE I")
    return f


def names(f, path):
    try:
        return {p.rstrip("/").rsplit("/", 1)[-1] for p in f.nlst(path)}
    except ftplib.error_perm:
        return set()


def size(f, path):
    try:
        return f.size(path)
    except ftplib.error_perm:
        return None


def get(f, path):
    b = io.BytesIO()
    f.retrbinary("RETR " + path, b.write, 65536)
    return b.getvalue()


def put(f, data, path):
    """Copia e rilegge: una scheda rovinata può dare la dimensione giusta e il contenuto sbagliato."""
    f.storbinary("STOR " + path, io.BytesIO(data), 65536)
    back = get(f, path)
    if back != data:
        k = next((k for k, (x, y) in enumerate(zip(back, data)) if x != y), min(len(back), len(data)))
        sys.exit(f"contenuto diverso dal byte {k}: {path} ({len(back)} byte riletti su {len(data)})")
    print("copiato e riletto uguale:", path, len(data))


def replace(f, data, path):
    """Il file vecchio resta finché il nuovo non è stato riletto; una copia va anche sul Mac."""
    old = get(f, path)
    os.makedirs(ROOT + "/build/vita", exist_ok=True)
    open(ROOT + "/build/vita/precedente-" + os.path.basename(path), "wb").write(old)
    if old == data:
        print("già uguale:", path)
        return
    put(f, data, path + ".new")
    f.delete(path)
    f.rename(path + ".new", path)
    if get(f, path) != data:
        sys.exit("contenuto diverso dopo il cambio di nome: " + path)
    print("sostituito", path)


def command(host, text, wait=5):
    with socket.create_connection((host, 1338), 10) as s:
        s.settimeout(wait)
        s.sendall(text.encode() + b"\n")
        s.shutdown(socket.SHUT_WR)
        try:
            return s.recv(500).decode("utf-8", "replace").strip()
        except socket.timeout:
            return ""


PART = 1 << 26


def send_iso(host, src, name):
    """La ISO intera, 64 MB a connessione: se cade si riprende da dove era. Prende il nome vero solo alla fine, così il gioco non ne apre mai una a metà."""
    total, tries, part, last = os.path.getsize(src), 0, f"{DATA}/{name}.parte", f"{DATA}/{'zatch-english.dat' if name == 'inglese' else name + '.iso'}"
    f = connect(host)
    if size(f, last) == total:
        print("già presente:", last)
        return
    f.quit()
    start, sent = time.time(), 0
    with open(src, "rb") as i:
        while True:
            f = None
            try:
                f = connect(host)
                have = size(f, part) or 0
                if have > total:
                    sys.exit(f"{part} è più grande dell'originale")
                if have == total:
                    f.rename(part, last)
                    print("fatto:", last, size(f, last), "byte")
                    f.quit()
                    return
                i.seek(have)
                k = min(PART, total - have)
                f.storbinary(("APPE " if have else "STOR ") + part, io.BytesIO(i.read(k)), 65536)
                f.quit()
                sent += k
                tries = 0
                print(f"{name}: {(have + k) >> 20} di {total >> 20} MB, {sent / (time.time() - start) / 1e6:.2f} MB/s", flush=True)
            except (OSError, EOFError, ftplib.Error) as e:
                tries += 1
                print("interrotto:", e, flush=True)
                if f:
                    f.close()
                if tries > 5:
                    sys.exit("VitaCompanion non risponde")
                time.sleep(10)


def promote(host, f):
    """Prima installazione senza VitaShell: il VPK estratto in una cartella nostra, poi `promote`."""
    base = "ux0:data/zatch-installa"
    if "zatch-installa" not in names(f, "ux0:data"):
        f.mkd(base)
    with zipfile.ZipFile(VPK) as z:
        made = set()
        for n in sorted(z.namelist()):
            if n.endswith("/"):
                continue
            d = n.split("/")[:-1]
            for k in range(1, len(d) + 1):
                p = "/".join(d[:k])
                if p not in made:
                    made.add(p)
                    if d[k - 1] not in names(f, base + "/" + "/".join(d[:k - 1]) if k > 1 else base):
                        f.mkd(base + "/" + p)
            put(f, z.read(n), f"{base}/{n}")
    print("promote:", command(host, "promote " + base, 60))


ap = argparse.ArgumentParser()
ap.add_argument("--host", required=True, type=lambda s: s if ipaddress.IPv4Address(s).is_private else sys.exit("solo rete locale"))
ap.add_argument("azione", choices=["check", "iso", "install", "run", "log", "filmati"])
ap.add_argument("file", nargs="?")
ap.add_argument("--nome", choices=["gioco", "usa", "inglese"], default="gioco")
ap.add_argument("--intero", action="store_true", help="install: tutto il VPK, anche icona e LiveArea")
ap.add_argument("--secondi", type=int, default=60)
for o in ("tasti", "auto", "salva", "vblank", "foto", "passo", "testi", "voci", "vumano", "vifnuovo", "veloce", "campioni", "funzioni", "lista", "arm", "pronti", "anticipo", "gpu", "limite", "gl", "banco", "ordine", "traccia", "file"):
    ap.add_argument("--" + o)
a = ap.parse_args()
f = connect(a.host)
if DATA.rsplit("/", 1)[1] not in names(f, "ux0:data"):
    if a.azione == "check":
        print(DATA, "non c'è")
    else:
        f.mkd(DATA)
installed = TITLE in names(f, "ux0:app")
if a.azione == "check":
    print("installato:", installed)
    print(DATA, sorted(names(f, DATA)))
    print("libshacccg:", "libshacccg.suprx" in names(f, "ur0:data/external") | names(f, "ur0:data"))
    for t in ("ur0:tai/config.txt", "ux0:tai/config.txt"):
        r = []
        try:
            f.retrlines("RETR " + t, r.append)
            print(t, "capunlocker:", [x for x in r if "capunlock" in x.lower()])
        except ftplib.error_perm:
            print(t, "assente")
elif a.azione == "install":
    if installed:
        print("quit:", command(a.host, "quit " + TITLE))
        time.sleep(2)
    if installed and not a.intero:
        with zipfile.ZipFile(VPK) as z:
            replace(f, z.read("eboot.bin"), f"ux0:app/{TITLE}/eboot.bin")
    else:
        promote(a.host, f)
        print("installato:", TITLE in names(f, "ux0:app"))
elif a.azione == "iso":                                      # --nome gioco (giapponese), inglese (il file di tools/english.py) o usa
    f.quit()
    send_iso(a.host, a.file, a.nome)
    sys.exit()
elif a.azione == "filmati":                                  # nella memoria interna: la cartella fatta da tools/filmati.py
    dest = "ur0:data/zatch-filmati"
    if dest.rsplit("/", 1)[1] not in names(f, "ur0:data"):
        f.mkd(dest)
    for n in sorted(os.listdir(a.file)):
        if n.endswith(".mp4"):
            data = open(os.path.join(a.file, n), "rb").read()
            if size(f, f"{dest}/{n}") != len(data):
                put(f, data, f"{dest}/{n}")
elif a.azione == "run":
    if not installed:
        sys.exit("non installato")
    print("quit:", command(a.host, "quit " + TITLE))
    time.sleep(2)
    old = names(f, DATA)
    script = "".join(f"{o}={getattr(a, o)}\n" for o in ("tasti", "auto", "salva", "vblank", "foto", "passo", "testi", "voci", "vumano", "vifnuovo", "veloce", "campioni", "funzioni", "lista", "arm", "pronti", "anticipo", "gpu", "limite", "gl", "banco", "ordine", "traccia", "file") if getattr(a, o))
    if script:
        put(f, script.encode(), DATA + "/prova.txt")
    elif "prova.txt" in old:
        f.delete(DATA + "/prova.txt")
    if "log.txt" in old:
        f.delete(DATA + "/log.txt")
    dumps = {n for n in names(f, "ux0:data") if n.endswith(".psp2dmp")}
    print("launch:", command(a.host, "launch " + TITLE))
    time.sleep(a.secondi)
    new = {n for n in names(f, "ux0:data") if n.endswith(".psp2dmp")} - dumps
    print("core dump:", sorted(new))
if a.azione in ("run", "log"):
    b = io.BytesIO()
    f.retrbinary(f"RETR {DATA}/log.txt", b.write)
    os.makedirs(ROOT + "/build/vita", exist_ok=True)
    open(ROOT + "/build/vita/log.txt", "wb").write(b.getvalue())
    print(b.getvalue().decode("utf-8", "replace"))
    if "zatch-errore.txt" in names(f, "ur0:data"):
        print(get(f, "ur0:data/zatch-errore.txt").decode("utf-8", "replace"))
    if "zatch-scatola.txt" in names(f, "ur0:data"):
        box = get(f, "ur0:data/zatch-scatola.txt")
        open(ROOT + "/build/vita/scatola.txt", "wb").write(box)
        print(f"scatola nera: {box.count(10)} righe in build/vita/scatola.txt; ultima:", box.decode("utf-8", "replace").strip().rsplit(chr(10), 1)[-1])
    if "zatch-log.txt" in names(f, "ur0:data"):               # la copia nella memoria interna, nelle prove
        spare = get(f, "ur0:data/zatch-log.txt")
        open(ROOT + "/build/vita/log-interno.txt", "wb").write(spare)
        print(f"copia interna: {len(spare)} byte, scheda: {len(b.getvalue())}; in build/vita/log-interno.txt")
f.quit()
