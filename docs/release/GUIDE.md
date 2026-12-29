# Zatch Bell! Mamodo Fury for PS Vita: tester guide (@VERSION@)

**Private test build.** It contains no game files: you need your own PS2 discs as `.iso` files.

## Which version of the game

| Disc | Needed | For |
| --- | --- | --- |
| **Konjiki no Gashbell!! Gekitou! Saikyou no Mamono-tachi**, Japan, **SLPS-25440** | **Yes** | The game itself |
| **Zatch Bell! Mamodo Fury**, USA, **SLUS-21363** | Optional | English text and voices |

The USA disc alone does not work.

## What you need

- PS Vita with HENkaku/taiHEN and VitaShell, about 1.6 GB free on `ux0:`.
- HENkaku Settings > **Enable Unsafe Homebrew**.
- `libshacccg.suprx` in `ur0:data/`: install and run [ShaRKBR33D](https://github.com/Rinnegatamante/ShaRKBR33D) once. If other ports already work, you have it.
- [CapUnlocker](https://gamebrew.org/wiki/CapUnlocker_Vita), strongly recommended (fourth CPU core): copy `CapUnlocker.skprx` to `ur0:tai/`, add `ur0:tai/CapUnlocker.skprx` under `*KERNEL` in `ur0:tai/config.txt`, restart.
- For English: a computer with Python 3. Nothing else to install.

## Install

1. For English, open a terminal in this folder and run (on Windows use `py` instead of `python3`):

   ```sh
   python3 english.py JAPAN.iso USA.iso
   ```

   It creates `zatch-english.dat` (about 280 MB).
2. On the Vita create `ux0:data/zatch/` and copy the **Japanese** `.iso` there (any name), plus `zatch-english.dat`.
3. Install `@VPK@` with VitaShell (title ID `GASHV0001`) and launch it. If something is missing, a message says what.

## Controls

Same buttons as the PS2 version. **Circle confirms**, as on the Japanese disc. L/R are L1/R1; the rear touchpad is L2 (left half) and R2 (right half).

**SELECT + START** opens the EXTRA panel: text and voices, English or Japanese, separately. The change applies to what loads next.

Saves are in `ux0:data/zatch/save/`.

## Known issues

- About 56 images per second on average in fights. It drops when two cut-in pictures are on screen together and in big explosions. Game speed stays correct.
- The story was checked level by level with automated play, not in one full playthrough. **Levels 15 and 26 were never won in normal play.**
- Arcade, minigames, versus and gallery are mostly untested.
- The fight HUD stays in the 4:3 area.
- In the memory card question the highlight on "Yes" is a bit short.
- PlayStation TV is untested.

## What to test

1. Play the story in order and save. Close the game, open it again, choose Continue: is it the right level?
2. Levels 15 and 26: can you win them?
3. Endings: Easy ends at level 18, Normal at 36, Hard at 40.
4. The other modes, and switching language.

## Reports

After a crash or a freeze, **before launching the game again**, copy `log.txt` and `errore.txt` (if present) from `ux0:data/zatch/`. If you already relaunched it, take `log-prima.txt`. Send them with: Vita model, CapUnlocker yes/no, level and mode, language settings, and what you were doing.

- Error `C0-13006-0`: turn on **Enable Unsafe Homebrew**.
- Slow game: check CapUnlocker in `ur0:tai/config.txt`, then restart.
- Do not report speed from the Vita3K emulator.

## Licences

The port is LGPL-3.0 (`COPYING.LESSER`, `COPYING`). It links vitaGL and vitaShaRK (LGPL-3.0) and SceShaccCgExt (LGPL-2.1); `@KIT@` lets you relink it with your own versions. You do not need it to play. This port is not made or supported by the owners of the game.
