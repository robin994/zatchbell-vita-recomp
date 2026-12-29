#!/bin/sh
# Rigenera, compila e prova insieme ricompilato, interprete e differenziale.
# try.sh ISO [cartella dei log]; TRACE=1 per seguire syscall e RPC
cd "$(dirname "$0")/.." || exit 1
ISO="$1"; W="${2:-build/log}"; mkdir -p "$W"
if [ ! -f gen/table.c ] || [ -n "$(find lanerc config original/SLES_515.11 -newer gen/.fatto 2>/dev/null)" ] || [ ! -f gen/.fatto ]; then
python3 -m lanerc original/SLES_515.11 -o gen --config config/SLES_515.11.json >"$W/lanerc.log" || { tail -5 "$W/lanerc.log"; exit 1; }
touch gen/.fatto; fi
ninja -C build >"$W/ninja.log" 2>&1 || { grep -E 'error|warning' "$W/ninja.log" | head -30; exit 1; }
T="${TRACE:-1}"
./build/cnk --trace "$T" --stall 2 --seconds "${SECS:-12}" original/SLES_515.11 "$ISO" >"$W/rec.log" 2>&1 &
./build/cnk --interp --trace "$T" --stall 2 --seconds "${SECS:-12}" original/SLES_515.11 "$ISO" >"$W/int.log" 2>&1 &
./build/cnk_diff --diff "${CALLS:-2}" --stall 2 --seconds "${DSECS:-15}" original/SLES_515.11 "$ISO" >"$W/diff.log" 2>&1 &
wait
wc -l "$W"/rec.log "$W"/int.log "$W"/diff.log | head -3
echo "== rec"; tail -"${N:-40}" "$W/rec.log" | cut -c1-180
echo "== int"; tail -5 "$W/int.log" | cut -c1-180
echo "== diff"; grep -a 'diff' "$W/diff.log" | head -"${D:-40}"; tail -2 "$W/diff.log" | cut -c1-180
