#!/bin/sh
# Compila la vitaGL del progetto, a un commit fissato e con opzioni note, in build/vitagl.
#   tools/build_vitagl.sh [clone locale da cui prendere i sorgenti]
set -e
COMMIT=0346b5fb3c2dbaef4cc8ab55073a4bf8dbdd2c9c
OPTIONS="HAVE_SHADER_CACHE=1 NO_SPLASHSCREEN=1 LOG_ERRORS=${VGL_LOG:-0}"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIR="$ROOT/build/vitagl"
export VITASDK=${VITASDK:-/usr/local/vitasdk}
export PATH="$VITASDK/bin:$PATH"
[ -d "$DIR/.git" ] || git clone -q "${1:-https://github.com/Rinnegatamante/vitaGL}" "$DIR"
cd "$DIR"
git checkout -q "$COMMIT"
[ "$(cat options.txt 2>/dev/null)" = "$COMMIT $OPTIONS" ] || make clean >/dev/null
# vglSetShaderAssociationPath vuole una vitaShaRK più nuova di quella dell'SDK; qui non si usa
make -j6 CC="arm-vita-eabi-gcc '-Dshark_set_shader_association_path(p)=((void)(p))'" $OPTIONS >build.log 2>&1 || { tail -30 build.log; exit 1; }
echo "$COMMIT $OPTIONS" >options.txt
ls -la libvitaGL.a
