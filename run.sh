#!/bin/bash
# boot with several thread switching patterns at once: run.sh [seconds] [seeds...]; log in build/run_SEED.txt
cd "$(dirname "$0")"; t=${1:-60}; shift; [ $# = 0 ] && set -- 1 2
for s in "$@"; do (EMU_SEED=$s SPORE_USER=build/user_$s timeout $((t + 25)) .venv/Scripts/python tools/emu.py build/boot.elf build/image.bin $t > build/run_$s.txt 2>&1) & done; wait
echo "== seed $1"; sed -n '/WinMain/,$p' build/run_$1.txt | cut -c1-330; shift
for s in "$@"; do echo "== seed $s"; grep -A3 -E "STOP|stopped|REACHED" build/run_$s.txt | cut -c1-250; done
