"""Run build/spore.exe and turn the program offsets it prints for crashes into function names.
usage: pcrun.py [seconds] [exe]"""
import bisect, os, re, subprocess, sys
exe = sys.argv[2] if len(sys.argv) > 2 else 'build/spore.exe'
syms = []
for line in open(exe[:-4] + '.sym'):
    a, _, n = line.split(None, 2)
    syms.append((int(a, 16) - 0x140000000, n.strip()))
addr = [s[0] for s in syms]


def name(m):
    p = int(m.group(1), 16)
    k = bisect.bisect_right(addr, p) - 1
    return '%s+%x' % (syms[k][1], p - syms[k][0]) if k >= 0 and p - syms[k][0] < 0x40000 else ''


p = subprocess.Popen([os.path.abspath(exe), *sys.argv[1:2]], stdout=subprocess.PIPE, text=True, encoding='utf-8', errors='replace')
for line in p.stdout:
    print(re.sub(r'@([0-9a-f]+)\b', name, line) if line.startswith('  ') else line, end='', flush=True)
sys.exit(p.wait())
