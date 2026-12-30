"""Run the ARM64 build in an emulator on the PC, with threads and files.
usage: emu.py boot.elf image.bin [timeout_s] [guest_MB]
Files: game/ is the installed copy (read only), user/ is build/user."""
import bisect, ctypes, os, random, struct, sys, time
import unicorn as U, unicorn.arm64_const as A

G, STACK, END = 1 << 32, 3 << 32, 4 << 32
GAME, USER = os.environ.get('SPORE_DIR', 'C:/Games/SPORE'), os.environ.get('SPORE_USER', 'build/user')
SEED = int(os.environ.get('EMU_SEED', 1))              # thread switches happen after random numbers of calls
X = [getattr(A, 'UC_ARM64_REG_X%d' % k) for k in range(9)]
M64 = (1 << 64) - 1


def load(path):
    d = open(path, 'rb').read()
    ph, sh = struct.unpack_from('<QQ', d, 32)
    pn, _, sn = struct.unpack_from('<HHH', d, 56)
    segs = []
    for k in range(pn):
        t, _, off, va, _, fs, ms, _ = struct.unpack_from('<IIQQQQQQ', d, ph + 56 * k)
        if t == 1:
            segs.append((va, d[off:off + fs], ms))
    S = [struct.unpack_from('<IIQQQQIIQQ', d, sh + 64 * k) for k in range(sn)]
    syms = []
    for s in S:
        if s[1] == 2:
            so = S[s[6]][4]
            for o in range(s[4], s[4] + s[5], 24):
                n, info, _, _, v, _ = struct.unpack_from('<IBBHQQ', d, o)
                if info & 15 == 2:
                    syms.append((v, d[so + n:d.index(b'\0', so + n)].decode()))
    return segs, sorted(syms)


class Files:
    """Host files. Everything outside build/user is opened for reading only."""
    def __init__(self):
        self.open_, self.dirs, self.next = {}, {}, 1
        os.makedirs(USER, exist_ok=True)

    def path(self, p, write=False):
        root, _, rest = p.partition('/')
        base = os.path.realpath({'game': GAME, 'user': USER}[root])
        full = os.path.normpath(os.path.join(base, rest))
        if full != base and not full.startswith(base + os.sep):
            raise OSError('outside ' + base)
        if write and root != 'user':
            raise OSError('write to the game folder refused: ' + p)
        return full

    def add(self, table, x):
        self.next += 1
        table[self.next] = x
        return self.next

    @staticmethod
    def stat(p):
        s = os.stat(p)
        d = os.path.isdir(p)
        return struct.pack('<IIQQ', d, 0, 0 if d else s.st_size, int(s.st_mtime))

    def call(self, uc, k, a, b, c, d):
        s = lambda p: cstr(uc, p, 'utf-8')
        if k == 20:
            p = self.path(s(a), b & 1)
            mode = 'rb' if not b & 1 else 'w+b' if b & 4 or (b & 2 and not os.path.exists(p)) else 'r+b'
            return self.add(self.open_, open(p, mode, buffering=0))
        if k == 21:
            self.open_.pop(a).close()
        elif k == 22:
            f = self.open_[a]
            f.seek(d)
            data = f.read(c)
            uc.mem_write(b, data)
            return len(data)
        elif k == 23:
            f = self.open_[a]
            f.seek(d)
            return f.write(bytes(uc.mem_read(b, c)))
        elif k == 24:
            return os.fstat(self.open_[a].fileno()).st_size
        elif k == 25:
            self.open_[a].truncate(b)
        elif k == 26:
            uc.mem_write(b, self.stat(self.path(s(a))))
        elif k == 27:
            os.mkdir(self.path(s(a), True))
        elif k == 28:
            p = self.path(s(a), True)
            os.rmdir(p) if os.path.isdir(p) else os.remove(p)
        elif k == 29:
            os.rename(self.path(s(a), True), self.path(s(b), True))
        elif k == 30:
            p = self.path(s(a))
            return self.add(self.dirs, (p, iter(os.listdir(p))))
        elif k == 31:
            p, it = self.dirs[a]
            for n in it:
                e = n.encode()
                if len(e) < 512:
                    uc.mem_write(b, e + b'\0')
                    uc.mem_write(c, self.stat(os.path.join(p, n)))
                    return 1
        elif k == 32:
            self.dirs.pop(a)
        return 0


def cstr(uc, a, enc):
    s = b''
    while b'\0' not in s:
        s += bytes(uc.mem_read(a + len(s), 64 - (a + len(s)) % 64))
    return s.split(b'\0')[0].decode(enc, 'replace')


class Thread:
    def __init__(self, n, ctx, top):
        self.n, self.ctx, self.top, self.wait, self.waiting = n, ctx, top, 0, False


class Emulator:
    def __init__(self, elf, image, size=512 << 20):
        self.segs, self.syms = load(elf)
        self.sym = {n: v for v, n in self.syms}
        self.addr = [s[0] for s in self.syms]
        self.size, self.files = size, Files()
        uc = self.uc = U.Uc(U.UC_ARCH_ARM64, U.UC_MODE_ARM)
        uc.reg_write(A.UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.lo = min(s[0] for s in self.segs) & ~0xfff
        self.hi = max(s[0] + s[2] for s in self.segs) + 0xfff & ~0xfff
        self.blocks = []                                # (address, size, host address), so a driver can use the memory directly
        self.map(self.lo, self.hi - self.lo)
        for va, data, _ in self.segs:
            uc.mem_write(va, data)
        self.map(G, size, U.UC_PROT_READ | U.UC_PROT_WRITE, 0x10000)       # the first 64 KB fault
        uc.mem_write(G + 0x400000, open(image, 'rb').read())
        uc.mem_map(END, 0x1000)
        uc.hook_add(U.UC_HOOK_INTR, self.svc)
        uc.hook_add(U.UC_HOOK_MEM_INVALID, self.fault)
        self.blank = uc.context_save()
        self.threads, self.stack_top, self.code, self.why, self.skew = [], STACK, None, '', 0
        self.rand, self.end = random.Random(SEED), None
        self.profile = [] if 'PROFILE' in os.environ else None
        self.t0, self.quiet, self.switches, self.count, self.yields = time.time(), False, 0, 0, 0

    def map(self, addr, size, prot=U.UC_PROT_ALL, skip=0):
        raw = ctypes.create_string_buffer(size + 0xfff)
        at = ctypes.addressof(raw) + 0xfff & ~0xfff
        self.blocks.append((addr, size, at, raw))
        self.uc.mem_map_ptr(addr + skip, size - skip, prot, at + skip)

    def host(self, a):
        for addr, size, at, _ in self.blocks:
            if addr <= a < addr + size:
                return at + a - addr
        if a:
            raise ValueError('pointer %x is not in mapped memory' % a)
        return None

    def now(self):
        return time.perf_counter_ns() + self.skew

    def thread(self, pc, args, stack):
        uc, size = self.uc, (max(stack, 1 << 20) * 4 + 0xfff) & ~0xfff
        self.map(self.stack_top + 0x10000, size)        # a gap below each stack catches overflow
        self.stack_top += size + 0x10000
        save = uc.context_save()
        uc.context_restore(self.blank)
        uc.reg_write(A.UC_ARM64_REG_SP, self.stack_top - 0x100)
        uc.reg_write(A.UC_ARM64_REG_LR, END)
        uc.reg_write(A.UC_ARM64_REG_PC, pc)
        for r, v in zip(X, args):
            uc.reg_write(r, v)
        self.count += 1
        self.threads.append(Thread(self.count, uc.context_save(), self.stack_top))
        uc.context_restore(save)

    def name(self, p):
        k = bisect.bisect_right(self.addr, p) - 1
        return '%s+%x' % (self.syms[k][1], p - self.syms[k][0]) if k >= 0 and p < self.hi else hex(p)

    def svc(self, uc, n, _):
        k, a, b, c, d = (uc.reg_read(r) for r in (X[8], X[0], X[1], X[2], X[3]))
        r = 0
        if k != 5:
            self.yields = 0
        if self.end and time.time() > self.end:         # a time limit only takes effect here
            uc.emu_stop()
        if n != 2:
            self.why = 'cpu exception %d' % n
            self.code = -1
            uc.emu_stop()
        elif k == 1:
            if not self.quiet:
                print('[%6.2f] %s' % (time.time() - self.t0, cstr(uc, a, 'utf-8')), flush=True)
            self.last = cstr(uc, a, 'utf-8')
        elif k == 2:
            self.code = a
            uc.emu_stop()
        elif k == 3:
            r = self.now()
        elif k == 4:
            r = int(time.time())
        elif k == 5:
            self.yields += 1                        # a lock that is never released shows up as endless yielding
            if self.yields > 20000 and all(t.waiting for t in self.threads if t is not self.cur):
                self.code, self.why = -1, 'thread %d spins on a lock nobody will release' % self.cur.n
            uc.emu_stop()
        elif k == 6:
            uc.mem_write(a, bytes(4))
            self.cur.waiting, self.cur.wait = True, b
            uc.emu_stop()
        elif k == 7:
            for t in self.threads:
                t.waiting = False
        elif k == 8:
            self.new.append((a, (b,), c))
            r = 1
        elif k == 100:
            r = self.gl.call(uc)
        elif k == 101:
            import gl
            self.gl = gl.GL(self)
            r = 1
        elif k == 102:
            self.gl.present(a, b, c)
        elif k == 9:
            r = self.rand.choice((10, 300, 3000, 30000))
            if self.profile is not None:                # which functions are active, sampled at the switch points
                r = 5000
                sp = uc.reg_read(A.UC_ARM64_REG_SP)
                n_ = min(512, (self.cur.top - sp) // 8); st = struct.unpack('<%dQ' % n_, uc.mem_read(sp, 8 * n_))
                fs = [x for x in (self.name(p) for p in st if self.lo <= p < self.hi and p % 4 == 0) if x[:3] == 'f_0' and not x.endswith('+0')]
                self.profile.append((self.cur.n, [x.split('+')[0] for x in fs[:9]]))
            uc.emu_stop()
        elif 20 <= k <= 32:
            try:
                r = self.files.call(uc, k, a, b, c, d)
            except (OSError, KeyError) as e:
                if 'refused' in str(e):
                    print('   ', e)
                r = -1
        uc.reg_write(X[0], r & M64)

    def fault(self, uc, kind, ad, n, v, _):
        self.why = 'access to %s' % ('guest %x' % (ad - G) if G <= ad < 2 * G else hex(ad))
        return False

    def trace(self, first, depth, limit=400):
        """Print the calls made below a translated function, indented by nesting."""
        entry = {v: n for v, n in self.syms if n.startswith('f_0')}
        ret, state = struct.Struct('<8I'), dict(stack=None, left=limit)

        def block(uc, ad, size, _):
            n = entry.get(ad)
            if not n or self.cur.n != state.get('t', self.cur.n):
                return
            r = ret.unpack(uc.mem_read(uc.reg_read(X[0]), 32))
            esp = r[4]
            if state['stack'] is None:
                if n != first:
                    return
                state['stack'], state['t'] = [], self.cur.n
            st = state['stack']
            while st and esp >= st[-1]:
                st.pop()
            if not st and n != first:
                return
            st.append(esp)
            if len(st) <= depth and state['left'] > 0:
                state['left'] -= 1
                a = struct.unpack('<5I', uc.mem_read(G + esp, 20))
                print('%s%s eax=%x ecx=%x args %x %x %x from %x' % ('  ' * len(st), n, r[0], r[1], a[1], a[2], a[3], a[0]))
        self.uc.hook_add(U.UC_HOOK_BLOCK, block, begin=self.lo, end=self.hi)

    def run(self, limit):
        """Round robin until exit, a crash, a deadlock or the time limit. Returns the exit code or None."""
        uc, k, self.new = self.uc, 0, []
        end = self.end = time.time() + limit
        while self.threads:
            now = self.now()
            ready = [t for t in self.threads if not t.waiting or t.wait <= now]
            if not ready:
                first = min(t.wait for t in self.threads)
                if first == M64:
                    self.why = 'deadlock: every thread waits for ever'
                    return None
                self.skew += first - now                # nobody can run: skip the idle time
                continue
            t = self.cur = next((t for t in ready if t.n > k), ready[0])
            k, t.waiting = t.n, False
            uc.context_restore(t.ctx)
            try:
                uc.emu_start(uc.reg_read(A.UC_ARM64_REG_PC), END)
            except U.UcError as e:
                self.why = '%s, %s' % (e, self.why)
                return None
            t.ctx = uc.context_save()
            self.switches += 1
            for x in self.new:
                self.thread(*x)
            self.new = []
            if self.code is not None:
                return self.code
            if uc.reg_read(A.UC_ARM64_REG_PC) == END and not t.waiting:
                self.threads.remove(t)
            if time.time() > end:
                self.why = 'time limit'
                return None
        return 0

    def stack(self, t):
        uc = self.uc
        sp, pc = uc.reg_read(A.UC_ARM64_REG_SP), uc.reg_read(A.UC_ARM64_REG_PC)
        n = max(0, min((t.top - sp) // 8, 1 << 16))
        st = struct.unpack('<%dQ' % n, uc.mem_read(sp, n * 8))
        text = [self.name(p) for p in st if self.lo <= p < self.hi and p % 4 == 0 and 'f_0' <= self.name(p) < 'f_2' and not self.name(p).endswith('+0')]
        print('  thread %d%s: pc %s lr %s' % (t.n, ' (current)' if t is self.cur else ', waiting' if t.waiting else '', self.name(pc), self.name(uc.reg_read(A.UC_ARM64_REG_LR))))
        print('    stack:', ' '.join(text[:24]))


def main():
    limit = float(sys.argv[3]) if len(sys.argv) > 3 else 60
    e = Emulator(sys.argv[1], sys.argv[2], (int(sys.argv[4]) if len(sys.argv) > 4 else 512) << 20)
    e.thread(e.sym[os.environ.get('EMU_ENTRY', 'emu_start')], (G, e.size), 4 << 20)
    if 'TRACE' in os.environ:                       # TRACE=f_00f48810:3
        f, _, d = os.environ['TRACE'].partition(':')
        e.trace(f, int(d or 3), int(os.environ.get('TRACE_MAX', 400)))
    code = e.run(limit)
    print('[%6.2f] stopped: %s, %d thread switches' % (time.time() - e.t0, e.why if code is None or code < 0 else 'exit %d' % code, e.switches))
    if e.profile:
        import collections
        for depth in (1, 4, 9):
            top = collections.Counter(x for _, f in e.profile for x in set(f[:depth])).most_common(14)
            print('  busiest within %d calls of the top:' % depth, ' '.join('%s:%d%%' % (n, 100 * v / len(e.profile)) for n, v in top))
    if code != 0:
        e.stack(e.cur)
        for t in e.threads:
            if t is not e.cur:
                e.uc.context_restore(t.ctx)
                e.stack(t)
    return code != 0


if __name__ == '__main__':
    sys.exit(main())
