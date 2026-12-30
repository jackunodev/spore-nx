"""Map the executable's code by recursive descent.

Function entries come from direct call targets, relocated pointers in data (vtables, callbacks)
and relocated immediates in code. Jump tables are bounded by the relocation table.

usage: analyze.py SporeApp.exe out.json
"""
import collections, json, re, sys, time
from capstone import Cs, CS_ARCH_X86, CS_MODE_32
from pe import PE

TABLE = re.compile(r'\[\w+\*4 \+ (0x[0-9a-f]+)\]$')
ABS = re.compile(r'dword ptr \[(0x[0-9a-f]+)\]$')


def analyze(pe):
    lo, hi = pe.sections['.text']
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    text = pe.bytes(lo, hi - lo)
    seen = bytearray(hi - lo)            # 1 = instruction start, 2 = instruction body, 3 = jump table
    funcs = {pe.entry: 'entry'}
    hist, imports = collections.Counter(), collections.Counter()
    tables, bad, indirect = {}, [], collections.Counter()
    work = [pe.entry]
    for r in sorted(pe.relocs):
        if not lo <= r < hi:
            t = pe.u32(r)
            if lo <= t < hi:
                funcs.setdefault(t, 'data')
                work.append(t)

    def block(a):
        while True:
            o = a - lo
            if not lo <= a < hi or seen[o] == 1:
                return
            nxt = a
            for a, size, m, ops in md.disasm_lite(text[o:o + 256], a):
                o = a - lo
                if seen[o]:
                    if seen[o] != 1:
                        bad.append((a, 'overlap'))
                    return
                seen[o] = 1
                for k in range(o + 1, min(o + size, len(seen))):
                    seen[k] = 2
                hist[m] += 1
                nxt = a + size
                for k in range(max(a + 1, nxt - 8), nxt - 3):
                    if k in pe.relocs:
                        t = pe.u32(k)
                        if lo <= t < hi and not (m == 'jmp' and '*4' in ops):
                            if 'ptr [' not in ops or k == nxt - 4 and ', 0x' in ops:
                                funcs.setdefault(t, 'code-pointer')
                                work.append(t)
                if m[0] == 'j' or m == 'call':
                    if ops.startswith('0x'):
                        t = int(ops, 16)
                        if m == 'call' and lo <= t < hi:
                            funcs[t] = 'call'
                        work.append(t)
                    else:
                        x = ABS.match(ops)
                        if x and int(x[1], 16) in pe.imports:
                            imports[pe.imports[int(x[1], 16)]] += 1
                        else:
                            indirect[m] += 1
                        x = TABLE.search(ops)
                        if m == 'jmp' and x:
                            b = e = int(x[1], 16)
                            while e in pe.relocs and lo <= pe.u32(e) < hi and (e == b or e not in tables):
                                if lo <= e < hi:
                                    if seen[e - lo] in (1, 2):
                                        break
                                    seen[e - lo:e - lo + 4] = b'\3\3\3\3'
                                work.append(pe.u32(e))
                                e += 4
                            tables[b] = max(tables.get(b, 0), (e - b) // 4)
                    if m == 'jmp':
                        return
                elif m in ('ret', 'retf', 'int3', 'hlt', 'ud2'):
                    return
            if nxt == a and not seen[a - lo]:
                bad.append((a, 'undecodable'))
                return
            a = nxt

    while work:
        block(work.pop())
    return funcs, hist, imports, tables, bad, indirect, seen


if __name__ == '__main__':
    t0 = time.time()
    pe = PE(sys.argv[1])
    funcs, hist, imports, tables, bad, indirect, seen = analyze(pe)
    pad = sum(1 for o, s in enumerate(seen) if not s and pe.image[0x1000 + o] in (0xcc, 0x90))
    code = sum(1 for s in seen if s)
    json.dump(dict(functions={'%x' % k: v for k, v in sorted(funcs.items())}, mnemonics=dict(hist.most_common()),
                   imports=dict(imports.most_common()), tables={'%x' % k: v for k, v in tables.items()},
                   problems=[('%x' % a, w) for a, w in bad]), open(sys.argv[2], 'w'), indent=1)
    print('functions %d %s' % (len(funcs), dict(collections.Counter(funcs.values()))))
    print('instructions %d, code bytes %d of %d (%.1f%%), padding %d, unexplained %d' % (
        sum(hist.values()), code, len(seen), 100 * code / len(seen), pad, len(seen) - code - pad))
    print('jump tables %d, problems %d, indirect %s, import call sites %d to %d APIs' % (
        len(tables), len(bad), dict(indirect), sum(imports.values()), len(imports)))
    x87 = sum(v for k, v in hist.items() if k[0] == 'f')
    print('mnemonics %d, x87 instructions %d' % (len(hist), x87))
    print(' '.join('%s:%d' % kv for kv in hist.most_common()))
    print('%.1fs' % (time.time() - t0))
