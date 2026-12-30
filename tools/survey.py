"""Translate every function to C, split into parts for parallel compilation.

usage: survey.py exe analysis.json out_dir [workers] [parts]
Writes partNNN.c, table.c (guest address -> translated function) and survey.json. Files that did
not change keep their time stamps, so compile.py only rebuilds what is needed.
"""
import collections, json, multiprocessing as mp, os, re, sys, time
from pe import PE
from lift import Lifter, LiftError


def write(path, text):
    try:
        if open(path).read() == text:
            return
    except OSError:
        pass
    open(path, 'w').write(text)


def work(args):
    exe, js, out, k, n = args
    A = json.load(open(js))
    pe, F = PE(exe), sorted(int(x, 16) for x in A['functions'])
    L = Lifter(pe, set(F), {int(a, 16): c for a, c in A['tables'].items()})
    refs, fail, clock, src = {}, {}, [], []
    for a in F[len(F) * k // n:len(F) * (k + 1) // n]:
        try:
            s, r = L.function(a)
            refs['%x' % a] = ['%x' % x for x in r]
            if 'TIME_STAMP' in s:
                clock.append('%x' % a)
        except Exception as e:
            fail['%x' % a] = str(e) if isinstance(e, LiftError) else 'internal %s: %s' % (type(e).__name__, e)
            s = 'void f_%08x(Cpu *c) { rt_trap(c, 0x%xu, "not translated"); }\n' % (a, a)
        src.append(s)
    text = ''.join(src)
    names = sorted(set(re.findall(r'\bf_[0-9a-f]{8}\b', text)))
    write('%s/part%03d.c' % (out, k), '#include "guest.h"\n' + ''.join('void %s(Cpu *c);\n' % x for x in names) + text)
    return refs, fail, clock, len(text)


if __name__ == '__main__':
    exe, js, out = sys.argv[1:4]
    n = int(sys.argv[4]) if len(sys.argv) > 4 else max(1, os.cpu_count() - 2)
    parts = int(sys.argv[5]) if len(sys.argv) > 5 else 400
    os.makedirs(out, exist_ok=True)
    t0, refs, fail, clock, size = time.time(), {}, {}, [], 0
    with mp.Pool(n) as p:
        for r, f, c, s in p.imap_unordered(work, [(exe, js, out, k, parts) for k in range(parts)]):
            refs.update(r); fail.update(f); clock += c; size += s
    F = sorted(json.load(open(js))['functions'], key=lambda x: int(x, 16))
    write(out + '/table.c', '#include "runtime.h"\n' + ''.join('void f_%08x(Cpu *c);\n' % int(x, 16) for x in F)
          + 'const FuncEntry rt_functions[] = {\n' + ''.join('{0x%s, f_%08x},\n' % (x, int(x, 16)) for x in F)
          + '};\nconst unsigned rt_function_count = %d;\n' % len(F))
    json.dump(dict(refs=refs, fail=fail, clock=sorted(clock)), open(out + '/survey.json', 'w'))
    print('translated %d of %d functions, %.0f MB of C, %.0fs' % (len(refs), len(refs) + len(fail), size / 1e6, time.time() - t0))
    for a, w in fail.items():
        print('  %s: %s' % (a, w))
