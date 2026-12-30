# Zatch Bell! Mamodo Fury for PS Vita

A static recompilation of the PlayStation 2 game *Konjiki no Gashbell!! Gekitou! Saikyou no Mamono-tachi* / *Zatch Bell! Mamodo Fury* for PS Vita and PlayStation TV. The game's EE and VU code is translated to C ahead of time and runs natively, with a new runtime and a vitaGL renderer at 960 × 544 in real widescreen.

**To play, you don't need this repository**: get the VPK from [Releases](https://github.com/robin994/zatchbell-vita-recomp/releases/latest) and follow the [setup guide](https://github.com/robin994/PSVita-Releases/blob/main/docs/zatch-bell-mamodo-fury.md).

There are no game files here: no executable, disc data, artwork or generated C. You need your own discs. The Japanese one (**SLPS-25440**) is the base. The US one (**SLUS-21363**) is optional and provides English text and voices. This project is not made by or supported by the owners of the game.

## Layout

| Folder | Contents |
| --- | --- |
| `lanerc/` | The recompiler: EE (MIPS R5900) and VU microprograms to C, in Python |
| `config/` | Which game functions are replaced by native ones |
| `runtime/` | Memory, threads, disc, memory card, sound, language switching, native game functions |
| `gfx/` | VIF, VU, GS and the OpenGL/vitaGL renderer, plus a software renderer used as the reference |
| `vita/` | PS Vita front end and packaging |
| `tools/` | Build, test and release scripts |
| `docs/stato.md` | Development notes, in Italian. Comments and commit messages are in Italian too |

## Building

You need Python 3, CMake, Ninja and [VitaSDK](https://vitasdk.org). Development was done on macOS; other systems are untested.

1. From your Japanese disc, put the `.iso` at `original/jap/gioco.iso` and its main executable at `original/jap/SLPS_254.40`.
2. Generate the C code and build the desktop version:

   ```sh
   sh tools/gen.sh
   ```

3. Build vitaGL and the VPK:

   ```sh
   sh tools/build_vitagl.sh
   cmake -S vita -B build-vita -G Ninja -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake
   ninja -C build-vita
   ```

The result is `build-vita/zatch.vpk`. The icon and LiveArea images are game artwork, so they are not included and a VPK built from here has a plain icon.

For English, `python3 tools/english.py JAPAN.iso USA.iso` creates `zatch-english.dat`, to be copied next to the `.iso` in `ux0:data/zatch/`.

## Status

The story mode was checked level by level with automated play, not in one full playthrough. Levels 15 and 26 were never won in normal play. Two-player versus on PlayStation TV was tested with simulated controllers only. Known limits are in the [setup guide](https://github.com/robin994/PSVita-Releases/blob/main/docs/zatch-bell-mamodo-fury.md#known-limits).

Most of the code was written with AI tools.

## Licence

The code is under the GNU Lesser General Public License, version 3 ([COPYING.LESSER](COPYING.LESSER), which supplements the GPL in [COPYING](COPYING)). The licence does not cover the game: its program, data, text, voices, images, trademarks and the C generated from its executable belong to their owners and are not included.

The Vita version uses [vitaGL](https://github.com/Rinnegatamante/vitaGL) and vitaShaRK by Rinnegatamante (LGPL-3.0) and SceShaccCgExt (LGPL-2.1).
