#!/usr/bin/env python3
"""Prova il VPK in Vita3K in una cartella sua (build/vita3k/NOME): la configurazione dell'utente non si tocca.
I tempi misurati qui non dicono nulla di quelli della console.

    python3 -I tools/vita3k_run.py NOME --iso GIOCO.iso [--shacccg libshacccg.suprx]
        [--secondi 60] [--tasti 700+60:X] [--vblank 1500] [--foto 300,700] [--passo 20000] [--set chiave=valore]
"""
import argparse
import os
import re
import subprocess
import sys
import time
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VITA3K = "/Applications/Vita3K.app/Contents/MacOS/Vita3K"
CONFIG = os.path.expanduser("~/Library/Application Support/Vita3K/Vita3K/config.yml")


def clone(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    subprocess.run(["cp", "-c", src, dst], check=True)


ap = argparse.ArgumentParser()
ap.add_argument("nome")
ap.add_argument("--iso", required=True)
ap.add_argument("--usa", help="ISO americana: testi e voci inglesi")
ap.add_argument("--shacccg")
ap.add_argument("--secondi", type=int, default=60)
for o in ("tasti", "vblank", "foto", "passo", "blocco", "scheda", "veloce", "catene", "funzioni", "finish", "largo", "hz", "limite", "campioni", "scatola", "sonda", "guardia", "testi", "voci", "ogni", "traccia", "sospesi", "vumano", "vifnuovo", "anticipo"):
    ap.add_argument("--" + o)
ap.add_argument("--set", action="append", default=[])
ap.add_argument("--vpk", default=ROOT + "/build-vita/zatch.vpk")
a = ap.parse_args()
if a.anticipo is None: a.anticipo = "0"      # nel traduttore di Vita3K ogni prefetch è una chiamata: sulla console resta acceso
if not re.fullmatch(r"[A-Za-z0-9_-]+", a.nome):
    sys.exit("un nome semplice")
run = f"{ROOT}/build/vita3k/{a.nome}"
fs = run + "/fs"
data = fs + "/ux0/data/zatch"
os.makedirs(data, exist_ok=True)
with zipfile.ZipFile(a.vpk) as z:
    z.extractall(fs + "/ux0/app/GASHV0001")
sh = fs + "/ur0/data/external/libshacccg.suprx"
if a.shacccg:
    clone(a.shacccg, sh)
elif not os.path.exists(sh):
    sys.exit("la prima volta serve --shacccg")
if not os.path.exists(data + "/gioco.iso"):
    clone(a.iso, data + "/gioco.iso")
usa = data + ("/zatch-english.dat" if a.usa and a.usa.endswith(".dat") else "/usa.iso")          # il file di tools/english.py o la ISO intera
if a.usa and not os.path.exists(usa):
    clone(a.usa, usa)
for n in os.listdir(data):
    if n == "log.txt" or n.startswith("foto"):
        os.remove(f"{data}/{n}")
ur = fs + "/ur0/data"
for n in os.listdir(ur) if os.path.isdir(ur) else []:             # le foto del giro prima non devono confondersi con queste
    if re.fullmatch(r"zatch-foto\d+\.ppm", n):
        os.remove(f"{ur}/{n}")
with open(data + "/prova.txt", "w") as f:
    f.writelines(f"{o}={getattr(a, o)}\n" for o in ("tasti", "vblank", "foto", "passo", "blocco", "scheda", "veloce", "catene", "funzioni", "finish", "largo", "hz", "limite", "campioni", "scatola", "sonda", "guardia", "testi", "voci", "ogni", "traccia", "sospesi", "vumano", "vifnuovo", "anticipo") if getattr(a, o))
cfg = open(CONFIG).read()
for k, v in {"pref-path": fs + "/", "show-welcome": "false", "check-for-updates-mode": "0", "discord-rich-presence": "false",
             "log-level": "2", "initial-setup": "true", "warn-missing-firmware": "false", "disable-surface-sync": "false",
             "audio-volume": "0", **dict(x.split("=", 1) for x in a.set)}.items():
    cfg = re.sub(rf"(?m)^{k}:.*$", lambda _: f"{k}: {v}", cfg)
open(run + "/config.yml", "w").write(cfg)
t = time.monotonic()
with open(run + "/emu.log", "wb") as out:
    p = subprocess.Popen([VITA3K, "--frontend", "sdl", "-c", run + "/config.yml", "-r", "GASHV0001"], stdout=out, stderr=subprocess.STDOUT)
    try:
        while p.poll() is None and time.monotonic() - t < a.secondi:
            time.sleep(0.5)
            try:
                log = open(data + "/log.txt", "rb").read()
            except OSError:
                continue
            if b"FATALE" in log or b"fine: " in log:
                time.sleep(1)
                break
    finally:
        if p.poll() is None:
            p.terminate()
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()
print(f"{a.nome}: {time.monotonic() - t:.0f} s, uscita {p.poll()}; {data}")
