#!/bin/bash
# Link the PC version with another copy of a runtime file: dbg.sh FILE.c  -> build/spore_dbg.exe
cd "$(dirname "$0")"; B=$(ls -d third_party/llvm-mingw/*/bin); n=$(basename $1 .c); mkdir -p build/rt_pc_dbg
$B/clang.exe -c -O2 -g1 -std=gnu11 -Wall -Wno-format -Wno-format-truncation -msse4.2 -DAPIENTRY= -fno-strict-aliasing -ffp-contract=off -Iruntime -Ithird_party/vkd3d/vkd3d-2.1/include -isystem build/gl_include $1 -o build/rt_pc_dbg/$n.o || exit 1
sed "s#build/rt_pc/$n.o#build/rt_pc_dbg/$n.o#" build/rt_pc/objects.txt > build/rt_pc_dbg/objects.txt
$B/clang.exe -Wl,--wrap=f_00f489e0,--wrap=f_00600370,--wrap=f_005171b0 @build/rt_pc_dbg/objects.txt third_party/build/libvkd3d_pc.a -lgdi32 -luser32 -lwinmm -lole32 -o build/spore_dbg.exe && $B/llvm-nm.exe -n build/spore_dbg.exe | grep -iE " t " > build/spore_dbg.sym
