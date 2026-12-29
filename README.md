# zatch-recomp

Ricompilazione statica di Konjiki no Gashbell!! / Zatch Bell! Mamodo Fury (PS2) per PS Vita. La base è il disco **giapponese** (SLPS-254.40);
testi e voci inglesi vengono dal disco americano (SLUS-213.63), facoltativo. Stesso metodo di cnk-recomp e i-ninja-recomp.
Niente materiale del gioco da pubblicare: ELF, ISO e C generato restano in `original/`, `gen/` e `build/`.

## Sulla console

- In `ux0:data/zatch/` la propria ISO giapponese (1,2 GB) e `zatch-english.dat` (276 MB), fatto sul PC dalla propria ISO americana:
  `python3 english.py JAPAN.iso USA.iso` ([tools/english.py](tools/english.py), solo Python 3). Senza il `.dat` si gioca in giapponese.
  I nomi non contano, si riconoscono dal contenuto. La ISO americana intera funziona ancora, ma non serve.
- `libshacccg.suprx` in `ur0:data/`; CapUnlocker per il quarto core.
- Lingua durante il gioco: **SELECT + triangolo** testi, **SELECT + quadrato** voci. La scelta resta salvata.

## Generare e provare

    tools/gen.sh                                    # EE e VU -> C, compilazione per il Mac
    tools/foto.sh CARTELLA PRIMO OGNI ULTIMO ...    # immagini col renderer software (riferimento)
    tools/glfoto.sh CARTELLA PRIMO OGNI ULTIMO ...  # le stesse col backend OpenGL a 960x544
    cmake -S vita -B build-vita -G Ninja -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake && ninja -C build-vita
    python3 -I tools/check_vpk.py build-vita/zatch.vpk
    python3 -I tools/vita3k_run.py NOME --iso JP.iso --usa zatch-english.dat --shacccg libshacccg.suprx --tasti ... --foto ...

Vedi [docs/stato.md](docs/stato.md).

## Licenza

Il codice di questa repo è distribuito con la GNU Lesser General Public License, versione 3 ([COPYING.LESSER](COPYING.LESSER), che completa la GPL 3 in [COPYING](COPYING)).
Non riguarda il gioco: programma, dati, testi, voci, immagini, marchi e il C generato dall'eseguibile restano dei rispettivi titolari e non sono inclusi.
