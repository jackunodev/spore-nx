"""List functions that use an import. usage: who.py name ..."""
import bisect, json, struct, sys
from pe import PE, EXE
pe = PE(EXE)
F = sorted(int(x, 16) for x in json.load(open('build/analysis.json'))['functions'])
lo, hi = pe.sections['.text']
text = bytes(pe.image[lo - pe.base:hi - pe.base])
for want in sys.argv[1:]:
    for a, n in pe.imports.items():
        if n.split('!')[1] == want:
            out, p, pat = [], -1, struct.pack('<I', a)
            while (p := text.find(pat, p + 1)) >= 0:
                f = F[bisect.bisect_right(F, lo + p) - 1]
                if '%x' % f not in out:
                    out.append('%x' % f)
            print(n, len(out), ' '.join(out[:12]))
