#!/bin/sh
# Genera il C (EE e VU) e compila la versione per il Mac.
cd "$(dirname "$0")/.." || exit 1
E=original/jap/SLPS_254.40 C=config/SLPS_254.40.json
python3 -m lanerc $E -o gen --config $C | cut -c1-200 && python3 -m lanerc.vurec $E $C gen &&
cmake -S . -B build/mac -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null && cmake --build build/mac --target "${1:-zatch}" 2>&1 | grep -E "error|warning|Undefined|\"_|FAILED" ; true
