#!/bin/sh
# Mostra il C generato di una o più funzioni: c.sh 0018d950 ...
cd "$(dirname "$0")/.." || exit 1
for f in "$@"; do grep -h -A400 "^void f_$f(" gen/code_*.c | awk 'NR>1 && /^}/{print;exit}{print}'; done | sed -E 's/c->(r|f)\[[0-9]+\](\.[wd]\[[0-9]\])?=[a-z0-9]+;//g'
