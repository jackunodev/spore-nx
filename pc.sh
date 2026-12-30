#!/bin/bash
# Build and run the PC version. usage: pc.sh [seconds]; output in build/pc.txt, pictures in build/shots_pc
cd "$(dirname "$0")"
JOBS=6 bash build_pc.sh 2>&1 | grep -E "error|undefined|failed," 
rm -f build/shots_pc/*.png; mkdir -p build/shots_pc build/user_pc
SPORE_USER=${SPORE_USER:-build/user_pc} SHOTS=build/shots_pc timeout $((${1:-30} + 30)) .venv/Scripts/python tools/pcrun.py ${1:-30} > build/pc.txt 2>&1
grep -v "open game\|suspended\|is called" build/pc.txt | cut -c1-300 | tail -${2:-40}; ls build/shots_pc | tail -20
