#!/bin/sh
# Compila la vitaGL del progetto, a un commit fissato e con opzioni note, in build/vitagl.
#   tools/build_vitagl.sh [clone locale da cui prendere i sorgenti]
set -e
COMMIT=0346b5fb3c2dbaef4cc8ab55073a4bf8dbdd2c9c
OPTIONS="HAVE_SHADER_CACHE=1 NO_SPLASHSCREEN=1 LOG_ERRORS=${VGL_LOG:-0}"
PATCH=costanti4
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIR="$ROOT/build/vitagl"
export VITASDK=${VITASDK:-/usr/local/vitasdk}
export PATH="$VITASDK/bin:$PATH"
[ -d "$DIR/.git" ] || git clone -q "${1:-https://github.com/Rinnegatamante/vitaGL}" "$DIR"
cd "$DIR"
git checkout -q -f "$COMMIT"
# Le costanti dei disegni stanno in un anello solo per tutte le immagini in coda alla GPU. Quando un colpo va a segno ne servono 1,9 MB a immagine: con i 2 MB
# di serie le nuove coprivano quelle ancora da leggere (terreno nero, erba a rettangoli pieni).
# Poi le ossa sono uscite dall'anello (gl.c, BUFFER[0]) e ne resta mezzo MB al più.
sed 's/^#define UNIFORM_CIRCULAR_POOL_SIZE .*/#define UNIFORM_CIRCULAR_POOL_SIZE (4 * 1024 * 1024)/' source/utils/gxm_utils.c >gxm_utils.new
grep -q 'POOL_SIZE (4 \* 1024' gxm_utils.new || { echo "anello delle costanti non trovato"; exit 1; }
mv gxm_utils.new source/utils/gxm_utils.c
[ "$(cat options.txt 2>/dev/null)" = "$COMMIT $OPTIONS $PATCH" ] || make clean >/dev/null
# vglSetShaderAssociationPath vuole una vitaShaRK più nuova di quella dell'SDK; qui non si usa
make -j6 CC="arm-vita-eabi-gcc '-Dshark_set_shader_association_path(p)=((void)(p))'" $OPTIONS >build.log 2>&1 || { tail -30 build.log; exit 1; }
echo "$COMMIT $OPTIONS $PATCH" >options.txt
ls -la libvitaGL.a
