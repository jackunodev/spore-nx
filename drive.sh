#!/bin/bash
# Run the PC version with commands read from standard input (see control() in runtime/host_pc.c).
# usage: drive.sh NAME SECONDS < commands ; log in build/drive/NAME.txt. Uses a private copy of the player folder.
cd "$(dirname "$0")"; mkdir -p build/drive
cat > build/drive/$1.ctl
[ -d build/drive/user_$1 ] || cp -r ${FROM:-build/user_pc} build/drive/user_$1
CONTROL=build/drive/$1.ctl SPORE_USER=build/drive/user_$1 timeout $(($2 + 20)) .venv/Scripts/python tools/pcrun.py $2 build/spore${TAG:+_$TAG}.exe > build/drive/$1.txt 2>&1
grep -v "open game\|suspended\|is called\|: none$\|not known" build/drive/$1.txt | cut -c1-300 | tail -${LINES_OUT:-25}
