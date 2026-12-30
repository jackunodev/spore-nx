#!/bin/bash
# Build the runtime and link it with the translated code.
# usage: [TAG=name] build.sh emu | nx | test
#   emu   build/boot.elf for tools/emu.py          test  build/test.elf, the same with runtime/test.c
#   nx    build/SporeNX.nro
# TAG keeps the runtime objects and the result apart (build/rt_NAME, build/boot_NAME.elf), so several builds can run at once.
# WITHOUT="file ..." leaves out runtime files, for example ones somebody else is working on.
set -e
cd "$(dirname "$0")"
. ./devkit.sh; B=$D/devkitA64/bin
export DEVKITPRO=$D
T=${TAG:+_$TAG}; R=build/rt_$1$T; mkdir -p $R
F="-c -O2 -std=gnu11 -Wall -Wno-restrict -Wno-format-truncation -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE -fno-strict-aliasing -ffp-contract=off -Iruntime -Ithird_party/vkd3d/vkd3d-2.1/include -I$D/portlibs/switch/include"
[ "$1" = nx ] && host=host_nx || host=host_emu
[ "$1" = test ] && extra=test && out=test || out=boot
.venv/Scripts/python tools/compile.py $B build/c build/obj ${JOBS:-9}
files="$extra $host"
for f in runtime/*.c; do f=$(basename $f .c); case " host_emu host_nx host_pc test $WITHOUT " in *" $f "*) ;; *) files="$files $f";; esac; done
pids=()
for f in $files; do
    $B/aarch64-none-elf-gcc.exe $F $([ $host = host_nx ] && echo "-D__SWITCH__ -DLOADING_SCREEN -I$D/libnx/include") $([ $host = host_emu ] && echo -DEMU) $EXTRA_CFLAGS runtime/$f.c -o $R/$f.o & pids+=($!)
done
for p in "${pids[@]}"; do wait $p; done
{ ls build/obj/*.o; for f in $files; do echo $R/$f.o; done; } > $R/objects.txt
if [ "$1" = nx ]; then
    $B/aarch64-none-elf-gcc.exe -specs=$D/libnx/switch.specs -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE \
        -Wl,--wrap=f_00f489e0,--wrap=f_00600370,--wrap=f_005171b0,--wrap=st_init_limits,--wrap=st_get_program_binary_driver_sha1 @$R/objects.txt third_party/build/libvkd3d_arm64.a $EXTRA_LIBS -L$D/libnx/lib -L$D/portlibs/switch/lib -lEGL -lglapi -ldrm_nouveau -lnx -lstdc++ -lm -o build/sporeport$T.elf
    # the PC emulator allows this register, the console does not
    ! $B/aarch64-none-elf-objdump.exe -d --no-show-raw-insn build/sporeport$T.elf | grep -m3 cntvct_el0 || { echo "error: cntvct_el0 is read"; exit 1; }
    $D/tools/bin/nacptool.exe --create SporeNX sporeport 0.2.0 $R/app.nacp
    $D/tools/bin/elf2nro.exe build/sporeport$T.elf build/SporeNX$T.nro --nacp=$R/app.nacp --icon=icons/galaxy_c.jpg
else
    $B/aarch64-none-elf-gcc.exe -nostartfiles -static -Wl,-Ttext-segment=0x200000000,-e,emu_start,--wrap=f_00f489e0,--wrap=f_00600370,--wrap=f_005171b0,--no-warn-rwx-segments \
        @$R/objects.txt third_party/build/libvkd3d_arm64.a $EXTRA_LIBS -lm -lc -lgcc -o build/$out$T.elf
fi
