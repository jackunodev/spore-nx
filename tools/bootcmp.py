"""Check the start-up: run the original x86 code up to WinMain, with every imported function served by
the port's own runtime, and compare the game's memory with a run of the translated code.
usage: bootcmp.py boot.elf image.bin"""
import ctypes, json, multiprocessing as mp, struct, sys, time
import unicorn as U, unicorn.arm64_const as A, unicorn.x86_const as X
from emu import load, G, STACK, END
SIZE, WINMAIN, ENTRY, THUNKS = 512 << 20, 0xf489e0, 0x11e11e1, 0x20000
R = [getattr(X, 'UC_X86_REG_' + r) for r in 'EAX ECX EDX EBX ESP EBP ESI EDI'.split()]
XM = [getattr(X, 'UC_X86_REG_XMM%d' % k) for k in range(8)]
IMAGE = (0x400000, 0x1d10000)


class Arm:
    def __init__(self, elf, image):
        segs, syms = load(elf)
        self.sym = {n: v for v, n in syms}
        self.buf = ctypes.create_string_buffer(SIZE + 0x1000)
        self.ptr = (ctypes.addressof(self.buf) + 0xfff) & ~0xfff
        uc = self.uc = U.Uc(U.UC_ARCH_ARM64, U.UC_MODE_ARM)
        uc.reg_write(A.UC_ARM64_REG_CPACR_EL1, 3 << 20)
        lo = min(s[0] for s in segs) & ~0xfff
        uc.mem_map(lo, (max(s[0] + s[2] for s in segs) + 0xfff & ~0xfff) - lo)
        for va, data, _ in segs:
            uc.mem_write(va, data)
        uc.mem_map_ptr(G, SIZE, U.UC_PROT_ALL, self.ptr)
        uc.mem_write(G + IMAGE[0], open(image, 'rb').read())
        uc.mem_map(STACK, 0x2000000); uc.mem_map(END, 0x1000)
        uc.hook_add(U.UC_HOOK_INTR, self.svc)
        self.code, self.log, self.t = None, [], 0
        self.call('emu_init')
        # time stamp reads (mrs xN, cntpct_el0) get the same fake clock as the original's rdtsc
        for va, data, _ in segs:
            w = memoryview(data[:len(data) & ~3]).cast('I')
            for k in [k for k, v in enumerate(w) if v & ~31 == 0xd53be020]:
                uc.hook_add(U.UC_HOOK_CODE, self.mrs, w[k] & 31, begin=va + 4 * k, end=va + 4 * k)

    def tsc(self):
        self.t += 1000
        return 3 * self.t

    def mrs(self, uc, ad, size, reg):
        uc.reg_write(A.UC_ARM64_REG_X0 + reg if reg < 29 else A.UC_ARM64_REG_X29 + reg - 29, self.tsc())
        uc.reg_write(A.UC_ARM64_REG_PC, ad + 4)

    def svc(self, uc, n, _):
        k, a = uc.reg_read(A.UC_ARM64_REG_X8), uc.reg_read(A.UC_ARM64_REG_X0)
        if n != 2 or k == 2:
            self.code = a if n == 2 else 'exception %d' % n
            uc.emu_stop()
        elif k == 1:
            self.log.append(bytes(uc.mem_read(a, 200)).split(b'\0')[0].decode('latin1'))
        elif k == 6:                        # wait: free the lock, move the clock to the deadline
            uc.mem_write(a, bytes(4))
            self.t = max(self.t, uc.reg_read(A.UC_ARM64_REG_X1))
        else:
            self.t += 10 ** 6              # a clock that is the same in both runs
            uc.reg_write(A.UC_ARM64_REG_X0, self.t if k == 3 else 1700000000)

    def call(self, name, *args):
        for k, v in enumerate(args):
            self.uc.reg_write(A.UC_ARM64_REG_X0 + k, v)
        self.uc.reg_write(A.UC_ARM64_REG_SP, STACK + 0x1fff000)
        self.uc.reg_write(A.UC_ARM64_REG_LR, END)
        self.uc.emu_start(self.sym[name], END)
        return self.uc.reg_read(A.UC_ARM64_REG_X0)

    def dump(self):
        return bytes(self.uc.mem_read(G, SIZE))


def translated(elf, image):
    a = Arm(elf, image)
    a.call('rt_init', G, SIZE, IMAGE_SIZE); a.call('rt_stop_at_winmain'); a.call('rt_boot')
    return a.dump(), a.code, a.log[-1]


def original(elf, image):
    a = Arm(elf, image)
    a.call('rt_init', G, SIZE, IMAGE_SIZE)
    c = a.call('rt_prepare')
    x = U.Uc(U.UC_ARCH_X86, U.UC_MODE_32)
    x.mem_map_ptr(0, SIZE, U.UC_PROT_ALL, a.ptr)
    x.reg_write(X.UC_X86_REG_CR4, x.reg_read(X.UC_X86_REG_CR4) | 0x600)
    # fs: a flat data segment based at the TIB
    regs = struct.unpack('<8I6I', a.uc.mem_read(c, 56))
    gdt = 0x18000
    fs = regs[8]
    desc = 0xffff | (fs & 0xffffff) << 16 | 0x93 << 40 | 0xcf << 48 | (fs >> 24) << 56
    flat = lambda t: 0xffff | t << 40 | 0xcf << 48
    x.mem_write(gdt, struct.pack('<4Q', 0, flat(0x9b), flat(0x93), desc))
    x.reg_write(X.UC_X86_REG_GDTR, (0, gdt, 31, 0))
    for r, v in ((X.UC_X86_REG_CS, 8), (X.UC_X86_REG_DS, 16), (X.UC_X86_REG_ES, 16), (X.UC_X86_REG_SS, 16), (X.UC_X86_REG_FS, 24)):
        x.reg_write(r, v)
    for r, v in zip(R, regs):
        x.reg_write(r, v)
    x.reg_write(X.UC_X86_REG_FPCW, 0x27f)
    imports = {}
    from pe import PE, EXE
    pe = PE(EXE)
    for k, (iat, n) in enumerate(sorted(pe.imports.items())):
        imports[THUNKS + 16 * k] = n
    used, loop = {}, []

    def step(x, ad, size, _):           # next initialiser; each returns to guest address 0
        esp, ret, todo = loop[-1]
        if todo:
            x.mem_write(esp - 4, bytes(4)); x.reg_write(R[4], esp - 4)
            x.reg_write(X.UC_X86_REG_EIP, todo.pop(0))
        else:
            loop.pop()
            x.reg_write(R[0], 0); x.reg_write(R[4], esp + 4); x.reg_write(X.UC_X86_REG_EIP, ret)

    x.hook_add(U.UC_HOOK_CODE, step, begin=0, end=0)

    def native(x, ad, size, _):
        if ad not in imports:
            return
        used[imports[ad]] = used.get(imports[ad], 0) + 1
        if imports[ad].split('!')[1] in ('_initterm', '_initterm_e'):
            # calls back into the game: done here, exactly like the runtime's rt_callback
            esp = x.reg_read(R[4])
            ret, lo, hi = struct.unpack('<3I', x.mem_read(esp, 12))
            loop.append([esp, ret, [f for f in struct.unpack('<%dI' % ((hi - lo) // 4), x.mem_read(lo, hi - lo)) if f]])
            return step(x, 0, 0, 0)
        g = [x.reg_read(r) for r in R]
        sw = x.reg_read(X.UC_X86_REG_FPSW)
        top = sw >> 11 & 7
        st = []
        for k in range(8):
            m, e = x.reg_read(X.UC_X86_REG_FP0 + k)
            st.append((-1 if e >> 15 else 1) * m * 2. ** ((e & 0x7fff) - 16446) if m and 15000 < (e & 0x7fff) < 17300 else 0.)
        a.uc.mem_write(c, struct.pack('<8I', *g))
        a.uc.mem_write(c + 36, struct.pack('<3I', top, sw & 0x4700, x.reg_read(X.UC_X86_REG_FPCW)))
        a.uc.mem_write(c + 64, struct.pack('<8d', *st))
        a.call('rt_call', c, ad)
        if a.code is not None:
            x.emu_stop()
            return
        s = bytes(a.uc.mem_read(c, 128))
        for r, v in zip(R, struct.unpack_from('<8I', s)):
            x.reg_write(r, v)
        nt = struct.unpack_from('<I', s, 36)[0]
        if nt != top or '_CI' in imports[ad]:
            import math
            x.reg_write(X.UC_X86_REG_FPSW, (sw & ~0x3800) | nt << 11)
            v = struct.unpack_from('<d', s, 64 + 8 * nt)[0]
            f, e = math.frexp(abs(v))
            x.reg_write(X.UC_X86_REG_FP0 + nt, (int(f * 2 ** 64), (e + 16382 if v else 0) | (0x8000 if v < 0 else 0)))
        x.reg_write(X.UC_X86_REG_EIP, struct.unpack('<I', a.uc.mem_read(G + g[4], 4))[0])
    x.hook_add(U.UC_HOOK_CODE, native, begin=THUNKS, end=THUNKS + 16 * len(imports))

    def rdtsc(x, ad, size, _):
        v = a.tsc()
        x.reg_write(R[0], v & 0xffffffff); x.reg_write(R[2], v >> 32); x.reg_write(X.UC_X86_REG_EIP, ad + 2)
    from lift import Lifter
    J = json.load(open('build/analysis.json'))
    L = Lifter(pe, {int(f, 16) for f in J['functions']}, {int(f, 16): n for f, n in J['tables'].items()})
    for ad in {i.address for f in json.load(open('build/c/survey.json'))['clock'] for i in L.cfg(int(f, 16))[0].values() if i.mnemonic == 'rdtsc'}:
        x.hook_add(U.UC_HOOK_CODE, rdtsc, begin=ad, end=ad)
    esp = regs[4] - 4
    x.mem_write(esp, bytes(4)); x.reg_write(R[4], esp)
    try:
        x.emu_start(ENTRY, WINMAIN, timeout=90 * 10 ** 6)
        why = 'eip %x' % x.reg_read(X.UC_X86_REG_EIP)
    except U.UcError as e:
        why = '%s at %x' % (e, x.reg_read(X.UC_X86_REG_EIP))
    return a.dump(), why, 'imports used: ' + ', '.join('%s %d' % (n.split('!')[1], v) for n, v in sorted(used.items(), key=lambda t: -t[1])[:12])


def run(k):
    return (translated, original)[k](*sys.argv[1:3])


IMAGE_SIZE = 26275840

if __name__ == '__main__':
    import numpy as np
    t0 = time.time()
    with mp.Pool(2) as p:
        (m1, s1, l1), (m2, s2, l2) = p.map(run, range(2))
    print('translated: %s, %s\noriginal:   %s, %s\n%.0fs' % (s1, l1, s2, l2, time.time() - t0))
    w1, w2 = (np.frombuffer(m, '<u4') for m in (m1, m2))
    for name, lo, hi in (('image data', 0x13cc000, IMAGE[1]), ('heap', IMAGE[1], SIZE)):
        a, b = w1[lo // 4:hi // 4], w2[lo // 4:hi // 4]
        d = np.nonzero(a != b)[0]
        print('%s: %d words non-zero, %d differ' % (name, np.count_nonzero(a | b), len(d)))
        for k in d[:40]:
            print('   %x: translated %08x original %08x' % (lo + 4 * k, a[k], b[k]))
