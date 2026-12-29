# Relink kit: Zatch Bell! Mamodo Fury for PS Vita, @VERSION@

This kit lets you relink the released program with your own versions of the LGPL libraries it uses, then install it.
It contains no files from the game disc. The port is LGPL-3.0 too. You do not need it to play.

It matches this package only:

```text
@VPK@
SHA-256 @SHA@
```

## LGPL libraries in the program

They are linked statically.

| Library | Licence | Source of the version used |
| --- | --- | --- |
| vitaGL | LGPL-3.0 | `vitaGL/` in this kit, commit [@VGL7@](https://github.com/Rinnegatamante/vitaGL/tree/@VGL@) |
| vitaShaRK 1.5 | LGPL-3.0 | https://github.com/Rinnegatamante/vitaShaRK/tree/v.1.5 |
| SceShaccCgExt 1.0.1 | LGPL-2.1 | https://github.com/bythos14/SceShaccCgExt/tree/v1.0.1 |

The vitaGL sources have one change: `UNIFORM_CIRCULAR_POOL_SIZE` in `source/utils/gxm_utils.c` is 4 MB instead of 2. Two things differ in the build: `vitaGL/Makefile` has the commit written in, because
this copy has no `.git` directory, and `build-vitagl.sh` turns the call to `shark_set_shader_association_path` into
nothing, because vitaShaRK 1.5 does not have it.

Licence texts are in `vitaGL/COPYING` (GPL-3.0), `vitaGL/COPYING.LESSER` (LGPL-3.0) and `LICENSES/`. Other linked
code is listed in `LICENSES/THIRD-PARTY.txt`.

You may modify these libraries, relink the program with your versions and reverse engineer the combined program to
debug your changes. No term of this release restricts that.

## What you need

- The original VPK above.
- [VitaSDK](https://vitasdk.org) with its `bin` directory in `PATH` and `VITASDK` set. The release was linked with the
  SDK built on 2026-05-24 12:26:20 (GCC 15.2.0). Another SDK can relink too, but `--verify-stock` will likely fail.
- Python 3. For vitaGL, also `make` and a POSIX shell.

## Check the kit

```sh
python3 relink.py ../@VPK@ --verify-stock --output ../stock.vpk
```

The loadable segments and relocations must match the released program. The linker prints warnings about `wchar_t` and
enum sizes: they are expected.

## Relink with your vitaGL

Edit the sources in `vitaGL/source`, then:

```sh
./build-vitagl.sh
python3 relink.py ../@VPK@ --lib libvitaGL.a=vitaGL/libvitaGL.a --output ../relinked.vpk
```

Without edits, adding `--verify-stock` shows that these sources give the released program.

`libvitashark.a` and `libSceShaccCgExt.a` work the same way. Repeat `--lib` to replace more than one. Keep the functions
the program calls, or the link fails.

## Install

Back up `ux0:data/zatch/save/`, then install the new VPK with VitaShell over the released one (title ID `GASHV0001`).
Install the original VPK again to go back.
