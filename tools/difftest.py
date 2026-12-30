"""Differential test: run original x86 functions and their translations, compiled for the Switch's
ARM64 CPU, from identical random states and compare registers and every byte written.

usage: difftest.py exe analysis.json survey.json devkitA64/bin work_dir [functions] [seed] [workers]
"""
import collections, json, multiprocessing as mp, os, random, struct, subprocess, sys, time
from pe import PE
from lift import Lifter

HEAP, STACK, SIZE, STOP = 0x20000000, 0x30000000, 0x40000, 0x0f000000
G, CPU, HSTACK = 1 << 32, 3 << 32, (3 << 32) + 0x100000
REGS = ['eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi']
O_FS, O_TOP, O_SW, O_CW, O_MX, O_TRAP, O_MEM, O_ST, O_MM, O_XMM = 32, 36, 40, 44, 48, 52, 56, 64, 128, 192
STATES, MAX_INSNS = 4, 20000


def closure(refs, a, limit=40):
    seen, st = {a}, [a]
    while st:
        x = st.pop()
        if x not in refs:
            return None
        for y in refs[x]:
            if y not in seen:
                seen.add(y); st.append(y)
                if len(seen) > limit:
                    return None
    return seen


def elf(path):
    d = open(path, 'rb').read()
    ph, n = struct.unpack_from('<Q', d, 32)[0], struct.unpack_from('<H', d, 56)[0]
    for k in range(n):
        t, _, off, va, _, fs, ms, _ = struct.unpack_from('<IIQQQQQQ', d, ph + 56 * k)
        if t == 1:
            yield va, d[off:off + fs], ms


def near(a, b):
    """same float up to the last bits, or both NaN"""
    x, y = struct.unpack('<f', struct.pack('<I', a))[0], struct.unpack('<f', struct.pack('<I', b))[0]
    return (x != x and y != y) or abs(a - b) <= 2 or abs(x - y) <= 1e-6 * max(abs(x), abs(y))


def shard(args):
    import unicorn as U, unicorn.x86_const as X, unicorn.arm64_const as A
    exe, js, sv, bin_, out, tests, k, seed = args
    J, refs = json.load(open(js)), json.load(open(sv))['refs']
    pe = PE(exe)
    L = Lifter(pe, {int(x, 16) for x in J['functions']}, {int(a, 16): c for a, c in J['tables'].items()})
    need = sorted(set().union(*(closure(refs, t) for t in tests)))
    c, e = '%s/t%02d.c' % (out, k), '%s/t%02d.elf' % (out, k)
    with open(c, 'w') as f:
        f.write('#include "guest.h"\n' + ''.join('void f_%08x(Cpu *c);\n' % int(x, 16) for x in need))
        for x in need:
            f.write(L.function(int(x, 16))[0])
        f.write('static const struct { uint32_t a; void (*f)(Cpu *); } T[] = {%s};\n' % ','.join('{0x%s, f_%08x}' % (x, int(x, 16)) for x in need))
        f.write('void rt_call(Cpu *c, uint32_t t) { for (unsigned i = 0; i < sizeof T / sizeof *T; i++) if (T[i].a == t) { T[i].f(c); return; } c->trap = 1; __builtin_trap(); }\n'
                'void rt_trap(Cpu *c, uint32_t at, const char *w) { c->trap = 2; __builtin_trap(); }\n')
    r = subprocess.run([bin_ + '/aarch64-none-elf-gcc.exe', '-O1', '-std=gnu11', '-mcpu=cortex-a57', '-w', '-ffp-contract=off', '-fno-strict-aliasing',
                        '-Iruntime', '-nostartfiles', '-Wl,-Ttext-segment=0x200000000,-e,0,--no-warn-rwx-segments', c, '-o', e, '-lm', '-lc', '-lgcc'], capture_output=True, text=True)
    if r.returncode:
        return dict(build=r.stderr[:3000])
    nm = subprocess.run([bin_ + '/aarch64-none-elf-nm.exe', e], capture_output=True, text=True).stdout
    sym = {l.split()[2]: int(l.split()[0], 16) for l in nm.splitlines() if ' f_' in l}

    x = U.Uc(U.UC_ARCH_X86, U.UC_MODE_32)
    a = U.Uc(U.UC_ARCH_ARM64, U.UC_MODE_ARM)
    a.reg_write(A.UC_ARM64_REG_CPACR_EL1, 3 << 20)
    isize = (pe.image_size + 0xfff) & ~0xfff
    rng = random.Random(seed * 1000 + k)

    def word():
        t = rng.random()
        if t < .5:
            return HEAP + SIZE // 4 + 16 * rng.randrange(SIZE // 32)
        if t < .75:
            return rng.randrange(12)
        if t < .95:
            return struct.unpack('<I', struct.pack('<f', rng.choice([0, 1, -1, .5, rng.uniform(-100, 100), rng.uniform(-1, 1)])))[0]
        return rng.getrandbits(32)

    heap = struct.pack('<%dI' % (SIZE // 4), *(word() for _ in range(SIZE // 4)))
    stack = struct.pack('<%dI' % (SIZE // 4), *(word() for _ in range(SIZE // 4)))
    # only the image is executable, so calls through bad pointers fault at once
    regions = [(0, bytes(0x10000)), (pe.base, bytes(pe.image).ljust(isize, b'\0')), (STOP, bytes(0x1000)), (HEAP, heap), (STACK, stack)]
    for uc, base in ((x, 0), (a, G)):
        for va, data in regions:
            uc.mem_map(base + va, len(data), U.UC_PROT_ALL if va == pe.base else U.UC_PROT_READ | U.UC_PROT_WRITE); uc.mem_write(base + va, data)
    for va, data, ms in elf(e):
        lo = va & ~0xfff
        hi = (va + ms + 0xfff) & ~0xfff
        try:
            a.mem_map(lo, hi - lo)
        except U.UcError:
            a.mem_map(lo + 0x1000, hi - lo - 0x1000)
        a.mem_write(va, data)
    a.mem_map(CPU, 0x200000); a.mem_map(4 << 32, 0x1000)
    x.reg_write(X.UC_X86_REG_CR4, x.reg_read(X.UC_X86_REG_CR4) | 0x600)
    wx, wa = {}, {}
    x.hook_add(U.UC_HOOK_MEM_WRITE, lambda uc, t, ad, n, v, u: wx.update((ad + j, 1) for j in range(n)))
    a.hook_add(U.UC_HOOK_MEM_WRITE, lambda uc, t, ad, n, v, u: wa.update((ad - G + j, 1) for j in range(n)), begin=G, end=2 * G - 1)
    orig = lambda ad: next(d[ad - va:ad - va + 4] for va, d in regions if va <= ad < va + len(d))
    GR = [getattr(X, 'UC_X86_REG_' + r.upper()) for r in REGS]
    XR = [getattr(X, 'UC_X86_REG_XMM%d' % j) for j in range(8)]
    res, detail = {}, {}
    for t in tests:
        t = int(t, 16)
        out_, why = [], ''
        for _ in range(STATES):
            wx.clear(); wa.clear()
            regs = [word() for _ in REGS]
            for j in (1, 6, 7):
                regs[j] = HEAP + SIZE // 4 + 16 * rng.randrange(SIZE // 32)
            regs[4] = STACK + SIZE // 2
            xm = [struct.pack('<4f', *(rng.uniform(-50, 50) for _ in range(4))) for _ in range(8)]
            for r, v in zip(GR, regs):
                x.reg_write(r, v)
            for r, v in zip(XR, xm):
                x.reg_write(r, int.from_bytes(v, 'little'))
            x.reg_write(X.UC_X86_REG_FPCW, 0x27f); x.reg_write(X.UC_X86_REG_FPSW, 0); x.reg_write(X.UC_X86_REG_FPTAG, 0xffff)
            x.reg_write(X.UC_X86_REG_EFLAGS, 2)
            for uc, base in ((x, 0), (a, G)):
                uc.mem_write(base + regs[4], struct.pack('<I', STOP))
            try:
                x.emu_start(t, STOP, count=MAX_INSNS)
                ok = x.reg_read(X.UC_X86_REG_EIP) == STOP
                st = 'ran' if ok else 'long'
            except U.UcError:
                st = 'fault'
            if st == 'ran':
                a.mem_write(CPU, struct.pack('<8I6I', *regs, 0, 0, 0, 0x27f, 0x1f80, 0) + struct.pack('<Q', G) + bytes(128) + b''.join(xm) + bytes(16))
                a.reg_write(A.UC_ARM64_REG_X0, CPU); a.reg_write(A.UC_ARM64_REG_SP, HSTACK + 0x80000); a.reg_write(A.UC_ARM64_REG_LR, 4 << 32)
                try:
                    a.emu_start(sym['f_%08x' % t], 4 << 32, count=40 * MAX_INSNS)
                    err = '' if a.reg_read(A.UC_ARM64_REG_PC) == 4 << 32 else 'translation does not return'
                except U.UcError as ex:
                    err = 'translation: %s' % ex
                s = bytes(a.mem_read(CPU, 320))
                if err and struct.unpack_from('<I', s, O_TRAP)[0] == 1:
                    st = 'indirect'
                elif err:
                    st, why = 'FAIL', '%s, trap %d, pc %x, far %x' % (err, struct.unpack_from('<I', s, O_TRAP)[0], a.reg_read(A.UC_ARM64_REG_PC), a.reg_read(A.UC_ARM64_REG_FAR_EL1))
                else:
                    st = 'exact'
                    bad = []
                    for r, u, v in zip(REGS, GR, struct.unpack_from('<8I', s)):
                        w = x.reg_read(u)
                        if w != v:
                            bad.append((r, w, v))
                    for ad in sorted({q & ~3 for q in wx} | {q & ~3 for q in wa}):
                        w, v = (struct.unpack('<I', uc.mem_read(b + ad, 4))[0] for uc, b in ((x, 0), (a, G)))
                        if w != v:
                            bad.append(('[%x]' % ad, w, v))
                    for j, u in enumerate(XR):
                        w, v = x.reg_read(u).to_bytes(16, 'little'), s[O_XMM + 16 * j:O_XMM + 16 * j + 16]
                        bad += [('xmm%d.%d' % (j, q), *p) for q, p in enumerate(zip(struct.unpack('<4I', w), struct.unpack('<4I', v))) if p[0] != p[1]]
                    top = x.reg_read(X.UC_X86_REG_FPSW) >> 11 & 7
                    if top != struct.unpack_from('<I', s, O_TOP)[0]:
                        bad.append(('x87 top', top, struct.unpack_from('<I', s, O_TOP)[0])); why = 'x87 depth'
                    elif top:
                        mant, exp = x.reg_read(X.UC_X86_REG_FP0 + top)
                        w = 0. if not mant else float('nan') if exp & 0x7fff == 0x7fff else (-1 if exp >> 15 else 1) * mant * 2. ** max((exp & 0x7fff) - 16446, -1074)
                        v = struct.unpack_from('<d', s, O_ST + 8 * top)[0]
                        if w == w and abs(v) != float('inf') and abs(w - v) > 1e-9 * max(abs(w), abs(v)):
                            bad.append(('st0', w, v)); why = 'st0'
                        elif w == w and w != v:
                            st = 'near'
                    if bad:
                        hard = [b for b in bad if not isinstance(b[1], int) or b[0] in REGS or b[0] == 'x87 top' or not near(b[1], b[2])]
                        st = 'FAIL' if hard else 'near'
                        if hard:
                            why = ' '.join('%s=%s/%s' % (n, *(hex(z) if isinstance(z, int) else z for z in (p, q))) for n, p, q in hard[:4])
            for ad in {q & ~3 for q in list(wx) + list(wa)} | {regs[4]}:
                try:
                    d = orig(ad)
                except StopIteration:
                    continue
                x.mem_write(ad, d); a.mem_write(G + ad, d)
            out_.append(st)
            if st == 'FAIL':
                break
        for s_ in ('FAIL', 'near', 'exact', 'indirect', 'long', 'fault'):
            if s_ in out_:
                res['%x' % t] = s_
                break
        if why and 'FAIL' in out_:
            detail['%x' % t] = why
    return dict(res=res, detail=detail)


if __name__ == '__main__':
    exe, js, sv, bin_, out = sys.argv[1:6]
    count, seed, n = [int(v) for v in sys.argv[6:9]] + [2000, 1, 9][len(sys.argv) - 6:]
    os.makedirs(out, exist_ok=True)
    t0, refs = time.time(), json.load(open(sv))['refs']
    F = sorted(refs)
    random.Random(seed).shuffle(F)
    tests = []
    clock = set(json.load(open(sv))['clock'])
    for a in F:
        cl = closure(refs, a)
        if cl and not cl & clock:
            tests.append(a)
            if len(tests) == count:
                break
    with mp.Pool(n) as p:
        R = p.map(shard, [(exe, js, sv, bin_, out, tests[k::n], k, seed) for k in range(n)])
    for r in R:
        if 'build' in r:
            print('BUILD FAILED\n' + r['build'])
    res = {k: v for r in R for k, v in r.get('res', {}).items()}
    det = {k: v for r in R for k, v in r.get('detail', {}).items()}
    json.dump(dict(results=res, detail=det), open(out + '/results.json', 'w'), indent=1)
    print('%d functions, seed %d, %.0fs: %s' % (len(res), seed, time.time() - t0, dict(collections.Counter(res.values()))))
    for k in list(det)[:25]:
        print('  %s %s' % (k, det[k]))
