#!/bin/bash
# Check the Switch's file code (runtime/files_nx.c) on this PC, with a card in memory instead of the real one. 15 seconds.
cd "$(dirname "$0")/.."; B=$(ls -d third_party/llvm-mingw/*/bin); mkdir -p build/filetest
$B/clang.exe -O1 -g -D__SWITCH__ -Itools/filetest -Iruntime -msse4.2 -std=gnu11 -Wno-everything "-Daligned_alloc(a,n)=_aligned_malloc(n,a)" tools/filetest/test.c runtime/files_nx.c -lpthread -o build/filetest/test.exe && build/filetest/test.exe
