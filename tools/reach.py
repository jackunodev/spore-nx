"""List unimplemented imports reachable by direct calls from the start-up tables (or given functions).
usage: reach.py [function ...]"""
import collections, json, re, sys
from pe import PE, EXE
from lift import Lifter
J = json.load(open('build/analysis.json'))
refs = json.load(open('build/c/survey.json'))['refs']
pe = PE(EXE)
L = Lifter(pe, {int(x, 16) for x in J['functions']}, {int(a, 16): c for a, c in J['tables'].items()})
have = set(re.findall(r'\bE\(([^)]+)\)|\{"([^"]+)",', ''.join(open('runtime/%s.c' % f).read() for f in 'crt win threads files user'.split())))
have = {a or b for a, b in have}
roots = sys.argv[1:] or ['%x' % f for a in range(0x13cc80c, 0x13eb098, 4) for f in [pe.u32(a)] if f]
seen, st = {}, [(r, r) for r in roots]
while st:
    a, via = st.pop()
    if a not in seen:
        seen[a] = via
        st += [(b, a) for b in refs.get(a, [])]
print('%d roots, %d functions reachable' % (len(roots), len(seen)))
out = collections.defaultdict(list)
for a in seen:
    if a in refs:
        for i in L.cfg(int(a, 16))[0].values():
            for o in i.operands:
                n = pe.imports.get((o.mem.disp if o.type == 3 else 0) & 0xffffffff)
                if n and n.split('!')[1] not in have:
                    out[n].append(a)
for n in sorted(out):
    print(n, len(out[n]), ' '.join(sorted(set(out[n]))[:4]))
