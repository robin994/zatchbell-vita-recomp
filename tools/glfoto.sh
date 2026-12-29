#!/bin/bash
# Come foto.sh, ma col backend OpenGL (glplay) a 960x544: glfoto.sh CARTELLA PRIMO OGNI ULTIMO [opzioni di zatch]
cd "$(dirname "$0")/.." || exit 1
out=$1 a=$2 n=$3 z=$4; shift 4; mkdir -p "$out"
mkfifo "$out/pipe.$$" || exit 1
build/mac/glplay "$out/pipe.$$" "$out" "$a" "$n" "$z" > "$out/replay.log" 2>&1 &
build/mac/zatch --mute --trace 0 --seconds 100 --vblanks $((z + 1)) "$@" --dump "$out/pipe.$$" original/jap/SLPS_254.40 original/jap/gioco.iso > "$out/gioco.log" 2>&1
wait; unlink "$out/pipe.$$"
grep -E "FATALE|MANCANTE|non letti" "$out/gioco.log"; grep -E "backend|FATALE|non gestit" "$out/replay.log" | sort | uniq -c; ls "$out"/*.ppm 2>/dev/null | wc -l
