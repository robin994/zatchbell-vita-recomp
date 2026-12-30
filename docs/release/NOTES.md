**First stable release of Zatch Bell! Mamodo Fury for PS Vita, and the source code is now public.** It runs natively at 960 × 544 in widescreen. The VPK contains no files from the game discs: you need your own PlayStation 2 disc of **Konjiki no Gashbell!! Gekitou! Saikyou no Mamono-tachi, Japan (SLPS-25440)**. For English text and voices, also **Zatch Bell! Mamodo Fury, USA (SLUS-21363)**.

The game is the same as in v0.1.0-beta.1, which received no reports. The story was checked level by level with automated play, not in one full playthrough, so please report anything that blocks your progress.

This port is not made by or supported by the developers or publishers of the game.

## What works

- Story mode on Easy, Normal and Hard up to the ending, and saves.
- English or Japanese text and voices, chosen separately in the EXTRA panel (SELECT + START).
- Real widescreen fights at the native resolution, with the gauges at the edges of the screen.
- Versus for two players in split screen on PlayStation TV (see below).

## Getting started

1. Read the [setup guide](@HUB@/blob/main/docs/@SLUG@.md) or `SETUP.md` below. The port uses VitaShell, unsafe homebrew and `libshacccg.suprx`. Install CapUnlocker as well: speed was only measured with it.
2. Install `@VPK@` with VitaShell.
3. Copy your Japanese `.iso` to `ux0:data/zatch/`. For English, make `zatch-english.dat` from both discs with `@TOOLS@` and Python 3, and copy it to the same folder.

The title ID is `GASHV0001`.

## Known issues

- The widescreen gauges, the full-screen speed lines and two-player support were checked on a computer, **not yet on a real Vita or PlayStation TV**.
- About 56 images per second on average in fights, less with two cut-in pictures together and in big explosions. The game speed stays correct. Split screen was never measured.
- Levels 15 and 26 were never won in normal play.
- Arcade, minigames and gallery are untested.
- Menus and story scenes stay in 4:3.
- The setup tool was tested on macOS only.

## Licences and relink kit

The source code is at [robin994/zatchbell-vita-recomp](https://github.com/robin994/zatchbell-vita-recomp), under LGPL-3.0. It contains no game files. This release statically links vitaGL (LGPL-3.0), vitaShaRK (LGPL-3.0) and SceShaccCgExt (LGPL-2.1). `@KIT@` lets you relink the program with your own versions; it includes the vitaGL sources and the licence texts, and says where the other sources are. You do not need it to play.

## Credits and checksums

The game belongs to its owners. The port is a static recompilation made for this project. Rendering uses [vitaGL](https://github.com/Rinnegatamante/vitaGL) by Rinnegatamante.

```text
@SUMS@
```
