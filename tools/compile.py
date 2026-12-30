"""Compile changed C files in parallel. usage: compile.py compiler_bin src_dir obj_dir [workers] [opt]
The compiler is devkitA64 (Switch and emulator) or llvm-mingw (PC)."""
import concurrent.futures as cf, glob, os, subprocess, sys, time

ARM = '-march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE -foptimize-sibling-calls'.split()
PC = '-msse4.2 -include clang_shuffle.h'.split()
FLAGS = ('-std=gnu11 -w -ffp-contract=off -fno-strict-aliasing '
         '-fno-asynchronous-unwind-tables -ffunction-sections -Iruntime').split()

FAST = {'part203.c'}         # the film decoder is worth more optimization


def main():
    gcc, src, obj, flags = sys.argv[1] + '/aarch64-none-elf-gcc.exe', sys.argv[2], sys.argv[3], ARM + FLAGS
    if not os.path.exists(gcc):
        gcc, flags = os.path.abspath(sys.argv[1] + '/clang.exe'), PC + FLAGS
    n = int(sys.argv[4]) if len(sys.argv) > 4 else max(1, os.cpu_count() - 3)
    opt = sys.argv[5] if len(sys.argv) > 5 else '-O1'
    os.makedirs(obj, exist_ok=True)
    dep = max(os.path.getmtime(f) for f in ('runtime/guest.h', 'runtime/guest_neon.h'))
    todo = []
    for c in glob.glob(src + '/*.c'):
        o = obj + '/' + os.path.basename(c)[:-2] + '.o'
        if not os.path.exists(o) or os.path.getmtime(o) < max(dep, os.path.getmtime(c)):
            todo.append((os.path.getsize(c), c, o))
    t0, bad = time.time(), 0

    def one(t):
        r = subprocess.run([gcc, '-c', '-O2' if os.path.basename(t[1]) in FAST else opt, *flags, t[1], '-o', t[2] + '.tmp'], capture_output=True, text=True)
        if not r.returncode:
            os.replace(t[2] + '.tmp', t[2])
        return t[1], r
    with cf.ThreadPoolExecutor(n) as p:
        for c, r in p.map(one, sorted(todo, reverse=True)):
            if r.returncode:
                bad += 1
                if bad < 6:
                    print(c, r.stderr[:1200])
    print('compiled %d files, %d failed, %.0fs' % (len(todo), bad, time.time() - t0))
    return bad > 0


if __name__ == '__main__':
    sys.exit(main())
