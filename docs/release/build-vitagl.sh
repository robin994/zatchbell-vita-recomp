#!/bin/sh
# Builds vitaGL/libvitaGL.a with the options of the release.
set -eu
cd "$(dirname "$0")/vitaGL"
make -B -j4 CC="arm-vita-eabi-gcc '-Dshark_set_shader_association_path(p)=((void)(p))'" HAVE_SHADER_CACHE=1 NO_SPLASHSCREEN=1 LOG_ERRORS=0 libvitaGL.a
