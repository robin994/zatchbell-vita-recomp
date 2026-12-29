#!/bin/sh
# Avvia la versione per il Mac: avvia.sh [opzioni]. Il registro va in build/avvio.log
cd "$(dirname "$0")/.." || exit 1
./build/mac/zatch "$@" original/jap/SLPS_254.40 original/jap/gioco.iso > build/avvio.log 2>&1; echo "esito $?"
