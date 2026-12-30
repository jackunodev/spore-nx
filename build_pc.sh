#!/bin/bash
# Build the port for this PC: build/spore.exe (or build/spore_NAME.exe with TAG=NAME). WITHOUT and EXTRA_LIBS as in build.sh.
set -e
cd "$(dirname "$0")"
B=$(ls -d third_party/llvm-mingw/*/bin); T=${TAG:+_$TAG}; R=build/rt_pc$T; mkdir -p $R
F="-c -O2 -g1 -std=gnu11 -Wall -Wno-format-truncation -Wno-unknown-warning-option -msse4.2 -DAPIENTRY= -fno-strict-aliasing -ffp-contract=off -Iruntime -Ithird_party/vkd3d/vkd3d-2.1/include -isystem build/gl_include"
. ./devkit.sh; mkdir -p build/gl_include/GL build/gl_include/KHR
cp -u $D/portlibs/switch/include/GL/glcorearb.h build/gl_include/GL/; cp -u $D/portlibs/switch/include/KHR/khrplatform.h build/gl_include/KHR/
.venv/Scripts/python tools/compile.py $B build/c build/obj_pc ${JOBS:-9}
files=host_pc
for f in runtime/*.c; do f=$(basename $f .c); case " host_emu host_nx host_pc test $WITHOUT " in *" $f "*) ;; *) files="$files $f";; esac; done
pids=()
for f in $files; do $B/clang.exe $F $([ $f = host_pc ] && echo -UAPIENTRY) $EXTRA_CFLAGS runtime/$f.c -o $R/$f.o & pids+=($!); done
for p in "${pids[@]}"; do wait $p; done
{ ls build/obj_pc/*.o; for f in $files; do echo $R/$f.o; done; } > $R/objects.txt
$B/clang.exe -Wl,--wrap=f_00f489e0,--wrap=f_00600370,--wrap=f_005171b0 @$R/objects.txt third_party/build/libvkd3d_pc.a $EXTRA_LIBS -lgdi32 -luser32 -lwinmm -lole32 -o build/spore$T.exe
$B/llvm-nm.exe -n build/spore$T.exe | grep -iE " t " > build/spore$T.sym
