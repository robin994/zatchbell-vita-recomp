"""Scoperta delle funzioni con memoria su disco: la chiave è fatta di ELF, intervalli e sorgenti di lanerc."""
import hashlib
import json
import pathlib
import pickle
import sys

from .discover import Program
from .elf import Elf

ROOT = pathlib.Path(__file__).resolve().parent


def program(elf_path, cfg):
    h = hashlib.sha256(pathlib.Path(elf_path).read_bytes())
    h.update(json.dumps([cfg.get("text"), sys.version]).encode())
    for n in ("decode.py", "discover.py", "elf.py", "cache.py"):
        h.update((ROOT / n).read_bytes())
    d = ROOT.parent / "build" / "cache"
    p = d / f"{h.hexdigest()[:24]}.pickle"
    if p.exists():
        return pickle.loads(p.read_bytes())       # scritto solo da qui sotto
    prog = Program(Elf(elf_path, cfg.get("text"))).run()
    prog.log = None
    d.mkdir(parents=True, exist_ok=True)
    for old in d.glob("*.pickle"):
        old.unlink()
    t = p.with_suffix(".tmp")
    t.write_bytes(pickle.dumps(prog, -1))
    t.replace(p)
    return prog
