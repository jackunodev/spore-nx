#!/bin/bash
# Send commands (standard input) to a running drive.sh session, then take a picture and wait for it. usage: say.sh NAME PICTURE < commands
cd "$(dirname "$0")"; rm -f build/drive/$2.png
{ cat; echo "shot build/drive/$2.png"; } >> build/drive/$1.ctl
for i in $(seq 300); do [ -f build/drive/$2.png ] && break; sleep 0.2; grep -q "stopped\|CRASH\|time limit" build/drive/$1.txt && break; done; sleep 0.3
grep -v "open game\|suspended\|is called\|: none$\|not known\|frame [0-9]* *,\|frame " build/drive/$1.txt | tail -${3:-8} | cut -c1-900
