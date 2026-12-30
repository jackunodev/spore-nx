"""Translate 32-bit x86 functions to C (see runtime/guest.h for the execution model)."""
import re
from capstone import Cs, CS_ARCH_X86, CS_MODE_32
from capstone.x86 import X86_OP_REG, X86_OP_IMM, X86_OP_MEM, X86_REG_FS

GPR = ['eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi']
SUB = {r: (r, 0, 4) for r in GPR}
SUB.update({r[1:]: (r, 0, 2) for r in GPR})
SUB.update({r[1] + 'l': (r, 0, 1) for r in GPR[:4]})
SUB.update({r[1] + 'h': (r, 8, 1) for r in GPR[:4]})
UT = {1: 'uint8_t', 2: 'uint16_t', 4: 'uint32_t'}
IT = {1: 'int8_t', 2: 'int16_t', 4: 'int32_t'}
COND = {'o': 'of', 'no': '!of', 'b': 'cf', 'ae': '!cf', 'e': 'zf', 'ne': '!zf', 'be': '(cf|zf)', 'a': '!(cf|zf)',
        's': 'sf', 'ns': '!sf', 'p': 'pf', 'np': '!pf', 'l': '(sf!=of)', 'ge': '(sf==of)', 'le': '(zf|(sf!=of))',
        'g': '!(zf|(sf!=of))'}
SETS_ALL = set('add sub cmp adc sbb and or xor test neg comiss ucomiss cmpxchg xadd popfd'.split())
ARITH = ['+', '*', None, None, '-', '-r', '/', '/r']
PACKED = set('paddb paddw paddd psubb psubw psubd paddsw psubsw paddusb pminub pmaxub pmullw pmulhw pcmpgtd pand por pxor '
             'punpcklbw punpcklwd punpckldq punpcklqdq punpckhbw punpckhwd punpckhdq punpckhqdq packssdw packsswb packuswb '
             'pmaddwd'.split())
SHIFTS = set('psllw pslld psllq psrlw psrld psrlq psraw psrad'.split())


class LiftError(Exception):
    pass


def cond_flags(expr):
    return set(re.findall(r'\b([czsop])f\b', expr))


SELECTORS = dict(cs=0x23, ds=0x2b, es=0x2b, ss=0x2b, fs=0x53, gs=0x2b)      # what 32-bit Windows programs see


class Lifter:
    def __init__(self, pe, entries, tables):
        self.pe, self.entries, self.tables = pe, entries, tables
        self.md = Cs(CS_ARCH_X86, CS_MODE_32)
        self.md.detail = True
        self.lo, self.hi = pe.sections['.text']

    # ---- control flow
    def cfg(self, entry):
        insns, succ, labels, work = {}, {}, {entry}, [entry]
        while work:
            a = work.pop()
            while a not in insns:
                if not self.lo <= a < self.hi:
                    raise LiftError('leaves .text at %x' % a)
                i = next(self.md.disasm(self.pe.bytes(a, 16), a), None)
                if i is None:
                    raise LiftError('undecodable at %x' % a)
                insns[a], n, m = i, a + i.size, i.mnemonic
                s = []
                if m in ('ret', 'repz ret', 'int3', 'hlt', 'ud2'):
                    pass
                elif m[0] == 'j':
                    if m != 'jmp':
                        s.append(n)
                    op = i.operands[0]
                    if op.type == X86_OP_IMM:
                        s.append(op.imm & 0xffffffff)
                    elif op.type == X86_OP_MEM and op.mem.scale == 4 and (op.mem.disp & 0xffffffff) in self.tables:
                        t = op.mem.disp & 0xffffffff
                        s += sorted({self.pe.u32(t + 4 * k) for k in range(self.tables[t])})
                else:
                    s.append(n)
                succ[a] = s
                local = [t for t in s if not self.external(t, entry)]
                if m[0] == 'j':
                    labels.update(local)
                    work += local
                    break
                if not local:
                    break
                a = n
        return insns, succ, labels

    def external(self, t, entry):
        return t in self.entries and t != entry

    # ---- flag liveness
    def flag_effect(self, i):
        m = i.mnemonic.split()[-1]
        if m[0] == 'j' and m not in ('jmp', 'jcxz', 'jecxz'):
            return cond_flags(COND[m[1:]]), set()
        for p in ('set', 'cmov'):
            if m.startswith(p):
                return cond_flags(COND[m[len(p):]]), set()
        if m.startswith('fcmov'):
            return set('czp'), set()
        if m in ('adc', 'sbb', 'rcr', 'rcl', 'cmc'):
            return {'c'}, set('czsop') if m in ('adc', 'sbb') else set()
        if m in SETS_ALL or m in ('fcomi', 'fcompi', 'fucomi', 'fucompi', 'fcomip', 'fucomip', 'call', 'ret'):
            return set(), set('czsop')
        if m in ('inc', 'dec'):
            return set(), set('zsop')
        if m in ('shl', 'shr', 'sar', 'shld', 'shrd') and i.operands[-1].type == X86_OP_IMM and i.operands[-1].imm & 31:
            return set(), set('czsop')
        if m in ('mul', 'imul'):
            return set(), set('co')
        if m == 'lahf':
            return set('czsp'), set()
        if m == 'pushfd':
            return set('czsop'), set()
        if m == 'sahf':
            return set(), set('czsp')
        return set(), set()

    def liveness(self, insns, succ):
        eff = {a: self.flag_effect(i) for a, i in insns.items()}
        live = {a: frozenset() for a in insns}
        order, changed = sorted(insns, reverse=True), True
        out = {}
        while changed:
            changed = False
            for a in order:
                o = set()
                for s in succ[a]:
                    if s in live:
                        o |= live[s]
                out[a] = o
                use, kill = eff[a]
                n = frozenset(use | (o - kill))
                if n != live[a]:
                    live[a], changed = n, True
        return out

    # ---- operands
    def reg(self, r):
        if r in SUB:
            n, sh, sz = SUB[r]
            self.used.add(n)
            return n if sz == 4 else '(%s)(%s >> %d)' % (UT[sz], n, sh) if sh else '(%s)%s' % (UT[sz], n)
        if r.startswith('xmm'):
            self.used.add(r)
            return r
        if r.startswith('mm'):
            return 'c->mm[%s]' % r[2:]
        if r in SELECTORS:
            return '(uint16_t)%d' % SELECTORS[r]
        raise LiftError('register ' + r)

    def ea(self, i, op):
        x, p = op.mem, []
        if x.base:
            p.append(self.reg(i.reg_name(x.base)))
        if x.index:
            p.append(self.reg(i.reg_name(x.index)) + ('*%du' % x.scale if x.scale > 1 else ''))
        if x.segment == X86_REG_FS:
            p.append('c->fs')
        if x.disp or not p:
            p.append('0x%xu' % (x.disp & 0xffffffff))
        return ' + '.join(p)

    def rd(self, i, op, size=None):
        size = size or op.size
        if op.type == X86_OP_REG:
            return self.reg(i.reg_name(op.reg))
        if op.type == X86_OP_IMM:
            return '0x%xu' % (op.imm & ((1 << 8 * size) - 1))
        return 'rd%d(m, %s)' % (8 * size, self.ea(i, op))

    def wr(self, i, op, v):
        if op.type == X86_OP_REG:
            r = i.reg_name(op.reg)
            self.reg(r)
            if r in SUB:
                n, sh, sz = SUB[r]
                self.written.add(n)
                if sz < 4:
                    mask = ((1 << 8 * sz) - 1) << sh
                    return '%s = (%s & 0x%xu) | ((uint32_t)(%s)(%s) << %d);' % (n, n, ~mask & 0xffffffff, UT[sz], v, sh)
                return '%s = %s;' % (n, v)
            if r.startswith('xmm'):
                self.written.add(r)
            return '%s = %s;' % (self.reg(r), v)
        return 'wr%d(m, %s, %s);' % (8 * op.size, self.ea(i, op), v)

    def flags(self, sz, r='r_', c=None, o=None):
        s = []
        for f, e in (('c', c), ('o', o), ('z', '%s == 0' % r), ('s', '%s >> %d' % (r, 8 * sz - 1)), ('p', 'PARITY(%s)' % r)):
            if f in self.live and e is not None:
                s.append('%sf = %s;' % (f, e))
        return ' '.join(s)

    def push(self, v):
        self.used.add('esp'), self.written.add('esp')
        return '{ uint32_t v_ = %s; esp -= 4; wr32(m, esp, v_); }' % v

    # register synchronisation markers, expanded once the used/written sets are known
    def leave(self, t):
        if t is None:
            return '@SAVE@ return;'
        self.refs.add(t)
        return '@SAVE@ f_%08x(c); return;' % t

    def goto(self, t):
        return self.leave(t) if self.external(t, self.entry) else 'goto L%x;' % t

    # ---- one instruction
    def insn(self, i):
        m, ops, a, nxt = i.mnemonic, i.operands, i.address, i.address + i.size
        rep = m.split()[0] if ' ' in m else ''
        m = m.split()[-1] if m != 'repz ret' else 'ret'
        R, W = (lambda k, s=None: self.rd(i, ops[k], s)), (lambda k, v: self.wr(i, ops[k], v))
        sz = ops[0].size if ops else 4
        ut = UT.get(sz)
        mem0 = bool(ops) and ops[0].type == X86_OP_MEM
        opc = i.opcode[0]
        if 0xd8 <= opc <= 0xdf:
            return self.x87(i, opc, i.modrm)
        if m == 'mov':
            return W(0, R(1))
        if m == 'movzx':
            return W(0, R(1))
        if m == 'movsx':
            return W(0, '(%s)(%s)%s' % (ut, IT[ops[1].size], R(1)))
        if m == 'lea':
            return W(0, self.ea(i, ops[1]))
        if m == 'push':
            return self.push(R(0, 4) if ops[0].type == X86_OP_IMM else R(0))
        if m == 'pop':
            self.used.add('esp'), self.written.add('esp')
            return '{ uint32_t v_ = rd32(m, esp); esp += 4; %s }' % W(0, 'v_')
        if m in ('add', 'adc', 'sub', 'sbb', 'cmp', 'xadd'):
            cy = {'adc': ' + cf', 'sbb': ' - cf'}.get(m, '')
            plus = m in ('add', 'adc', 'xadd')
            r = '(%s)(a_ %s b_%s)' % (ut, '+' if plus else '-', cy)
            if plus:
                cf = '((uint64_t)a_ + b_%s) >> %d' % (cy, 8 * sz)
                of = '((a_ ^ r_) & (b_ ^ r_)) >> %d & 1' % (8 * sz - 1)
            else:
                cf = '(uint64_t)a_ < (uint64_t)b_ + cf' if m == 'sbb' else 'a_ < b_'
                of = '((a_ ^ b_) & (a_ ^ r_)) >> %d & 1' % (8 * sz - 1)
            fl = self.flags(sz, c=cf, o=of)
            if m == 'xadd':
                if not mem0 or sz != 4:
                    raise LiftError('xadd form')
                return '{ uint32_t b_ = %s, a_ = at_add(m, %s, b_), r_ = a_ + b_; (void)r_; %s %s }' % (
                    R(1), self.ea(i, ops[0]), fl, W(1, 'a_'))
            if rep == 'lock':
                if sz != 4 or m not in ('add', 'sub'):
                    raise LiftError('lock ' + m)
                return '{ uint32_t b_ = %s, a_ = at_add(m, %s, %sb_), r_ = %s; (void)r_; %s }' % (
                    R(1), self.ea(i, ops[0]), '-' if m == 'sub' else '', r, fl)
            return '{ %s a_ = %s, b_ = %s, r_ = %s; (void)r_; %s %s }' % (ut, R(0), R(1, sz), r, fl, '' if m == 'cmp' else W(0, 'r_'))
        if m in ('and', 'or', 'xor', 'test'):
            if rep:
                raise LiftError(i.mnemonic)
            if m == 'xor' and ops[1].type == X86_OP_REG and ops[0].type == X86_OP_REG and ops[0].reg == ops[1].reg:
                return '{ %s r_ = 0; (void)r_; %s %s }' % (ut, self.flags(sz, c='0', o='0'), W(0, '0'))
            o = {'and': '&', 'or': '|', 'xor': '^', 'test': '&'}[m]
            return '{ %s r_ = %s %s %s; (void)r_; %s %s }' % (ut, R(0), o, R(1, sz), self.flags(sz, c='0', o='0'),
                                                              '' if m == 'test' else W(0, 'r_'))
        if m in ('inc', 'dec'):
            o = '+' if m == 'inc' else '-'
            of = 'r_ == 0x%xu' % ((1 << 8 * sz - 1) - (m == 'dec'))
            if rep == 'lock':
                return '{ uint32_t r_ = at_add(m, %s, %s1u) %s 1; (void)r_; %s }' % (
                    self.ea(i, ops[0]), '' if m == 'inc' else '-', o, self.flags(sz, o=of))
            return '{ %s r_ = %s %s 1; %s %s }' % (ut, R(0), o, self.flags(sz, o=of), W(0, 'r_'))
        if m == 'neg':
            return '{ %s a_ = %s, r_ = -a_; %s %s }' % (ut, R(0), self.flags(sz, c='a_ != 0', o='a_ == 0x%xu' % (1 << 8 * sz - 1)), W(0, 'r_'))
        if m == 'not':
            return W(0, '(%s)~%s' % (ut, R(0)))
        if m in ('shl', 'shr', 'sar', 'rol', 'ror', 'rcr', 'rcl'):
            n = '(%s) & 31' % (R(1, 1) if len(ops) > 1 else '1')
            b = 8 * sz
            if m == 'shl':
                e = 'r_ = (uint64_t)a_ << n_;'
                fl = self.flags(sz, c='((uint64_t)a_ << n_) >> %d & 1' % b, o='(r_ >> %d ^ (((uint64_t)a_ << n_) >> %d)) & 1' % (b - 1, b))
            elif m == 'shr':
                e = 'r_ = a_ >> n_;'
                fl = self.flags(sz, c='a_ >> (n_ - 1) & 1', o='a_ >> %d' % (b - 1))
            elif m == 'sar':
                e = 'r_ = (%s)a_ >> n_;' % IT[sz]
                fl = self.flags(sz, c='(int32_t)(%s)a_ >> (n_ - 1) & 1' % IT[sz], o='0')
            elif m in ('rol', 'ror'):
                x, y = ('<<', '>>') if m == 'rol' else ('>>', '<<')
                e = '{ uint32_t k_ = n_ & %d; r_ = k_ ? (a_ %s k_) | (a_ %s (%d - k_)) : a_; }' % (b - 1, x, y, b)
                fl = ''
                if 'c' in self.live:
                    fl += 'cf = r_ & 1;' if m == 'rol' else 'cf = r_ >> %d;' % (b - 1)
                if 'o' in self.live:
                    raise LiftError('overflow after rotate')
            else:
                if m == 'rcl' or sz != 4 or 'o' in self.live:
                    raise LiftError(m)
                e = 'r_ = a_; for (uint32_t k_ = 0; k_ < n_; k_++) { uint32_t t_ = r_ & 1; r_ = r_ >> 1 | cf << 31; cf = t_; }'
                fl = ''
            return '{ %s a_ = %s, r_; uint32_t n_ = %s; if (n_) { %s %s %s } }' % (ut, R(0), n, e, fl, W(0, 'r_'))
        if m in ('shld', 'shrd'):
            if sz != 4:
                raise LiftError(m + '16')
            if m == 'shld':
                e, cf = '(a_ << n_) | (b_ >> (32 - n_))', 'a_ >> (32 - n_) & 1'
            else:
                e, cf = '(a_ >> n_) | (b_ << (32 - n_))', 'a_ >> (n_ - 1) & 1'
            return '{ uint32_t a_ = %s, b_ = %s, n_ = (%s) & 31, r_; if (n_) { r_ = %s; %s %s } }' % (
                R(0), R(1), R(2, 1), e, self.flags(4, c=cf, o='(a_ ^ r_) >> 31'), W(0, 'r_'))
        if m in ('imul', 'mul'):
            s = m == 'imul'
            fl = lambda e: ''.join('%sf = %s; ' % (f, e) for f in 'co' if f in self.live)
            if len(ops) > 1:
                x, y = (R(1), R(2, sz)) if len(ops) == 3 else (R(0), R(1))
                return '{ int64_t p_ = (int64_t)(%s)%s * (%s)%s; %s%s }' % (IT[sz], x, IT[sz], y, fl('p_ != (%s)p_' % IT[sz]), W(0, '(%s)p_' % ut))
            self.used |= {'eax', 'edx'}
            self.written |= {'eax', 'edx'}
            T, L = (IT, 'int64_t') if s else (UT, 'uint64_t')
            e = '{ %s p_ = (%s)(%s)eax * (%s)%s; ' % (L, L, T[sz], T[sz], R(0))
            e += fl('p_ != (%s)p_' % T[sz])
            if sz == 4:
                return e + 'eax = (uint32_t)p_; edx = (uint32_t)((uint64_t)p_ >> 32); }'
            if sz == 2:
                return e + 'eax = (eax & 0xffff0000u) | (uint16_t)p_; edx = (edx & 0xffff0000u) | (uint16_t)(p_ >> 16); }'
            return e + 'eax = (eax & 0xffff0000u) | (uint16_t)p_; }'
        if m in ('div', 'idiv'):
            self.used |= {'eax', 'edx'}
            self.written |= {'eax', 'edx'}
            T, L = (IT, 'int64_t') if m == 'idiv' else (UT, 'uint64_t')
            n = {4: '(%s)((uint64_t)edx << 32 | eax)' % L, 2: '(%s)(%s)(edx << 16 | (eax & 0xffff))' % (L, T[4]), 1: '(%s)(%s)eax' % (L, T[2])}[sz]
            o = {4: 'eax = (uint32_t)q_; edx = (uint32_t)(n_ % d_);',
                 2: 'eax = (eax & 0xffff0000u) | (uint16_t)q_; edx = (edx & 0xffff0000u) | (uint16_t)(n_ % d_);',
                 1: 'eax = (eax & 0xffff0000u) | (uint8_t)q_ | (uint32_t)(uint8_t)(n_ % d_) << 8;'}[sz]
            return '{ %s n_ = %s, d_ = (%s)%s, q_; if (!d_) rt_trap(c, 0x%xu, "divide by zero"); q_ = n_ / d_; if (q_ != (%s)q_) rt_trap(c, 0x%xu, "divide overflow"); %s }' % (
                L, n, T[sz], R(0), a, T[sz], a, o)
        if m in ('cdq', 'cwde', 'cbw'):
            self.used |= {'eax', 'edx'}
            self.written |= {'eax', 'edx'}
            return {'cdq': 'edx = (int32_t)eax >> 31;', 'cwde': 'eax = (int32_t)(int16_t)eax;',
                    'cbw': 'eax = (eax & 0xffff0000u) | (uint16_t)(int8_t)eax;'}[m]
        if m == 'xchg':
            if mem0 or ops[1].type == X86_OP_MEM:
                k = 0 if mem0 else 1
                return '{ %s v_ = at_xchg%d(m, %s, %s); %s }' % (
                    ut, 8 * sz, self.ea(i, ops[k]), R(1 - k), W(1 - k, 'v_'))
            return '{ %s v_ = %s; %s %s }' % (ut, R(0), W(0, R(1)), W(1, 'v_'))
        if m == 'cmpxchg' and mem0 and sz == 4:
            self.used.add('eax'), self.written.add('eax')
            return '{ uint32_t a_ = eax, b_ = at_cas(m, %s, a_, %s), r_ = a_ - b_; (void)r_; %s eax = b_; }' % (
                self.ea(i, ops[0]), R(1), self.flags(4, c='a_ < b_', o='((a_ ^ b_) & (a_ ^ r_)) >> 31'))
        if m == 'cmpxchg8b':
            self.used |= set(GPR[:4])
            self.written |= {'eax', 'edx'}
            return '{ uint64_t e_ = (uint64_t)edx << 32 | eax; zf = at_cas64(m, %s, &e_, (uint64_t)ecx << 32 | ebx); eax = (uint32_t)e_; edx = (uint32_t)(e_ >> 32); }' % self.ea(i, ops[0])
        if m == 'bswap':
            return W(0, '__builtin_bswap32(%s)' % R(0))
        if m in ('bsr', 'bsf'):
            e = '31 - __builtin_clz(a_)' if m == 'bsr' else '__builtin_ctz(a_)'
            return '{ uint32_t a_ = %s; zf = !a_; if (a_) %s }' % (R(1), W(0, e))
        if m.startswith('set'):
            return W(0, COND[m[3:]])
        if m.startswith('cmov'):
            return '{ %s v_ = %s; if (%s) %s }' % (ut, R(1), COND[m[4:]], W(0, 'v_'))
        if m == 'lahf':
            self.used.add('eax'), self.written.add('eax')
            return 'eax = (eax & 0xffff00ffu) | (cf | 2 | pf << 2 | zf << 6 | sf << 7) << 8;'
        if m == 'sahf':
            self.used.add('eax')
            return 'cf = eax >> 8 & 1; pf = eax >> 10 & 1; zf = eax >> 14 & 1; sf = eax >> 15 & 1;'
        if m == 'pushfd':
            return self.push('0x202 | c->idflag | cf | pf << 2 | zf << 6 | sf << 7 | of << 11')
        if m == 'popfd':
            self.used.add('esp'), self.written.add('esp')
            return '{ uint32_t v_ = rd32(m, esp); esp += 4; c->idflag = v_ & 0x200000; cf = v_ & 1; pf = v_ >> 2 & 1; zf = v_ >> 6 & 1; sf = v_ >> 7 & 1; of = v_ >> 11 & 1; }'
        if m == 'pushal':
            self.used |= set(GPR)
            self.written.add('esp')
            return '{ uint32_t v_[8] = {edi, esi, ebp, esp, ebx, edx, ecx, eax}; esp -= 32; memcpy(m + esp, v_, 32); }'
        if m == 'popal':
            self.used |= set(GPR)
            self.written |= set(GPR)
            return '{ uint32_t v_[8]; memcpy(v_, m + esp, 32); esp += 32; edi = v_[0]; esi = v_[1]; ebp = v_[2]; ebx = v_[4]; edx = v_[5]; ecx = v_[6]; eax = v_[7]; }'
        if m == 'leave':
            self.used |= {'esp', 'ebp'}
            self.written |= {'esp', 'ebp'}
            return 'esp = ebp + 4; ebp = rd32(m, ebp);'
        if m == 'call':
            e = R(0)
            if ops[0].type == X86_OP_IMM:
                t = ops[0].imm & 0xffffffff
                self.refs.add(t)
                return '%s @SAVE@ f_%08x(c); @LOAD@' % (self.push('0x%xu' % nxt), t)
            return '{ uint32_t t_ = %s; %s @SAVE@ rt_call(c, t_); @LOAD@ }' % (e, self.push('0x%xu' % nxt))
        if m == 'ret':
            self.used.add('esp'), self.written.add('esp')
            return 'esp += %d; %s' % (4 + (ops[0].imm if ops else 0), self.leave(None))
        if m == 'jmp':
            if ops[0].type == X86_OP_IMM:
                return self.goto(ops[0].imm & 0xffffffff)
            d = ops[0].mem.disp & 0xffffffff if ops[0].type == X86_OP_MEM and ops[0].mem.scale == 4 else 0
            s = '{ uint32_t t_ = %s; ' % R(0)
            if d in self.tables:
                ts = sorted({self.pe.u32(d + 4 * k) for k in range(self.tables[d])})
                s += 'switch (t_) { %s } ' % ' '.join('case 0x%xu: %s' % (t, self.goto(t)) for t in ts)
            return s + '@SAVE@ rt_call(c, t_); return; }'
        if m in ('jecxz', 'jcxz'):
            return 'if (!%s) { %s }' % (self.reg(m[1:-1]), self.goto(ops[0].imm & 0xffffffff))
        if m[0] == 'j':
            return 'if (%s) { %s }' % (COND[m[1:]], self.goto(ops[0].imm & 0xffffffff))
        if m in ('nop', 'pause', 'sfence', 'emms', 'wait') or m.startswith('prefetch'):
            return '__sync_synchronize();' if m == 'sfence' else ''
        if m == 'fxsave':       # used once, to read MXCSR_MASK; 0 there means that denormals-are-zero is not offered
            e = self.ea(i, ops[0])
            return '{ uint32_t e_ = %s; memset(m + e_, 0, 512); wr32(m, e_, 0x37f); wr32(m, e_ + 24, c->mxcsr); }' % e
        if m in ('int3', 'hlt', 'in', 'ud2'):
            return 'rt_trap(c, 0x%xu, "%s");' % (a, m)
        if m == 'rdtsc':
            self.written |= {'eax', 'edx'}
            self.used |= {'eax', 'edx'}
            return '{ uint64_t t_ = TIME_STAMP(); eax = (uint32_t)t_; edx = (uint32_t)(t_ >> 32); }'
        if m == 'cpuid':
            # an Intel family 6 CPU with FPU, TSC, CMPXCHG8B, CMOV, MMX, SSE and SSE2
            self.used |= set(GPR[:4])
            self.written |= set(GPR[:4])
            return ('{ uint32_t l_ = eax; eax = ebx = ecx = edx = 0; if (l_ == 0) { eax = 1; ebx = 0x756e6547u; edx = 0x49656e69u; ecx = 0x6c65746eu; } '
                    'else if (l_ == 1) { eax = 0x6f6u; edx = 0x07808111u; } }')
        if m in ('movsb', 'movsw', 'movsd', 'stosb', 'stosw', 'stosd', 'cmpsb', 'cmpsd', 'scasb') and not any(
                o.type == X86_OP_REG and i.reg_name(o.reg).startswith('xmm') for o in ops):
            return self.string(m, rep)
        return self.sse(i, m, ops, R, W)

    def string(self, m, rep):
        n = {'b': 1, 'w': 2, 'd': 4}[m[-1]]
        self.used |= {'ecx', 'edi', 'esi', 'eax'}
        self.written |= {'ecx', 'edi', 'esi'}
        b = 8 * n
        if m[:4] == 'movs':
            return 'rep_movs(m, &edi, &esi, &ecx, %d);' % n if rep else 'wr%d(m, edi, rd%d(m, esi)); edi += %d; esi += %d;' % (b, b, n, n)
        if m[:4] == 'stos':
            one = 'wr%d(m, edi, eax); edi += %d;' % (b, n)
            return 'for (; ecx; ecx--) { %s }' % one if rep else one
        x = 'rd%d(m, esi)' % b if m[:4] == 'cmps' else '(uint8_t)eax'
        one = 'a_ = %s; b_ = rd%d(m, edi); edi += %d; %s' % (x, b, n, 'esi += %d;' % n if m[:4] == 'cmps' else '')
        fl = 'r_ = a_ - b_; ' + self.flags(n, c='a_ < b_', o='((a_ ^ b_) & (a_ ^ r_)) >> %d & 1' % (b - 1))
        if not rep:
            return '{ %s a_, b_, r_; %s %s }' % (UT[n], one, fl)
        stop = '!=' if rep in ('repe', 'repz', 'rep') else '=='
        return '{ %s a_ = 0, b_ = 0, r_; if (ecx) { while (ecx) { ecx--; %s if (a_ %s b_) break; } %s } }' % (UT[n], one, stop, fl)

    # ---- SSE and MMX
    def sse(self, i, m, ops, R, W):
        if not ops:
            raise LiftError(i.mnemonic)
        names = [i.reg_name(o.reg) if o.type == X86_OP_REG else '' for o in ops]
        d, mem = names[0], [o.type == X86_OP_MEM for o in ops]
        xm = any(n.startswith('xmm') for n in names)

        def f32(k):
            return 'rdf32(m, %s)' % self.ea(i, ops[k]) if mem[k] else 'F(%s)[0]' % self.reg(names[k])

        def f64(k):
            return 'rdf64(m, %s)' % self.ea(i, ops[k]) if mem[k] else '((d2)%s)[0]' % self.reg(names[k])

        def q64(k):
            return 'rd64(m, %s)' % self.ea(i, ops[k]) if mem[k] else self.reg(names[k]) if names[k].startswith('mm') else '((q2)%s)[0]' % self.reg(names[k])

        def v128(k):
            return 'rd128(m, %s)' % self.ea(i, ops[k]) if mem[k] else self.reg(names[k])

        def lane0(e):
            self.reg(d), self.written.add(d)
            return '%s[0] = %s;' % (d, e)

        def full(e):
            self.reg(d), self.written.add(d)
            return '%s = %s;' % (d, e)

        def low64(e, hi=False):
            self.reg(d), self.written.add(d)
            return '{ q2 v_ = (q2)%s; v_[%d] = %s; %s = (u4)v_; }' % (d, hi, e, d)

        if m == 'movss':
            if mem[0]:
                return 'wr32(m, %s, %s[0]);' % (self.ea(i, ops[0]), self.reg(names[1]))
            return full('(u4){rd32(m, %s)}' % self.ea(i, ops[1])) if mem[1] else lane0('%s[0]' % self.reg(names[1]))
        if m in ('movaps', 'movups', 'movdqa', 'movdqu', 'movapd', 'movntps'):
            return 'wr128(m, %s, %s);' % (self.ea(i, ops[0]), self.reg(names[1])) if mem[0] else full(v128(1))
        if m in ('addss', 'subss', 'mulss', 'divss'):
            o = {'a': '+', 's': '-', 'm': '*', 'd': '/'}[m[0]]
            return lane0('f2u(%s %s %s)' % (f32(0), o, f32(1)))
        if m in ('minss', 'maxss'):
            return '{ float a_ = %s, b_ = %s; %s }' % (f32(0), f32(1), lane0('f2u(a_ %s b_ ? a_ : b_)' % ('<' if m == 'minss' else '>')))
        if m in ('addps', 'subps', 'mulps', 'divps'):
            o = {'a': '+', 's': '-', 'm': '*', 'd': '/'}[m[0]]
            return full('U(F(%s) %s F(%s))' % (v128(0), o, v128(1)))
        if m in ('minps', 'maxps'):
            return full('%s(%s, %s)' % (m, v128(0), v128(1)))
        if m in ('sqrtps', 'rsqrtps', 'rcpps'):
            return full('mapf(%s, %d)' % (v128(1), ['sqrtps', 'rsqrtps', 'rcpps'].index(m)))
        if m in ('sqrtss', 'rsqrtss', 'rcpss'):
            e = {'sqrtss': '__builtin_sqrtf(%s)', 'rsqrtss': '1.0f / __builtin_sqrtf(%s)', 'rcpss': '1.0f / %s'}[m]
            return lane0('f2u(%s)' % (e % f32(1)))
        if m in ('andps', 'orps', 'xorps', 'andnps'):
            if m == 'xorps' and names[0] == names[1]:
                return full('(u4){0}')
            return full(('~%s & %s' if m == 'andnps' else '%s ' + {'a': '&', 'o': '|', 'x': '^'}[m[0]] + ' %s') % (v128(0), v128(1)))
        if m.startswith('cmp') and m.endswith('ps'):
            o = {'eq': '==', 'lt': '<', 'le': '<=', 'neq': '!='}[m[3:-2]]
            return full('(u4)(F(%s) %s F(%s))' % (v128(0), o, v128(1)))
        if m in ('comiss', 'ucomiss'):
            e = {'z': '!(a_ < b_ || a_ > b_)', 'p': 'a_ != a_ || b_ != b_', 'c': '!(a_ >= b_)', 'o': '0', 's': '0'}
            return '{ float a_ = %s, b_ = %s; (void)a_; (void)b_; %s }' % (f32(0), f32(1), ' '.join('%sf = %s;' % (k, v) for k, v in e.items() if k in self.live))
        if m == 'shufps':
            k = ops[2].imm
            return full('__builtin_shuffle(%s, %s, (u4){%d, %d, %d, %d})' % (v128(0), v128(1), k & 3, k >> 2 & 3, 4 + (k >> 4 & 3), 4 + (k >> 6 & 3)))
        if m in ('unpcklps', 'unpckhps', 'movhlps', 'movlhps'):
            k = {'unpcklps': '0, 4, 1, 5', 'unpckhps': '2, 6, 3, 7', 'movhlps': '6, 7, 2, 3', 'movlhps': '0, 1, 4, 5'}[m]
            return full('__builtin_shuffle(%s, %s, (u4){%s})' % (v128(0), v128(1), k))
        if m == 'pshufd':
            k = ops[2].imm
            return full('__builtin_shuffle(%s, (u4){%d, %d, %d, %d})' % (v128(1), k & 3, k >> 2 & 3, k >> 4 & 3, k >> 6 & 3))
        if m == 'pshufw':
            k = ops[2].imm
            return '{ uint64_t a_ = %s; %s }' % (q64(1), W(0, ' | '.join('(a_ >> %d & 0xffff) << %d' % (16 * (k >> 2 * n & 3), 16 * n) for n in range(4))))
        if m in ('movlps', 'movhps'):
            hi = m == 'movhps'
            if mem[0]:
                return 'wr64(m, %s, ((q2)%s)[%d]);' % (self.ea(i, ops[0]), self.reg(names[1]), hi)
            return low64(q64(1), hi)
        if m in ('movq', 'movntq', 'movdq2q'):
            if mem[0]:
                return 'wr64(m, %s, %s);' % (self.ea(i, ops[0]), q64(1))
            return full('(u4)(q2){%s}' % q64(1)) if d.startswith('xmm') else W(0, q64(1))
        if m == 'movd':
            if d.startswith('xmm'):
                return full('(u4){%s}' % R(1))
            if d.startswith('mm'):
                return W(0, R(1))
            return W(0, '%s[0]' % self.reg(names[1]) if names[1].startswith('xmm') else '(uint32_t)%s' % self.reg(names[1]))
        if m == 'cvtsi2ss':
            return lane0('f2u((float)(int32_t)%s)' % R(1))
        if m in ('cvttss2si', 'cvtss2si'):
            return W(0, 'cvt32(%s, %d)' % (f32(1), m[3] == 't'))
        if m == 'cvttsd2si':
            return W(0, 'cvt32(%s, 1)' % f64(1))
        if m == 'cvttps2dq':
            return '{ f4 v_ = F(%s); %s }' % (v128(1), full('(u4){cvt32(v_[0], 1), cvt32(v_[1], 1), cvt32(v_[2], 1), cvt32(v_[3], 1)}'))
        if m == 'cvtpi2ps':
            return '{ uint64_t a_ = %s; %s %s }' % (q64(1), full('U(F(%s))' % self.reg(d)), ' '.join('%s[%d] = f2u((float)(int32_t)(a_ >> %d));' % (d, k, 32 * k) for k in (0, 1)))
        if m in ('cvtps2pi', 'cvttps2pi'):
            t = m[3] == 't'
            return '{ uint64_t a_ = %s; %s }' % (q64(1), W(0, '(uint64_t)cvt32(u2f(a_ >> 32), %d) << 32 | cvt32(u2f((uint32_t)a_), %d)' % (t, t)))
        if m == 'movmskps':
            v = self.reg(names[1])
            return W(0, ' | '.join('(%s[%d] >> 31) << %d' % (v, k, k) for k in range(4)))
        if m == 'pextrw':
            k = ops[2].imm
            v = '((q2)%s)[%d]' % (self.reg(names[1]), k >> 2 & 1) if xm else q64(1)
            return W(0, '(uint32_t)((%s >> %d) & 0xffff)' % (v, 16 * (k & 3)))
        if m == 'psrldq':
            n = min(ops[1].imm & 0xff, 16)
            self.written.add(d)
            return '{ uint8_t t_[32] = {0}; memcpy(t_, &%s, 16); memcpy(&%s, t_ + %d, 16); }' % (self.reg(d), d, n)
        if m in SHIFTS:
            n = '0x%xu' % (ops[1].imm & 0xff) if ops[1].type == X86_OP_IMM else q64(1)
            return full('%s_128(%s, %s)' % (m, self.reg(d), n)) if xm else W(0, '%s_64(%s, %s)' % (m, self.reg(d), n))
        if m in PACKED:
            if xm:
                return full('%s_128(%s, %s)' % (m, self.reg(d), v128(1)))
            return W(0, '%s_64(%s, %s)' % (m, self.reg(d), 'rd32(m, %s)' % self.ea(i, ops[1]) if mem[1] and ops[1].size == 4 else q64(1)))
        if m == 'stmxcsr':
            return 'wr32(m, %s, c->mxcsr);' % self.ea(i, ops[0])
        if m == 'ldmxcsr':
            return 'c->mxcsr = rd32(m, %s);' % self.ea(i, ops[0])
        return self.bad(i)

    def bad(self, i):
        raise LiftError('%s %s' % (i.mnemonic, i.op_str))

    # ---- x87, decoded from the encoding
    def x87(self, i, op, modrm):
        reg, n = modrm >> 3 & 7, modrm & 7

        def arith(dst, x, y):
            o = ARITH[reg]
            return '%s = %s;' % (dst, '%s %s %s' % (y, o[0], x) if o[1:] else '%s %s %s' % (x, o, y))

        def compare(v, pops):
            return 'fcom(c, ST(0), %s);%s' % (v, ' FPOP();' * pops)

        if modrm < 0xc0:
            mop = next(o for o in i.operands if o.type == X86_OP_MEM)
            e = self.ea(i, mop)
            if op in (0xd8, 0xda, 0xdc, 0xde):
                v = {0xd8: 'rdf32(m, %s)', 0xda: '(double)(int32_t)rd32(m, %s)', 0xdc: 'rdf64(m, %s)', 0xde: '(double)(int16_t)rd16(m, %s)'}[op] % e
                return compare(v, reg - 2) if reg in (2, 3) else arith('ST(0)', 'ST(0)', v)
            pop = ' FPOP();' if reg in (1, 3, 7) else ''
            if op == 0xd9:
                r = {0: 'FPUSH(rdf32(m, %s));', 2: 'wrf32(m, %s, (float)ST(0));', 3: 'wrf32(m, %s, (float)ST(0)); FPOP();',
                     5: 'c->cw = rd16(m, %s);', 7: 'wr16(m, %s, c->cw);'}.get(reg)
            elif op == 0xdd:
                r = {0: 'FPUSH(rdf64(m, %s));', 1: 'wr64(m, %s, f2i(__builtin_trunc(ST(0)), 64)); FPOP();', 2: 'wrf64(m, %s, ST(0));',
                     3: 'wrf64(m, %s, ST(0)); FPOP();', 7: 'wr16(m, %s, (c->sw & 0x4700) | c->top << 11);'}.get(reg)
            elif op == 0xdb:
                r = {0: 'FPUSH((int32_t)rd32(m, %s));', 2: 'wr32(m, %s, f2i(fround(c, ST(0)), 32));', 3: 'wr32(m, %s, f2i(fround(c, ST(0)), 32)); FPOP();',
                     5: 'FPUSH(rdf80(m, %s));', 7: 'wrf80(m, %s, ST(0)); FPOP();'}.get(reg)
            else:
                r = {0: 'FPUSH((int16_t)rd16(m, %s));', 2: 'wr16(m, %s, f2i(fround(c, ST(0)), 16));', 3: 'wr16(m, %s, f2i(fround(c, ST(0)), 16)); FPOP();',
                     5: 'FPUSH((double)(int64_t)rd64(m, %s));', 7: 'wr64(m, %s, f2i(fround(c, ST(0)), 64)); FPOP();'}.get(reg)
            return r % e if r else self.bad(i)
        st = 'ST(%d)' % n
        if op == 0xd8:
            return compare(st, reg - 2) if reg in (2, 3) else arith('ST(0)', 'ST(0)', st)
        if op in (0xdc, 0xde) and reg not in (2, 3):
            # the encodings of the reversed forms are swapped here: ST(i) is the destination
            return arith(st, 'ST(0)' if reg >= 4 else st, st if reg >= 4 else 'ST(0)') + (' FPOP();' if op == 0xde else '')
        if op == 0xde and modrm == 0xd9 or op == 0xda and modrm == 0xe9:
            return compare('ST(1)', 2)
        if op == 0xdd:
            r = {0: '', 2: '%s = ST(0);' % st, 3: '%s = ST(0); FPOP();' % st, 4: compare(st, 0), 5: compare(st, 1)}.get(reg)
            return r if r is not None else self.bad(i)
        if op in (0xda, 0xdb) and reg < 4:
            e = ['cf', 'zf', '(cf|zf)', 'pf'][reg]
            return 'if (%s%s) ST(0) = %s;' % ('!' if op == 0xdb else '', e, st)
        if op in (0xdb, 0xdf) and reg in (5, 6):
            e = {'z': '!(a_ < b_ || a_ > b_)', 'p': 'a_ != a_ || b_ != b_', 'c': '!(a_ >= b_)', 'o': '0', 's': '0'}
            return '{ double a_ = ST(0), b_ = %s; (void)a_; (void)b_; %s%s }' % (
                st, ' '.join('%sf = %s;' % (k, v) for k, v in e.items() if k in self.live), ' FPOP();' if op == 0xdf else '')
        if op == 0xdf and modrm == 0xe0:
            self.used.add('eax'), self.written.add('eax')
            return 'eax = (eax & 0xffff0000u) | (c->sw & 0x4700) | c->top << 11;'
        if op == 0xdb and modrm in (0xe2, 0xe3):
            return 'c->cw = 0x37f; c->sw = 0; c->top = 0;' if modrm == 0xe3 else ''
        if op == 0xd9:
            if reg == 0:
                return 'FPUSH(%s);' % st
            if reg == 1:
                return '{ double v_ = ST(0); ST(0) = %s; %s = v_; }' % (st, st)
            r = {0xd0: '', 0xe0: 'ST(0) = -ST(0);', 0xe1: 'ST(0) = fabs(ST(0));', 0xe4: 'fcom(c, ST(0), 0.0);', 0xe5: 'fxam(c, ST(0));',
                 0xe8: 'FPUSH(1.0);', 0xe9: 'FPUSH(0x1.a934f0979a371p+1);', 0xea: 'FPUSH(0x1.71547652b82fep+0);', 0xeb: 'FPUSH(0x1.921fb54442d18p+1);',
                 0xec: 'FPUSH(0x1.34413509f79ffp-2);', 0xed: 'FPUSH(0x1.62e42fefa39efp-1);', 0xee: 'FPUSH(0.0);',
                 0xf0: 'ST(0) = expm1(ST(0) * 0x1.62e42fefa39efp-1);', 0xf1: 'ST(1) = ST(1) * log2(ST(0)); FPOP();',
                 0xf2: 'ST(0) = tan(ST(0)); FPUSH(1.0); c->sw &= ~0x400u;', 0xf3: 'ST(1) = atan2(ST(1), ST(0)); FPOP();',
                 0xf5: 'ST(0) = remainder(ST(0), ST(1)); c->sw &= ~0x400u;', 0xf6: 'c->top = (c->top - 1) & 7;', 0xf7: 'FPOP();',
                 0xf8: 'ST(0) = fmod(ST(0), ST(1)); c->sw &= ~0x400u;', 0xf9: 'ST(1) = ST(1) * log1p(ST(0)) * 0x1.71547652b82fep+0; FPOP();',
                 0xfa: 'ST(0) = __builtin_sqrt(ST(0));', 0xfb: '{ double v_ = ST(0); ST(0) = sin(v_); FPUSH(cos(v_)); c->sw &= ~0x400u; }',
                 0xfc: 'ST(0) = fround(c, ST(0));', 0xfd: 'ST(0) = ldexp(ST(0), (int)f2i(__builtin_trunc(ST(1)), 32));',
                 0xfe: 'ST(0) = sin(ST(0)); c->sw &= ~0x400u;', 0xff: 'ST(0) = cos(ST(0)); c->sw &= ~0x400u;'}.get(modrm)
            if r is not None:
                return r
        return self.bad(i)

    # ---- one function
    def function(self, entry):
        """Returns (C source, set of directly referenced functions)."""
        self.entry, self.used, self.written, self.refs = entry, set(), set(), set()
        insns, succ, labels = self.cfg(entry)
        live = self.liveness(insns, succ)
        body, order = [], sorted(insns)
        if order[0] != entry:
            body.append('goto L%x;' % entry)
        for k, a in enumerate(order):
            i = insns[a]
            if a in labels:
                body.append('L%x:;' % a)
            self.live = live[a]
            body.append(self.insn(i))
            n = a + i.size
            if n in succ[a] and (self.external(n, entry) or k + 1 == len(order) or order[k + 1] != n):
                body.append(self.goto(n))
                if not self.external(n, entry) and n not in labels:
                    j = next((x for x, l in enumerate(body) if l == 'L%x:;' % n), None)
                    if j is None:
                        raise LiftError('unlabelled continuation %x' % n)
        cell = lambda r: 'c->xmm[%s]' % r[3:] if r.startswith('xmm') else 'c->' + r
        save = ' '.join('%s = %s;' % (cell(r), r) for r in sorted(self.written))
        load = ' '.join('%s = %s;' % (r, cell(r)) for r in sorted(self.used | self.written))
        regs = sorted(self.used | self.written)
        head = ['void f_%08x(Cpu *c)' % entry, '{', 'uint8_t *const m = c->mem; (void)m;']
        head += ['%s %s = %s;' % ('u4' if r.startswith('xmm') else 'uint32_t', r, cell(r)) for r in regs]
        fl = [f + 'f' for f in 'czsop' if re.search(r'\b%sf\b' % f, ' '.join(body))]
        if fl:
            head.append('uint32_t %s;' % ', '.join(f + ' = 0' for f in fl))
        src = '\n'.join(head + [l for l in body if l] + ['}', ''])
        return src.replace('@SAVE@', save).replace('@LOAD@', load), self.refs
