#!/usr/bin/env python3
"""Disassemblato grezzo: dis.py ELF inizio [n]"""
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
from lanerc.decode import Insn  # noqa: E402
from lanerc.elf import Elf  # noqa: E402

e = Elf(sys.argv[1])
a = int(sys.argv[2], 16)
for k in range(int(sys.argv[3]) if len(sys.argv) > 3 else 32):
    print(Insn(a + 4 * k, e.word(a + 4 * k)))
